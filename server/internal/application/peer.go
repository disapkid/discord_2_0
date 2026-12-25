package application

import "doscord/server/internal/domain"

// Peer represents a connected chat WebSocket session and its optional media state.
type Peer struct {
	Out       Outbox
	SessionID string
	VideoKey  string
	ID        int
	Recheck   int64
	Video     Outbox
	Watching  *Peer
	Call      domain.Call
	RTC       bool
	RTCID     string

	Chat              domain.Rate
	Audio             domain.Rate
	ScreenAudioFrames domain.Rate
	CameraFrames      domain.Rate
	ScreenFrames      domain.Rate
}

// NewPeer initializes a Peer with an opaque random videoKey.
func NewPeer(out Outbox, sessionID, videoKey string) *Peer {
	return &Peer{
		Out:       out,
		SessionID: sessionID,
		VideoKey:  videoKey,
	}
}

// Send marshals event to JSON and pushes it to the peer's non-blocking outbox.
func (p *Peer) Send(event any) {
	data := MustMarshalJSON(event)
	p.Out.Push(domain.NewSharedPayload(data), domain.ChatText)
}

// VideoReady reports whether both chat and video sockets are live.
func (p *Peer) VideoReady() bool {
	return p.Video != nil && !p.Video.Done() && !p.Out.Done()
}

// VideoConnection identifies an upgraded /video WebSocket awaiting or holding its key.
type VideoConnection struct {
	Out       Outbox
	SessionID string
	Key       string
}
