package domain

import "time"

// Rate is a fixed-window rate limiter.
type Rate struct {
	start       time.Time
	count       int
	initialized bool
}

// NewRate constructs a Rate whose first window begins at now.
func NewRate(now time.Time) Rate {
	return Rate{start: now, initialized: true}
}

// Allow reports whether another event fits within maximum per period at now.
func (r *Rate) Allow(maximum int, period time.Duration, now time.Time) bool {
	if !r.initialized || now.Sub(r.start) >= period {
		r.start = now
		r.count = 0
		r.initialized = true
	}
	if r.count < maximum {
		r.count++
		return true
	}
	return false
}

// AllowNow checks a 1-second window against time.Now().
func (r *Rate) AllowNow(maximum int) bool {
	return r.Allow(maximum, time.Second, time.Now())
}

// Stream identifies a media stream category in a call.
type Stream int

const (
	StreamVoice Stream = iota
	StreamScreenAudio
	StreamCamera
	StreamScreen
)

// Codec identifies a screen video codec in compatibility mode.
type Codec int

const (
	CodecJpeg Codec = iota
	CodecVp8
	CodecH264
)

// Call holds a participant's voice/video call state and repair budget.
type Call struct {
	Room        int
	Muted       bool
	Deaf        bool
	Camera      bool
	Screen      bool
	ScreenHD    bool
	ScreenVP8   bool
	ScreenH264  bool
	ScreenAudio bool

	previousRepair time.Time
	lastRepair     time.Time
	hasPrevRepair  bool
	hasLastRepair  bool
}

// CanWatch reports whether this participant can subscribe to host's screen.
func (c Call) CanWatch(host Call) bool {
	return c.Room != 0 && c.Room == host.Room && host.Screen
}

// CanPublish reports whether this participant may send frames for stream.
func (c Call) CanPublish(stream Stream) bool {
	if c.Room == 0 {
		return false
	}
	switch stream {
	case StreamVoice:
		return !c.Muted
	case StreamScreenAudio:
		return c.Screen && c.ScreenAudio && !c.Deaf
	case StreamCamera:
		return c.Camera
	case StreamScreen:
		return c.Screen
	default:
		return false
	}
}

// CanReceive reports whether this participant should receive stream/codec from sender.
func (c Call) CanReceive(sender Call, stream Stream, codec Codec, watching bool) bool {
	if c.Room != sender.Room || !sender.CanPublish(stream) {
		return false
	}
	switch stream {
	case StreamVoice:
		return !c.Deaf
	case StreamScreenAudio:
		return watching && !c.Deaf
	case StreamCamera:
		return true
	case StreamScreen:
		return watching && (codec == CodecJpeg || (codec == CodecH264 && c.ScreenH264) || (codec != CodecH264 && c.ScreenVP8))
	default:
		return false
	}
}

// AllowRepair enforces the shared rolling 1-second budget of 2 repair requests per screen host.
func (c *Call) AllowRepair(now time.Time) bool {
	if c.hasPrevRepair && now.Before(c.previousRepair.Add(time.Second)) {
		return false
	}
	c.previousRepair = c.lastRepair
	c.hasPrevRepair = c.hasLastRepair
	c.lastRepair = now
	c.hasLastRepair = true
	return true
}
