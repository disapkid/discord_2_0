package livekit

import (
	"bytes"
	"crypto/hmac"
	"crypto/sha256"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"os"
	"regexp"
	"strconv"
	"sync"
	"time"

	"doscord/server/internal/application"
)

var (
	urlPattern = regexp.MustCompile(`^(ws|wss)://([a-zA-Z0-9.-]+|\[[a-fA-F0-9:]+\])(?::([0-9]{1,5}))?/?$`)
	apiPattern = regexp.MustCompile(`^http://127\.0\.0\.1:([0-9]{1,5})$`)
	jwtHeader  = base64.RawURLEncoding.EncodeToString([]byte(`{"alg":"HS256","typ":"JWT"}`))
)

type job struct {
	due     time.Time
	room    string
	attempt int
}

// Control implements application.RtcControl with local HS256 JWT signing and async Twirp DeleteRoom.
type Control struct {
	endpoint string
	key      string
	secret   []byte
	api      string
	client   *http.Client

	mu       sync.Mutex
	pending  []job
	stopping bool
	overflow bool
	wake     chan struct{}
	done     chan struct{}
}

// MakeLiveKit validates LiveKit credentials and starts the room-retirement worker, or returns (nil, nil) if disabled.
func MakeLiveKit(url, key, secret, api string) (*Control, error) {
	if url == "" && key == "" && secret == "" && api == "" {
		return nil, nil
	}
	parts := urlPattern.FindStringSubmatch(url)
	if len(url) > 320 || parts == nil {
		return nil, errors.New("KRUG_LIVEKIT_URL must use wss://host[:port] or loopback ws://")
	}
	if parts[1] == "ws" && parts[2] != "127.0.0.1" && parts[2] != "localhost" && parts[2] != "[::1]" {
		return nil, errors.New("KRUG_LIVEKIT_URL must use wss://host[:port] or loopback ws://")
	}
	if parts[3] != "" {
		port, err := strconv.Atoi(parts[3])
		if err != nil || port < 1 || port > 65535 {
			return nil, errors.New("KRUG_LIVEKIT_URL must use wss://host[:port] or loopback ws://")
		}
	}
	if len(key) == 0 || len(key) > 128 || !isKeyChars(key) {
		return nil, errors.New("Invalid KRUG_LIVEKIT_KEY")
	}
	if len(secret) < 32 || len(secret) > 512 || !isSecretChars(secret) {
		return nil, errors.New("Invalid KRUG_LIVEKIT_SECRET")
	}
	if api != "http://livekit:7880" {
		apiParts := apiPattern.FindStringSubmatch(api)
		if apiParts == nil {
			return nil, errors.New("KRUG_LIVEKIT_API must point to LiveKit in Compose or on loopback")
		}
		port, err := strconv.Atoi(apiParts[1])
		if err != nil || port < 1 || port > 65535 {
			return nil, errors.New("KRUG_LIVEKIT_API must point to LiveKit in Compose or on loopback")
		}
	}

	transport := &http.Transport{
		DialContext: (&net.Dialer{
			Timeout:   250 * time.Millisecond,
			KeepAlive: 30 * time.Second,
		}).DialContext,
		MaxIdleConns:        4,
		MaxIdleConnsPerHost: 4,
		IdleConnTimeout:     60 * time.Second,
		ResponseHeaderTimeout: 500 * time.Millisecond,
	}
	client := &http.Client{
		Transport: transport,
		Timeout:   900 * time.Millisecond,
		CheckRedirect: func(*http.Request, []*http.Request) error {
			return http.ErrUseLastResponse
		},
	}

	c := &Control{
		endpoint: url,
		key:      key,
		secret:   []byte(secret),
		api:      api,
		client:   client,
		wake:     make(chan struct{}, 1),
		done:     make(chan struct{}),
	}
	go c.run()
	return c, nil
}

func isKeyChars(s string) bool {
	for i := 0; i < len(s); i++ {
		c := s[i]
		if !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-') {
			return false
		}
	}
	return true
}

func isSecretChars(s string) bool {
	for i := 0; i < len(s); i++ {
		if s[i] <= 32 || s[i] >= 127 {
			return false
		}
	}
	return true
}

func (c *Control) URL() string {
	return c.endpoint
}

func (c *Control) Close() {
	c.mu.Lock()
	c.stopping = true
	c.mu.Unlock()
	select {
	case c.wake <- struct{}{}:
	default:
	}
	<-c.done
	c.client.CloseIdleConnections()
}

func (c *Control) sign(claims any) (string, error) {
	payload, err := application.MarshalJSON(claims)
	if err != nil {
		return "", err
	}
	data := jwtHeader + "." + base64.RawURLEncoding.EncodeToString(payload)
	mac := hmac.New(sha256.New, c.secret)
	mac.Write([]byte(data))
	sig := mac.Sum(nil)
	return data + "." + base64.RawURLEncoding.EncodeToString(sig), nil
}

type videoGrant struct {
	RoomJoin          bool     `json:"roomJoin,omitempty"`
	RoomCreate        bool     `json:"roomCreate,omitempty"`
	Room              string   `json:"room,omitempty"`
	CanSubscribe      *bool    `json:"canSubscribe,omitempty"`
	CanPublish        *bool    `json:"canPublish,omitempty"`
	CanPublishData    *bool    `json:"canPublishData,omitempty"`
	CanPublishSources []string `json:"canPublishSources,omitempty"`
}

type jwtClaims struct {
	Iss   string     `json:"iss"`
	Sub   string     `json:"sub,omitempty"`
	Nbf   int64      `json:"nbf"`
	Exp   int64      `json:"exp"`
	Video videoGrant `json:"video"`
}

func (c *Control) Issue(room string, user int, subscribe bool, publish []string, now int64) (string, error) {
	canPub := len(publish) > 0
	noData := false
	grant := videoGrant{
		RoomJoin:       true,
		Room:           room,
		CanSubscribe:   &subscribe,
		CanPublish:     &canPub,
		CanPublishData: &noData,
	}
	if len(publish) > 0 {
		grant.CanPublishSources = publish
	}
	return c.sign(jwtClaims{
		Iss:   c.key,
		Sub:   strconv.Itoa(user),
		Nbf:   now - 5,
		Exp:   now + 90,
		Video: grant,
	})
}

func (c *Control) Retire(room string) {
	c.enqueue(job{room: room, attempt: 0})
}

func (c *Control) enqueue(j job) {
	c.mu.Lock()
	if c.stopping {
		c.mu.Unlock()
		return
	}
	if len(c.pending) >= 128 {
		c.overflow = true
		if j.attempt > 0 {
			c.mu.Unlock()
			return
		}
		// Drop earliest due job.
		copy(c.pending, c.pending[1:])
		c.pending = c.pending[:len(c.pending)-1]
	}
	j.due = time.Now().Add(time.Duration(j.attempt) * 150 * time.Millisecond)
	// Keep pending sorted by due time (max 128 items, binary/linear insert is tiny).
	pos := len(c.pending)
	for pos > 0 && c.pending[pos-1].due.After(j.due) {
		pos--
	}
	c.pending = append(c.pending, job{})
	copy(c.pending[pos+1:], c.pending[pos:])
	c.pending[pos] = j
	c.mu.Unlock()

	select {
	case c.wake <- struct{}{}:
	default:
	}
}

func (c *Control) deleteRoom(room string) bool {
	now := time.Now().Unix()
	token, err := c.sign(jwtClaims{
		Iss:   c.key,
		Nbf:   now - 5,
		Exp:   now + 15,
		Video: videoGrant{RoomCreate: true},
	})
	if err != nil {
		return false
	}
	body, err := application.MarshalJSON(struct {
		Room string `json:"room"`
	}{Room: room})
	if err != nil {
		return false
	}
	req, err := http.NewRequest(http.MethodPost, c.api+"/twirp/livekit.RoomService/DeleteRoom", bytes.NewReader(body))
	if err != nil {
		return false
	}
	req.Header.Set("Authorization", "Bearer "+token)
	req.Header.Set("Content-Type", "application/json")
	resp, err := c.client.Do(req)
	if err != nil {
		return false
	}
	defer resp.Body.Close()
	raw, _ := io.ReadAll(io.LimitReader(resp.Body, 16384))
	if resp.StatusCode == http.StatusNotFound {
		var parsed struct {
			Code string `json:"code"`
		}
		if json.Unmarshal(raw, &parsed) == nil && parsed.Code == "not_found" {
			return true
		}
		return false
	}
	return resp.StatusCode == http.StatusOK
}

func (c *Control) run() {
	defer close(c.done)
	var timer *time.Timer
	defer func() {
		if timer != nil {
			timer.Stop()
		}
	}()

	for {
		c.mu.Lock()
		if c.stopping {
			c.mu.Unlock()
			return
		}
		if len(c.pending) == 0 {
			c.mu.Unlock()
			<-c.wake
			continue
		}
		now := time.Now()
		wait := c.pending[0].due.Sub(now)
		if wait > 0 {
			c.mu.Unlock()
			if timer == nil {
				timer = time.NewTimer(wait)
			} else {
				if !timer.Stop() {
					select {
					case <-timer.C:
					default:
					}
				}
				timer.Reset(wait)
			}
			select {
			case <-timer.C:
			case <-c.wake:
			}
			continue
		}
		current := c.pending[0]
		copy(c.pending, c.pending[1:])
		c.pending[len(c.pending)-1] = job{}
		c.pending = c.pending[:len(c.pending)-1]
		dropped := c.overflow
		c.overflow = false
		c.mu.Unlock()

		if dropped {
			fmt.Fprintln(os.Stderr, "LiveKit: очередь закрытия комнат переполнена.")
		}
		if c.deleteRoom(current.room) {
			continue
		}
		current.attempt++
		if current.attempt < 3 {
			c.enqueue(current)
		} else {
			fmt.Fprintln(os.Stderr, "LiveKit: не удалось закрыть прежнюю комнату.")
		}
	}
}
