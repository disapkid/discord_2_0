package application

import (
	"slices"

	"doscord/server/internal/domain"
)

func (h *Hub) updateRtcRooms(selfUpdate *Peer) {
	// One transport per call. A LiveKit subscribe grant cannot allow video
	// but deny audio, so deafened users retain the filtered WebSocket path.
	legacy := make(map[int]struct{})
	for p := range h.peers {
		if (!p.RTC || p.Call.Deaf) && !p.Out.Done() {
			legacy[p.Call.Room] = struct{}{}
		}
	}

	next := make(map[rtcRoomKey]*rtcRoom)
	getOrCreate := func(key rtcRoomKey) *rtcRoom {
		r, ok := next[key]
		if !ok {
			r = &rtcRoom{grants: make(map[string][]string)}
			next[key] = r
		}
		return r
	}

	for p := range h.peers {
		room := p.Call.Room
		if room == 0 || p.Out.Done() {
			continue
		}
		if _, isLegacy := legacy[room]; isLegacy {
			continue
		}
		callRoom := getOrCreate(rtcRoomKey{call: room, host: 0})
		sources := make([]string, 0, 2)
		if p.Call.CanPublish(domain.StreamVoice) {
			sources = append(sources, "microphone")
		}
		if p.Call.CanPublish(domain.StreamCamera) {
			sources = append(sources, "camera")
		}
		callRoom.grants[p.VideoKey] = sources

		// A screen has its own membership. Never grant call participants
		// permission to subscribe to a screen they have not requested.
		host := p.Watching
		if host == nil || !p.Call.CanWatch(host.Call) || !p.VideoReady() || !host.VideoReady() {
			continue
		}
		screenRoom := getOrCreate(rtcRoomKey{call: room, host: host.ID})
		if _, exists := screenRoom.grants[p.VideoKey]; !exists {
			screenRoom.grants[p.VideoKey] = []string{}
		}
		if len(screenRoom.grants[host.VideoKey]) == 0 {
			pub := make([]string, 1, 2)
			pub[0] = "screen_share"
			if host.Call.CanPublish(domain.StreamScreenAudio) {
				pub = append(pub, "screen_share_audio")
			}
			screenRoom.grants[host.VideoKey] = pub
		}
	}

	// A voluntary microphone or camera toggle can keep the other peers connected.
	// Never relax the membership check or reuse a screen grant after a change.
	for key, room := range next {
		if old, ok := h.rtcRooms[key]; ok && len(old.grants) == len(room.grants) {
			isCall := key.host == 0
			same := true
			for k, before := range old.grants {
				after, exists := room.grants[k]
				if !exists {
					same = false
					break
				}
				if !slices.Equal(before, after) && !(isCall && selfUpdate != nil && selfUpdate.VideoKey == k) {
					same = false
					break
				}
			}
			if same {
				room.name = old.name
			}
		}
		if room.name == "" {
			name, err := h.id.Token()
			if err == nil {
				room.name = name
			}
		}
	}

	for key, room := range h.rtcRooms {
		current, ok := next[key]
		if !ok || current.name != room.name {
			h.rtcControl.Retire(room.name)
		}
	}
	h.rtcRooms = next
}

type rtcEntry struct {
	Name    string   `json:"name"`
	Token   string   `json:"token"`
	Sources []string `json:"sources,omitempty"`
	Host    int      `json:"host,omitempty"`
}

type rtcCallEntry struct {
	Name    string   `json:"name"`
	Token   string   `json:"token"`
	Sources []string `json:"sources"`
}

type rtcPayload struct {
	Room    int           `json:"room"`
	URL     string        `json:"url"`
	Call    *rtcCallEntry `json:"call,omitempty"`
	Publish *rtcEntry     `json:"publish,omitempty"`
	Watch   *rtcEntry     `json:"watch,omitempty"`
}

func (h *Hub) sendUsers(viewer *Peer) {
	baseUsers, err := h.db.Users()
	if err != nil {
		return
	}
	h.sendUsersWithSnapshot(viewer, baseUsers)
}

func (h *Hub) sendUsersWithSnapshot(viewer *Peer, baseUsers []UserRecord) {
	type usersEvent struct {
		Type    string         `json:"type"`
		Users   []PresenceUser `json:"users"`
		RTCRoom *int           `json:"rtcRoom,omitempty"`
		RTCID   *string        `json:"rtcId,omitempty"`
		RTC     *rtcPayload    `json:"rtc,omitempty"`
	}
	room := viewer.Call.Room
	ev := usersEvent{
		Type:  "users",
		Users: h.presence(viewer, baseUsers),
	}
	if viewer.RTC || viewer.RTCID != "" {
		r := room
		id := viewer.RTCID
		ev.RTCRoom = &r
		ev.RTCID = &id
	}
	if viewer.RTC && h.rtcControl != nil {
		if callInfo, ok := h.rtcRooms[rtcRoomKey{call: room, host: 0}]; ok {
			now := h.now()
			rtc := &rtcPayload{
				Room: room,
				URL:  h.rtcControl.URL(),
			}
			if grant, ok := callInfo.grants[viewer.VideoKey]; ok {
				if tok, err := h.rtcControl.Issue(callInfo.name, viewer.ID, true, grant, now); err == nil {
					sources := grant
					if sources == nil {
						sources = []string{}
					}
					rtc.Call = &rtcCallEntry{
						Name:    callInfo.name,
						Token:   tok,
						Sources: sources,
					}
				}
			}
			if viewer.VideoReady() {
				if pubInfo, ok := h.rtcRooms[rtcRoomKey{call: room, host: viewer.ID}]; ok {
					if grant, ok := pubInfo.grants[viewer.VideoKey]; ok {
						if tok, err := h.rtcControl.Issue(pubInfo.name, viewer.ID, false, grant, now); err == nil {
							rtc.Publish = &rtcEntry{
								Name:  pubInfo.name,
								Token: tok,
							}
						}
					}
				}
				if viewer.Watching != nil && viewer.Watching.VideoReady() {
					hostID := viewer.Watching.ID
					if watchInfo, ok := h.rtcRooms[rtcRoomKey{call: room, host: hostID}]; ok {
						if grant, ok := watchInfo.grants[viewer.VideoKey]; ok {
							if tok, err := h.rtcControl.Issue(watchInfo.name, viewer.ID, hostID != viewer.ID, grant, now); err == nil {
								rtc.Watch = &rtcEntry{
									Name:  watchInfo.name,
									Token: tok,
									Host:  hostID,
								}
							}
						}
					}
				}
			}
			ev.RTC = rtc
		}
	}
	viewer.Send(ev)
}
