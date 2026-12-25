package application

import (
	"sort"
	"sync"
	"time"

	"doscord/server/internal/domain"
)

// InputKind distinguishes text commands, binary audio, and periodic idle rechecks on /ws.
type InputKind int

const (
	InputText InputKind = iota
	InputAudio
	InputIdle
)

type rtcRoomKey struct {
	call int
	host int
}

type rtcRoom struct {
	name   string
	grants map[string][]string
}

// Hub serializes state mutations across persistent storage and connected clients without blocking on I/O.
type Hub struct {
	mu              sync.Mutex
	db              Store
	files           Attachments
	id              Identity
	name            string
	invite          string
	closed          bool
	peers           map[*Peer]struct{}
	peersByVideoKey map[string]*Peer
	auth            domain.Rate
	uploads         domain.Rate
	rtcControl      RtcControl
	rtcRooms        map[rtcRoomKey]*rtcRoom
	readyPayload    *domain.SharedPayload
}

// NewHub constructs a Hub with injected storage, attachment, crypto, and optional RTC adapters.
func NewHub(store Store, files Attachments, id Identity, name, invite string, closed bool, rtcControl RtcControl) *Hub {
	return &Hub{
		db:              store,
		files:           files,
		id:              id,
		name:            name,
		invite:          invite,
		closed:          closed,
		peers:           make(map[*Peer]struct{}, 24),
		peersByVideoKey: make(map[string]*Peer, 24),
		rtcControl:      rtcControl,
		rtcRooms:        make(map[rtcRoomKey]*rtcRoom),
		readyPayload:    domain.NewSharedPayload([]byte("ready")),
	}
}

func (h *Hub) now() int64 {
	return time.Now().Unix()
}

func (h *Hub) role(user int) (string, error) {
	users, err := h.db.Users()
	if err != nil {
		return "", err
	}
	for _, u := range users {
		if u.ID == user {
			return u.Role, nil
		}
	}
	return "", domain.NewUserError("Нет такого участника.")
}

func (h *Hub) check(user, channel int) error {
	ok, err := h.db.CanRead(user, channel)
	if err != nil {
		return err
	}
	if !ok {
		return domain.NewUserError("Нет доступа к каналу.")
	}
	return nil
}

// presence builds the presence user list for viewer using a pre-fetched baseUsers snapshot.
func (h *Hub) presence(viewer *Peer, baseUsers []UserRecord) []PresenceUser {
	result := make([]PresenceUser, len(baseUsers))
	for i, u := range baseUsers {
		var active *Peer
		online := false
		for p := range h.peers {
			if p.ID == u.ID && !p.Out.Done() {
				online = true
				if p.Call.Room < 0 {
					active = p
				} else if p.Call.Room > 0 {
					if ok, err := h.db.CanRead(viewer.ID, p.Call.Room); err == nil && ok {
						active = p
					}
				}
			}
		}
		pu := PresenceUser{
			ID:     u.ID,
			Name:   u.Name,
			Role:   u.Role,
			Banned: u.Banned,
			Online: online,
			Voice:  active != nil,
		}
		if active != nil {
			pu.Room = active.Call.Room
			pu.Muted = active.Call.Muted
			pu.Deaf = active.Call.Deaf
			pu.Camera = active.Call.Camera
			pu.Screen = active.Call.Screen
			pu.ScreenAudio = active.Call.ScreenAudio
			pu.ScreenHD = active.Call.ScreenHD
			pu.ScreenVP8 = active.Call.ScreenVP8
			pu.ScreenH264 = active.Call.ScreenH264
			if active == viewer {
				seen := make(map[int]struct{})
				audience := make([]int, 0)
				for p := range h.peers {
					if p.Watching == active && p.VideoReady() {
						if _, exists := seen[p.ID]; !exists {
							seen[p.ID] = struct{}{}
							audience = append(audience, p.ID)
						}
					}
				}
				sort.Ints(audience)
				pu.ScreenViewers = &audience
			}
		}
		result[i] = pu
	}
	return result
}

func (h *Hub) usersChanged(selfUpdate *Peer) {
	if h.rtcControl != nil {
		h.updateRtcRooms(selfUpdate)
	}
	baseUsers, err := h.db.Users()
	if err != nil {
		return
	}
	for p := range h.peers {
		if !p.Out.Done() {
			h.sendUsersWithSnapshot(p, baseUsers)
		}
	}
}

func (h *Hub) channelsChanged(channel int, initiator *Peer) {
	rooms, err := h.db.VoiceRooms()
	if err != nil {
		return
	}
	type channelsEvent struct {
		Type       string      `json:"type"`
		Channels   []Channel   `json:"channels"`
		VoiceRooms []VoiceRoom `json:"voiceRooms"`
		Open       int         `json:"open"`
	}
	for p := range h.peers {
		if p.Out.Done() {
			continue
		}
		if channel != 0 {
			ok, err := h.db.CanRead(p.ID, channel)
			if err != nil || !ok {
				continue
			}
		}
		chans, err := h.db.ChannelsFor(p.ID)
		if err != nil {
			continue
		}
		openID := 0
		if p == initiator {
			openID = channel
		}
		p.Send(channelsEvent{
			Type:       "channels",
			Channels:   chans,
			VoiceRooms: rooms,
			Open:       openID,
		})
	}
}

func (h *Hub) broadcast(channel int, event any, skip *Peer) {
	payload := domain.NewSharedPayload(MustMarshalJSON(event))
	for p := range h.peers {
		if p == skip {
			continue
		}
		if ok, err := h.db.CanRead(p.ID, channel); err == nil && ok {
			p.Out.Push(payload, domain.ChatText)
		}
	}
}

func (h *Hub) message(m Message) {
	h.broadcast(m.Channel, struct {
		Type    string  `json:"type"`
		Message Message `json:"message"`
	}{
		Type:    "message",
		Message: m,
	}, nil)
}

// NewPeerForSession creates a new Peer with a cryptographically random videoKey.
func (h *Hub) NewPeerForSession(out Outbox, sessionID string) (*Peer, error) {
	key, err := h.id.Token()
	if err != nil {
		return nil, err
	}
	return NewPeer(out, sessionID, key), nil
}

// Join authenticates and registers a chat WebSocket peer.
func (h *Hub) Join(p *Peer) bool {
	h.mu.Lock()
	defer h.mu.Unlock()

	uid, err := h.db.LookupSession(p.SessionID, h.now())
	if err != nil || uid == 0 || len(h.peers) >= 24 {
		return false
	}
	p.ID = uid
	h.peers[p] = struct{}{}
	h.peersByVideoKey[p.VideoKey] = p

	baseUsers, err := h.db.Users()
	if err != nil {
		delete(h.peers, p)
		delete(h.peersByVideoKey, p.VideoKey)
		return false
	}
	chans, err := h.db.ChannelsFor(p.ID)
	if err != nil {
		delete(h.peers, p)
		delete(h.peersByVideoKey, p.VideoKey)
		return false
	}
	rooms, err := h.db.VoiceRooms()
	if err != nil {
		delete(h.peers, p)
		delete(h.peersByVideoKey, p.VideoKey)
		return false
	}

	p.Send(struct {
		Type         string         `json:"type"`
		Me           int            `json:"me"`
		Users        []PresenceUser `json:"users"`
		ScreenWatch  bool           `json:"screenWatch"`
		ScreenRepair bool           `json:"screenRepair"`
		ScreenAudio  bool           `json:"screenAudio"`
		RTC          bool           `json:"rtc"`
		Name         string         `json:"name"`
		Channels     []Channel      `json:"channels"`
		VoiceRooms   []VoiceRoom    `json:"voiceRooms"`
		VideoKey     string         `json:"videoKey"`
	}{
		Type:         "hello",
		Me:           p.ID,
		Users:        h.presence(p, baseUsers),
		ScreenWatch:  true,
		ScreenRepair: true,
		ScreenAudio:  true,
		RTC:          h.rtcControl != nil,
		Name:         h.name,
		Channels:     chans,
		VoiceRooms:   rooms,
		VideoKey:     p.VideoKey,
	})
	h.usersChanged(nil)

	p.Recheck = h.now() + 5
	return true
}

// Receive processes an incoming chat text command, audio frame, or idle session recheck.
func (h *Hub) Receive(p *Peer, kind InputKind, data []byte) bool {
	h.mu.Lock()
	defer h.mu.Unlock()

	if p.Out.Done() {
		return false
	}
	now := h.now()
	if now >= p.Recheck {
		uid, err := h.db.LookupSession(p.SessionID, now)
		if err != nil || uid == 0 {
			return false
		}
		p.Recheck = now + 5
	}
	switch kind {
	case InputAudio:
		h.relay(p, data, false)
	case InputText:
		h.command(p, data)
	}
	return true
}

// Leave unregisters a chat peer and cleans up its media subscriptions and RTC rooms.
func (h *Hub) Leave(p *Peer) {
	h.mu.Lock()
	defer h.mu.Unlock()

	h.disconnectVideo(p)
	delete(h.peers, p)
	delete(h.peersByVideoKey, p.VideoKey)
	h.usersChanged(nil)
}

func (h *Hub) lookupVideo(video *VideoConnection) *Peer {
	p, ok := h.peersByVideoKey[video.Key]
	if !ok || p.SessionID != video.SessionID {
		return nil
	}
	return p
}

// Attach binds an authenticated /video WebSocket to its owning chat peer.
func (h *Hub) Attach(video *VideoConnection) bool {
	h.mu.Lock()
	defer h.mu.Unlock()

	p := h.lookupVideo(video)
	if p == nil || p.Out.Done() {
		return false
	}
	if p.Video != nil {
		h.disconnectVideo(p)
		h.usersChanged(nil)
	}
	video.Out.Push(h.readyPayload, domain.ChatText)
	p.Video = video.Out
	return true
}

// ReceiveVideo processes an incoming binary video frame on /video.
func (h *Hub) ReceiveVideo(video *VideoConnection, data []byte) bool {
	h.mu.Lock()
	defer h.mu.Unlock()

	p := h.lookupVideo(video)
	if p == nil || p.Video != video.Out || p.Out.Done() {
		return false
	}
	h.relay(p, data, true)
	return true
}

// Detach unbinds a /video socket when it closes.
func (h *Hub) Detach(video *VideoConnection) {
	h.mu.Lock()
	defer h.mu.Unlock()

	p := h.lookupVideo(video)
	if p != nil && p.Video == video.Out {
		h.disconnectVideo(p)
		h.usersChanged(nil)
	}
}
