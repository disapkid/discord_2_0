package network

import (
	"errors"
	"fmt"
	"os"
	"strconv"
	"strings"

	"doscord/server/internal/application"
	"doscord/server/internal/domain"
	"doscord/server/internal/infrastructure/livekit"
)

// Settings holds validated runtime configuration read from KRUG_* environment variables.
type Settings struct {
	Host     string
	Origin   string
	Database string
	Name     string
	Port     int
	Closed   bool
}

func envOr(key, fallback string) string {
	if v := os.Getenv(key); v != "" {
		return v
	}
	return fallback
}

// ReadLiveKit creates a LiveKit controller from KRUG_LIVEKIT_* environment variables, or (nil, nil) if unset.
func ReadLiveKit() (*livekit.Control, error) {
	return livekit.MakeLiveKit(
		envOr("KRUG_LIVEKIT_URL", ""),
		envOr("KRUG_LIVEKIT_KEY", ""),
		envOr("KRUG_LIVEKIT_SECRET", ""),
		envOr("KRUG_LIVEKIT_API", ""),
	)
}

// Invitation returns the server invite code from KRUG_INVITE or persists a new one in <db>.invite.
func Invitation(dbPath string, id application.Identity) (string, error) {
	code := envOr("KRUG_INVITE", "")
	if code == "" {
		path := dbPath + ".invite"
		if raw, err := os.ReadFile(path); err == nil {
			fields := strings.Fields(string(raw))
			if len(fields) > 0 {
				code = fields[0]
			}
		} else if errors.Is(err, os.ErrNotExist) {
			tok, err := id.Token()
			if err != nil {
				return "", err
			}
			code = tok[:24]
			if err := os.WriteFile(path, []byte(code+"\n"), 0o600); err != nil {
				return "", fmt.Errorf("Cannot save invite %s: %w", path, err)
			}
		} else {
			return "", fmt.Errorf("Cannot read invite %s: %w", path, err)
		}
		fmt.Printf("Код приглашения хранится в %s\n", path)
	}
	if len(code) < 12 || len(code) > 128 || !isInviteChars(code) {
		return "", errors.New("KRUG_INVITE must have 12–128 letters, digits, - or _")
	}
	return code, nil
}

func isInviteChars(s string) bool {
	for i := 0; i < len(s); i++ {
		c := s[i]
		if !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-') {
			return false
		}
	}
	return true
}

// ReadSettings parses and validates server configuration from environment variables.
func ReadSettings() (Settings, error) {
	origin := envOr("KRUG_ORIGIN", "")
	host := envOr("KRUG_BIND", "127.0.0.1")
	if host != "127.0.0.1" && host != "::1" && origin == "" {
		return Settings{}, errors.New("Set KRUG_ORIGIN for non-loopback HTTP behind HTTPS")
	}
	portStr := envOr("KRUG_PORT", "8787")
	port, err := strconv.Atoi(portStr)
	if err != nil || port < 1 || port > 65535 {
		return Settings{}, errors.New("Invalid KRUG_PORT")
	}
	if origin != "" && (!strings.HasPrefix(origin, "https://") || strings.IndexByte(origin[8:], '/') >= 0) {
		return Settings{}, errors.New("KRUG_ORIGIN must be https://host[:port] without a trailing slash")
	}
	registration := envOr("KRUG_REGISTRATION", "open")
	if registration != "open" && registration != "closed" {
		return Settings{}, errors.New("KRUG_REGISTRATION must be open or closed")
	}
	name := envOr("KRUG_NAME", "Доскорд")
	if len(name) > 128 || !domain.ValidUTF8(name) {
		return Settings{}, errors.New("Invalid KRUG_NAME")
	}
	return Settings{
		Host:     host,
		Origin:   origin,
		Database: envOr("KRUG_DB", "krug.sqlite"),
		Name:     name,
		Port:     port,
		Closed:   registration == "closed",
	}, nil
}
