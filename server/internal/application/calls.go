package application

import (
	"time"

	"doscord/server/internal/domain"
)

func (h *Hub) discardSentVideo(sender *Peer, kind int) {
	if sender.Call.Room == 0 {
		return
	}
	for target := range h.peers {
		if target != sender && target.Call.Room == sender.Call.Room && target.Video != nil {
			target.Video.DiscardVideo(sender.ID, kind)
		}
	}
}

func (h *Hub) stopScreenAudio(sender *Peer) {
	if !sender.Call.ScreenAudio {
		return
	}
	sender.Call.ScreenAudio = false
	for p := range h.peers {
		if p.Watching == sender {
			p.Out.DiscardScreenAudio()
		}
	}
}

func (h *Hub) clearAudience(sender *Peer) {
	h.stopScreenAudio(sender)
	for p := range h.peers {
		if p.Watching == sender {
			p.Watching = nil
		}
	}
	h.discardSentVideo(sender, 2)
}

func (h *Hub) leaveVideoRoom(p *Peer) {
	p.Out.DiscardScreenAudio()
	p.Watching = nil
	h.clearAudience(p)
	h.discardSentVideo(p, 1)
	if p.Video != nil {
		p.Video.DiscardVideo(0, 0)
	}
	p.Call.Camera = false
	p.Call.Screen = false
}

func (h *Hub) disconnectVideo(p *Peer) {
	h.leaveVideoRoom(p)
	if p.Video != nil {
		p.Video.Stop()
		p.Video = nil
	}
}

func (h *Hub) disconnectPeer(p *Peer) {
	p.Out.Stop()
	h.disconnectVideo(p)
	p.Call.Room = 0
}

func (h *Hub) watch(p *Peer, id int) error {
	var next *Peer
	if id != 0 {
		if p.Call.Room == 0 || !p.VideoReady() {
			return domain.NewUserError("Для просмотра подключитесь к звонку и дождитесь подключения видео.")
		}
		for other := range h.peers {
			if other.ID == id && id != p.ID && p.Call.CanWatch(other.Call) && other.VideoReady() {
				next = other
				break
			}
		}
		if next == nil {
			return domain.NewUserError("Эта демонстрация недоступна в вашем звонке.")
		}
	}
	// Validate the replacement before changing the old subscription.
	if p.Watching == next {
		return nil
	}
	if p.Video != nil {
		p.Video.DiscardVideo(0, 2)
	}
	p.Out.DiscardScreenAudio()
	p.Watching = next
	h.usersChanged(nil)
	return nil
}

func (h *Hub) screenRepair(viewer *Peer, cmd CommandObject) {
	host := viewer.Watching
	if host == nil || !viewer.Call.CanWatch(host.Call) || !viewer.VideoReady() || !host.VideoReady() {
		return
	}
	rawID, hasID := cmd["id"]
	if !hasID {
		return
	}
	targetID, ok := parseStrictInt(rawID)
	if !ok || targetID != host.ID {
		return
	}
	h264Failed := false
	if rawFailed, hasFailed := cmd["h264Failed"]; hasFailed {
		b, ok := rawFailed.(bool)
		if !ok {
			return
		}
		h264Failed = b
	}
	if !host.Call.AllowRepair(time.Now()) {
		return
	}
	req := struct {
		Type       string `json:"type"`
		H264Failed bool   `json:"h264Failed,omitempty"`
	}{
		Type: "screenRepair",
	}
	if host.Call.ScreenH264 && viewer.Call.ScreenH264 && h264Failed {
		req.H264Failed = true
	}
	host.Send(req)
}

func validRTCID(s string) bool {
	if len(s) > 36 {
		return false
	}
	for i := 0; i < len(s); i++ {
		c := s[i]
		if !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-') {
			return false
		}
	}
	return true
}

func (h *Hub) changeVoice(p *Peer, cmd CommandObject) error {
	active, err := cmd.RequireBool("active")
	if err != nil {
		return err
	}
	room := 0
	if active {
		room, err = cmd.Number("room", -1)
		if err != nil {
			return err
		}
	}
	if room > 0 {
		if err := h.check(p.ID, room); err != nil {
			return err
		}
		isDM, err := h.db.IsDM(room)
		if err != nil {
			return err
		}
		if !isDM {
			return domain.NewUserError("Нет такой комнаты.")
		}
	} else if active {
		rooms, err := h.db.VoiceRooms()
		if err != nil {
			return err
		}
		found := false
		for _, item := range rooms {
			if item.ID == room {
				found = true
				break
			}
		}
		if !found {
			return domain.NewUserError("Нет такой комнаты.")
		}
	}

	if room != 0 {
		for other := range h.peers {
			if other != p && other.ID == p.ID && other.Call.Room != 0 && !other.Out.Done() {
				return domain.NewUserError("Вы уже в звонке на другом устройстве.")
			}
		}
	}

	muted, err := cmd.BoolOr("muted", false)
	if err != nil {
		return err
	}
	deaf, err := cmd.BoolOr("deaf", false)
	if err != nil {
		return err
	}
	camera, err := cmd.BoolOr("camera", false)
	if err != nil {
		return err
	}
	screen, err := cmd.BoolOr("screen", false)
	if err != nil {
		return err
	}
	screenHD, err := cmd.BoolOr("screenHD", false)
	if err != nil {
		return err
	}
	screenVP8, err := cmd.BoolOr("screenVP8", false)
	if err != nil {
		return err
	}
	rawScreenH264, err := cmd.BoolOr("screenH264", false)
	if err != nil {
		return err
	}
	screenH264 := screenVP8 && rawScreenH264

	rawScreenAudio, err := cmd.BoolOr("screenAudio", false)
	if err != nil {
		return err
	}
	screenAudio := rawScreenAudio && room != 0 && screen && !deaf && p.VideoReady()

	var rtc bool
	var rtcID string
	if h.rtcControl != nil {
		rtc, err = cmd.BoolOr("rtc", false)
		if err != nil {
			return err
		}
		rtcID, err = cmd.Text("rtcId")
		if err != nil {
			return err
		}
		if !validRTCID(rtcID) {
			return domain.NewUserError("Неверный идентификатор запроса звонка.")
		}
	}

	var selfUpdate *Peer
	if rtc && p.RTC && room != 0 && p.Call.Room == room && !p.Call.Deaf && !deaf &&
		rtcID != "" && p.RTCID != "" && rtcID != p.RTCID {
		rtcUpdate, err := cmd.Text("rtcUpdate")
		if err != nil {
			return err
		}
		if rtcUpdate == p.RTCID {
			selfUpdate = p
		}
	}

	codecRemoved := (p.Call.ScreenVP8 && !screenVP8) || (p.Call.ScreenH264 && !screenH264)
	ring := room > 0 && p.Call.Room != room

	if p.Call.Room != room {
		h.leaveVideoRoom(p)
	} else {
		if !screenAudio {
			h.stopScreenAudio(p)
		}
		if deaf && !p.Call.Deaf {
			p.Out.DiscardScreenAudio()
		}
		if p.Call.Camera && !camera {
			h.discardSentVideo(p, 1)
		}
		if p.Call.Screen && !screen {
			h.clearAudience(p)
		} else if p.Call.Screen && codecRemoved {
			h.discardSentVideo(p, 2)
		}
		if p.Video != nil && codecRemoved {
			p.Video.DiscardVideo(0, 2)
		}
	}

	p.Call.Room = room
	p.RTC = rtc
	p.RTCID = rtcID
	p.Call.Deaf = room != 0 && deaf
	p.Call.Muted = room != 0 && (muted || deaf)
	p.Call.Camera = room != 0 && p.Video != nil && camera
	p.Call.Screen = room != 0 && p.Video != nil && screen
	p.Call.ScreenAudio = screenAudio
	p.Call.ScreenHD = room != 0 && screenHD
	p.Call.ScreenVP8 = room != 0 && screenVP8
	p.Call.ScreenH264 = room != 0 && screenH264

	h.usersChanged(selfUpdate)
	if ring {
		ringEvent := struct {
			Type    string `json:"type"`
			Channel int    `json:"channel"`
			User    int    `json:"user"`
		}{
			Type:    "ring",
			Channel: room,
			User:    p.ID,
		}
		ringPayload := domain.NewSharedPayload(MustMarshalJSON(ringEvent))
		for other := range h.peers {
			if other.ID != p.ID && other.Call.Room != room {
				if ok, err := h.db.CanRead(other.ID, room); err == nil && ok {
					other.Out.Push(ringPayload, domain.ChatText)
				}
			}
		}
	}
	return nil
}
