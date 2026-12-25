package application

import (
	"bytes"
	"encoding/json"
)

// MarshalJSON encodes v to compact JSON without HTML escaping (<, >, &), matching nlohmann/json.
func MarshalJSON(v any) ([]byte, error) {
	var buf bytes.Buffer
	enc := json.NewEncoder(&buf)
	enc.SetEscapeHTML(false)
	if err := enc.Encode(v); err != nil {
		return nil, err
	}
	b := buf.Bytes()
	if len(b) > 0 && b[len(b)-1] == '\n' {
		b = b[:len(b)-1]
	}
	return b, nil
}

// MustMarshalJSON marshals v or panics on unexpected serialization failure.
func MustMarshalJSON(v any) []byte {
	b, err := MarshalJSON(v)
	if err != nil {
		panic(err)
	}
	return b
}

// UserRecord represents a stored user row returned by Store.Users().
type UserRecord struct {
	ID     int    `json:"id"`
	Name   string `json:"name"`
	Role   string `json:"role"`
	Banned bool   `json:"banned"`
}

// PresenceUser extends UserRecord with live online/call state for WebSocket events.
type PresenceUser struct {
	ID            int    `json:"id"`
	Name          string `json:"name"`
	Role          string `json:"role"`
	Banned        bool   `json:"banned"`
	Online        bool   `json:"online"`
	Voice         bool   `json:"voice"`
	Room          int    `json:"room"`
	Muted         bool   `json:"muted"`
	Deaf          bool   `json:"deaf"`
	Camera        bool   `json:"camera"`
	Screen        bool   `json:"screen"`
	ScreenAudio   bool   `json:"screenAudio"`
	ScreenHD      bool   `json:"screenHD"`
	ScreenVP8     bool   `json:"screenVP8"`
	ScreenH264    bool   `json:"screenH264"`
	ScreenViewers *[]int `json:"screenViewers,omitempty"`
}

// Channel represents a text or DM channel visible to a user.
type Channel struct {
	ID   int    `json:"id"`
	Name string `json:"name"`
	Last int    `json:"last"`
	Peer int    `json:"peer,omitempty"`
}

// VoiceRoom represents a public voice room (negative ID).
type VoiceRoom struct {
	ID   int    `json:"id"`
	Name string `json:"name"`
}

// FileInfo describes an attached file stored with a message.
type FileInfo struct {
	ID   string `json:"id"`
	Name string `json:"name,omitempty"`
	Size int64  `json:"size,omitempty"`
	Type string `json:"type,omitempty"`
}

// Message represents a chat message returned to clients.
type Message struct {
	ID        int              `json:"id"`
	User      int              `json:"user"`
	Channel   int              `json:"channel"`
	Body      string           `json:"body"`
	Time      int64            `json:"time"`
	Edited    bool             `json:"edited"`
	Nonce     string           `json:"nonce"`
	Reply     int              `json:"reply"`
	Reactions map[string][]int `json:"reactions"`
	Pinned    bool             `json:"pinned"`
	File      *FileInfo        `json:"file"`
}

// EraseResult carries metadata of a deleted message for attachment cleanup and broadcast.
type EraseResult struct {
	ID      int
	Channel int
	File    *FileInfo
}
