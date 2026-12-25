package application

import (
	"bytes"
	"encoding/binary"

	"doscord/server/internal/domain"
)

var (
	magicKSA1 = []byte("KSA1")
	magicKH26 = []byte("KH26")
	magicKVP8 = []byte("KVP8")
)

func (h *Hub) relay(sender *Peer, frame []byte, video bool) {
	if sender.Call.Room == 0 {
		return
	}
	if _, rtcActive := h.rtcRooms[rtcRoomKey{call: sender.Call.Room, host: 0}]; rtcActive {
		return
	}

	encoding := domain.FrameJpeg
	codec := domain.CodecJpeg
	kind := 0
	// 20 ms of 48 kHz stereo s16le, separate from 960-byte microphone PCM.
	screenAudio := !video && len(frame) == 3844 && bytes.HasPrefix(frame, magicKSA1)

	if video {
		if len(frame) < 4 || len(frame) > 1024*1024 {
			return
		}
		kind = int(frame[0])
		if kind == 1 && sender.Call.Camera {
			if !sender.CameraFrames.AllowNow(30) {
				return
			}
		} else if kind == 2 && sender.Call.Screen {
			if !sender.ScreenFrames.AllowNow(80) {
				return
			}
			if len(frame) >= 5 {
				tag := frame[1:5]
				h264 := bytes.Equal(tag, magicKH26)
				if h264 || bytes.Equal(tag, magicKVP8) {
					// kind | codec | key flag | uint32 LE sequence | encoded frame
					if !sender.Call.ScreenVP8 || (h264 && !sender.Call.ScreenH264) || len(frame) <= 10 ||
						(frame[5] != 0 && frame[5] != 1) {
						return
					}
					if h264 {
						codec = domain.CodecH264
					} else {
						codec = domain.CodecVp8
					}
					if frame[5] == 1 {
						encoding = domain.FrameKey
					} else {
						encoding = domain.FrameDelta
					}
				}
			}
		} else {
			return
		}
	} else if screenAudio {
		if !sender.Call.ScreenAudio || !sender.Call.Screen || sender.Call.Deaf || !sender.VideoReady() ||
			!sender.ScreenAudioFrames.AllowNow(75) {
			return
		}
	} else if sender.Call.Muted || len(frame) != 960 || !sender.Audio.AllowNow(85) {
		return
	}

	var stream domain.Stream
	if video {
		if kind == 1 {
			stream = domain.StreamCamera
		} else {
			stream = domain.StreamScreen
		}
	} else if screenAudio {
		stream = domain.StreamScreenAudio
	} else {
		stream = domain.StreamVoice
	}

	// Build one immutable prefixed buffer shared by all eligible recipients (and lazily prepared once for WS).
	var packet *domain.SharedPayload
	chatKind := domain.ChatVoice
	if screenAudio {
		chatKind = domain.ChatScreenAudio
	}

	for target := range h.peers {
		if target == sender || !target.Call.CanReceive(sender.Call, stream, codec, target.Watching == sender) {
			continue
		}
		if video {
			if target.Video == nil {
				continue
			}
			if packet == nil {
				packet = buildPrefixedPacket(sender.ID, frame)
			}
			target.Video.PushVideo(sender.ID, kind, packet, encoding)
		} else if !screenAudio || target.VideoReady() {
			if packet == nil {
				packet = buildPrefixedPacket(sender.ID, frame)
			}
			target.Out.Push(packet, chatKind)
		}
	}
}

func buildPrefixedPacket(senderID int, frame []byte) *domain.SharedPayload {
	buf := make([]byte, 4+len(frame))
	binary.LittleEndian.PutUint32(buf[:4], uint32(senderID))
	copy(buf[4:], frame)
	return domain.NewSharedPayload(buf)
}
