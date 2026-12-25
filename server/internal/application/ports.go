package application

import "doscord/server/internal/domain"

const SessionLifetime int64 = 30 * 24 * 3600

// Session holds the authenticated user ID and newly minted plaintext session token.
type Session struct {
	User  int
	Token string
}

// ErrorReason classifies HTTP-level request failures.
type ErrorReason int

const (
	ReasonUnauthorized ErrorReason = iota
	ReasonForbidden
	ReasonRateLimited
)

// RequestError represents an auth/permission/rate-limit failure mapped to 401/403/429.
type RequestError struct {
	Reason ErrorReason
	Msg    string
}

func (e *RequestError) Error() string {
	return e.Msg
}

func NewRequestError(reason ErrorReason, msg string) *RequestError {
	return &RequestError{Reason: reason, Msg: msg}
}

// Identity provides cryptographic helpers injected from infrastructure.
type Identity interface {
	Token() (string, error)
	Digest(value string) string
	Equal(a, b string) bool
	PasswordHash(password, salt string) (string, error)
}

// RtcControl signs LiveKit tokens locally and enqueues asynchronous room retirement.
type RtcControl interface {
	URL() string
	Issue(room string, user int, subscribe bool, publish []string, now int64) (string, error)
	Retire(room string)
}

// Attachments persists and removes binary attachment files.
type Attachments interface {
	Save(id string, data []byte) error
	Remove(id string)
}

// Outbox is the producer-side contract for non-blocking per-connection delivery.
type Outbox interface {
	Push(payload *domain.SharedPayload, kind domain.ChatKind)
	PushVideo(sender, kind int, packet *domain.SharedPayload, frame domain.FrameType)
	DiscardVideo(sender, kind int)
	DiscardScreenAudio()
	Stop()
	Done() bool
}

// Store is the persistence boundary serialized by Hub.
type Store interface {
	Users() ([]UserRecord, error)
	AddUser(name, hash string) (int, error)
	SetRole(user int, role string) error
	SetBanned(user int, banned bool) error
	IsBanned(user int) (bool, error)
	Credentials(name string) (int, string, error)
	SaveSession(user int, digest string, expires int64) error
	LookupSession(digest string, now int64) (int, error)
	RevokeSession(digest string) error

	Channels() ([]Channel, error)
	ChannelsFor(user int) ([]Channel, error)
	AddChannel(name string) (Channel, error)
	VoiceRooms() ([]VoiceRoom, error)
	AddVoiceRoom(name string) (VoiceRoom, error)
	RenameChannel(id int, name string) error
	DeleteChannel(id int) ([]string, error)
	OpenDM(user, peer int) (Channel, error)
	CanRead(user, channel int) (bool, error)
	IsDM(channel int) (bool, error)
	ChannelOf(message int) (int, error)
	HasFile(user int, id string) (bool, error)

	History(channel, before int) ([]Message, error)
	Search(user, channel int, query string) ([]Message, error)
	Pins(channel int) ([]Message, error)
	Pin(id int) (Message, error)
	Post(user, channel int, body, nonce string, reply int, file *FileInfo) (Message, error)
	Edit(user, id int, body string) (Message, error)
	Erase(user, id int) (EraseResult, error)
	React(user, id int, emoji string) (Message, error)
}
