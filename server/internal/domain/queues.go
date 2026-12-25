package domain

import "sync"

// SharedPayload holds immutable message bytes and lazily caches a transport-encoded wire frame.
type SharedPayload struct {
	Data []byte

	once sync.Once
	wire any
	err  error
}

// NewSharedPayload wraps an immutable byte slice for zero-copy sharing across recipients.
func NewSharedPayload(data []byte) *SharedPayload {
	return &SharedPayload{Data: data}
}

// Wire builds and caches a transport-specific wire representation once across all recipients.
func (p *SharedPayload) Wire(build func([]byte) (any, error)) (any, error) {
	p.once.Do(func() {
		p.wire, p.err = build(p.Data)
	})
	return p.wire, p.err
}

// FrameType classifies video frames for replacement vs dependency preservation.
type FrameType int

const (
	FrameJpeg FrameType = iota
	FrameKey
	FrameDelta
)

const (
	defaultVideoBudget = 4 * 1024 * 1024
	maxVideoStreams    = 48 // 24 peers, camera and screen
	maxVideoPending    = 8
)

type videoPending struct {
	updated uint64
	packet  *SharedPayload
}

type videoStream struct {
	sender  int
	kind    int
	pending [maxVideoPending]videoPending
	head    int
	count   int
}

func (s *videoStream) front() videoPending {
	return s.pending[s.head]
}

func (s *videoStream) pushBack(item videoPending) {
	idx := (s.head + s.count) % maxVideoPending
	s.pending[idx] = item
	s.count++
}

// VideoQueue schedules video frames round-robin across active streams while respecting
// keyframe/delta dependencies and strict byte and stream budgets.
type VideoQueue struct {
	streams  []videoStream
	revision uint64
	bytes    int
	budget   int
}

// NewVideoQueue creates a VideoQueue with the given byte budget (default 4 MiB if <= 0).
func NewVideoQueue(capacity int) *VideoQueue {
	if capacity <= 0 {
		capacity = defaultVideoBudget
	}
	return &VideoQueue{budget: capacity}
}

func (q *VideoQueue) dropFront(s *videoStream) {
	q.bytes -= len(s.pending[s.head].packet.Data)
	s.pending[s.head] = videoPending{}
	s.head = (s.head + 1) % maxVideoPending
	s.count--
	if s.count == 0 {
		s.head = 0
	}
}

func (q *VideoQueue) clearStream(s *videoStream) {
	for s.count > 0 {
		q.dropFront(s)
	}
}

// Empty reports whether no video packets are queued.
func (q *VideoQueue) Empty() bool {
	return len(q.streams) == 0
}

// Push enqueues a video packet for (sender, kind) according to its frame type.
func (q *VideoQueue) Push(sender, kind int, packet *SharedPayload, frame FrameType) {
	if packet == nil || len(packet.Data) > q.budget {
		return
	}
	idx := -1
	for i := range q.streams {
		if q.streams[i].sender == sender && q.streams[i].kind == kind {
			idx = i
			break
		}
	}
	if idx < 0 {
		q.streams = append(q.streams, videoStream{
			sender: sender,
			kind:   kind,
		})
		idx = len(q.streams) - 1
	} else if frame != FrameDelta {
		q.clearStream(&q.streams[idx])
	} else if q.streams[idx].count >= maxVideoPending {
		q.dropFront(&q.streams[idx])
	}

	q.revision++
	q.streams[idx].pushBack(videoPending{
		updated: q.revision,
		packet:  packet,
	})
	q.bytes += len(packet.Data)

	// Evict the oldest image, not necessarily the next stream due to send.
	for q.bytes > q.budget || len(q.streams) > maxVideoStreams {
		oldest := 0
		for i := 1; i < len(q.streams); i++ {
			if q.streams[i].front().updated < q.streams[oldest].front().updated {
				oldest = i
			}
		}
		if len(q.streams) > maxVideoStreams {
			q.clearStream(&q.streams[oldest])
		} else {
			q.dropFront(&q.streams[oldest])
		}
		if q.streams[oldest].count == 0 {
			copy(q.streams[oldest:], q.streams[oldest+1:])
			q.streams[len(q.streams)-1] = videoStream{}
			q.streams = q.streams[:len(q.streams)-1]
		}
	}
}

// Pop removes and returns the next packet in round-robin stream order.
func (q *VideoQueue) Pop() *SharedPayload {
	first := q.streams[0]
	pkt := first.front().packet
	q.dropFront(&first)
	if first.count == 0 {
		copy(q.streams, q.streams[1:])
		q.streams[len(q.streams)-1] = videoStream{}
		q.streams = q.streams[:len(q.streams)-1]
	} else {
		copy(q.streams, q.streams[1:])
		q.streams[len(q.streams)-1] = first
	}
	return pkt
}

// Discard removes queued packets matching sender (0 = any) and kind (0 = any).
func (q *VideoQueue) Discard(sender, kind int) {
	dst := 0
	for i := range q.streams {
		s := &q.streams[i]
		if (sender == 0 || s.sender == sender) && (kind == 0 || s.kind == kind) {
			q.clearStream(s)
		} else {
			q.streams[dst] = *s
			dst++
		}
	}
	for i := dst; i < len(q.streams); i++ {
		q.streams[i] = videoStream{}
	}
	q.streams = q.streams[:dst]
}

// ChatKind classifies frames queued on the main WebSocket connection.
type ChatKind int

const (
	ChatText ChatKind = iota
	ChatVoice
	ChatScreenAudio
)

// ChatFrame is a single queued item on the main WebSocket.
type ChatFrame struct {
	Kind    ChatKind
	Payload *SharedPayload
}

const maxScreenAudioPackets = 6 // 120 ms of stereo PCM

// ChatQueue preserves WebSocket order while keeping screen audio out of the microphone and text budgets.
type ChatQueue struct {
	queue         []ChatFrame
	head          int
	bytes         int
	screenPackets int
}

// Empty reports whether the queue has no frames.
func (q *ChatQueue) Empty() bool {
	return q.head >= len(q.queue)
}

func (q *ChatQueue) compactIfNeeded() {
	if q.head == 0 {
		return
	}
	n := len(q.queue) - q.head
	if n == 0 {
		q.queue = q.queue[:0]
		q.head = 0
		return
	}
	if q.head >= cap(q.queue)/2 {
		copy(q.queue[:n], q.queue[q.head:])
		for i := n; i < len(q.queue); i++ {
			q.queue[i] = ChatFrame{}
		}
		q.queue = q.queue[:n]
		q.head = 0
	}
}

// Push enqueues a frame. Returning false indicates reliable queue overflow (peer should disconnect).
func (q *ChatQueue) Push(payload *SharedPayload, kind ChatKind) bool {
	if kind == ChatScreenAudio {
		if q.screenPackets == maxScreenAudioPackets {
			for i := q.head; i < len(q.queue); i++ {
				if q.queue[i].Kind == ChatScreenAudio {
					copy(q.queue[i:], q.queue[i+1:])
					q.queue[len(q.queue)-1] = ChatFrame{}
					q.queue = q.queue[:len(q.queue)-1]
					q.screenPackets--
					break
				}
			}
		}
		q.screenPackets++
	} else {
		count := (len(q.queue) - q.head) - q.screenPackets
		if kind == ChatVoice && (count >= 24 || q.bytes > 1024*1024) {
			return true
		}
		if count >= 256 || q.bytes > 4*1024*1024 {
			return false
		}
		q.bytes += len(payload.Data)
	}
	q.compactIfNeeded()
	q.queue = append(q.queue, ChatFrame{Kind: kind, Payload: payload})
	return true
}

// Pop removes and returns the front frame.
func (q *ChatQueue) Pop() ChatFrame {
	next := q.queue[q.head]
	q.queue[q.head] = ChatFrame{}
	q.head++
	if q.head == len(q.queue) {
		q.queue = q.queue[:0]
		q.head = 0
	} else {
		q.compactIfNeeded()
	}
	if next.Kind == ChatScreenAudio {
		q.screenPackets--
	} else {
		q.bytes -= len(next.Payload.Data)
	}
	return next
}

// DiscardScreenAudio drops all queued screen audio packets while preserving text and voice frames.
func (q *ChatQueue) DiscardScreenAudio() {
	if q.screenPackets == 0 {
		return
	}
	dst := 0
	for i := q.head; i < len(q.queue); i++ {
		if q.queue[i].Kind != ChatScreenAudio {
			q.queue[dst] = q.queue[i]
			dst++
		}
	}
	for i := dst; i < len(q.queue); i++ {
		q.queue[i] = ChatFrame{}
	}
	q.queue = q.queue[:dst]
	q.head = 0
	q.screenPackets = 0
}
