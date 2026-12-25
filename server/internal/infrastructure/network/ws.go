package network

import (
	"net/http"
	"sync"
	"sync/atomic"
	"time"

	"doscord/server/internal/application"
	"doscord/server/internal/domain"
	"github.com/gorilla/websocket"
)

const (
	wsMaxMessageSize = 1024 * 1024
	wsWriteTimeout   = 5 * time.Second
)

var wsWriteBufferPool = &sync.Pool{}

var wsUpgrader = websocket.Upgrader{
	ReadBufferSize:  4096,
	WriteBufferSize: 4096,
	WriteBufferPool: wsWriteBufferPool,
	CheckOrigin:     func(*http.Request) bool { return true }, // Origin is verified before upgrade.
	Error: func(w http.ResponseWriter, _ *http.Request, status int, _ error) {
		writeError(w, status, "Некорректный запрос.")
	},
}

func prepareTextFrame(data []byte) (any, error) {
	return websocket.NewPreparedMessage(websocket.TextMessage, data)
}

func prepareBinaryFrame(data []byte) (any, error) {
	return websocket.NewPreparedMessage(websocket.BinaryMessage, data)
}

// wsConnection implements application.Outbox with non-blocking domain queues and a dedicated writer goroutine.
type wsConnection struct {
	mu      sync.Mutex
	chat    domain.ChatQueue
	video   *domain.VideoQueue
	stopped bool

	ws          *websocket.Conn
	hub         *application.Hub
	media       bool
	peer        *application.Peer
	videoConn   *application.VideoConnection
	wake        chan struct{}
	closeOnce   sync.Once
	writerDone  chan struct{}
	missedPongs atomic.Int32
	keyAttached atomic.Bool
}

func newWSConnection(hub *application.Hub, ws *websocket.Conn, media bool) *wsConnection {
	return &wsConnection{
		video:      domain.NewVideoQueue(0),
		ws:         ws,
		hub:        hub,
		media:      media,
		wake:       make(chan struct{}, 1),
		writerDone: make(chan struct{}),
	}
}

func (c *wsConnection) signal() {
	select {
	case c.wake <- struct{}{}:
	default:
	}
}

func (c *wsConnection) closeSocket() {
	c.closeOnce.Do(func() {
		_ = c.ws.Close()
	})
}

func (c *wsConnection) Stop() {
	c.mu.Lock()
	already := c.stopped
	c.stopped = true
	c.mu.Unlock()
	if !already {
		c.signal()
		// Close asynchronously so Hub.mu never performs a syscall, while unblocking stalled writers immediately.
		go c.closeSocket()
	}
}

func (c *wsConnection) Done() bool {
	c.mu.Lock()
	done := c.stopped
	c.mu.Unlock()
	return done
}

func (c *wsConnection) Push(payload *domain.SharedPayload, kind domain.ChatKind) {
	c.mu.Lock()
	if !c.stopped {
		if !c.chat.Push(payload, kind) {
			c.stopped = true
			c.mu.Unlock()
			c.signal()
			go c.closeSocket()
			return
		}
		c.signal()
	}
	c.mu.Unlock()
}

func (c *wsConnection) PushVideo(sender, kind int, packet *domain.SharedPayload, frame domain.FrameType) {
	c.mu.Lock()
	if !c.stopped {
		c.video.Push(sender, kind, packet, frame)
		c.signal()
	}
	c.mu.Unlock()
}

func (c *wsConnection) DiscardVideo(sender, kind int) {
	c.mu.Lock()
	c.video.Discard(sender, kind)
	c.mu.Unlock()
}

func (c *wsConnection) DiscardScreenAudio() {
	c.mu.Lock()
	c.chat.DiscardScreenAudio()
	c.mu.Unlock()
}

func (c *wsConnection) popNext() (chatFrame domain.ChatFrame, videoPkt *domain.SharedPayload, stopped bool, hasMore bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.stopped {
		return domain.ChatFrame{}, nil, true, false
	}
	if !c.chat.Empty() {
		chatFrame = c.chat.Pop()
	} else if !c.video.Empty() {
		videoPkt = c.video.Pop()
	}
	hasMore = !c.chat.Empty() || !c.video.Empty()
	return chatFrame, videoPkt, false, hasMore
}

func (c *wsConnection) writePayload(payload *domain.SharedPayload, text bool) error {
	prep := prepareBinaryFrame
	if text {
		prep = prepareTextFrame
	}
	wire, err := payload.Wire(prep)
	if err != nil {
		return err
	}
	if err := c.ws.SetWriteDeadline(time.Now().Add(wsWriteTimeout)); err != nil {
		return err
	}
	return c.ws.WritePreparedMessage(wire.(*websocket.PreparedMessage))
}

func (c *wsConnection) handleTick(ticks *int) bool {
	*ticks++
	if *ticks >= 3 {
		if c.media {
			if !c.keyAttached.Load() {
				c.Stop()
				return false
			}
		} else if !c.hub.Receive(c.peer, application.InputIdle, nil) {
			c.Stop()
			return false
		}
	}
	if *ticks%10 == 0 {
		if c.missedPongs.Load() >= 3 {
			c.Stop()
			return false
		}
		c.missedPongs.Add(1)
		if err := c.ws.SetWriteDeadline(time.Now().Add(wsWriteTimeout)); err != nil {
			c.Stop()
			return false
		}
		if err := c.ws.WriteMessage(websocket.PingMessage, nil); err != nil {
			c.Stop()
			return false
		}
	}
	return true
}

func (c *wsConnection) writeLoop() {
	defer close(c.writerDone)
	defer c.closeSocket()

	ticker := time.NewTicker(time.Second)
	defer ticker.Stop()

	ticks := 0
	for {
		for {
			select {
			case <-ticker.C:
				if !c.handleTick(&ticks) {
					return
				}
			default:
			}
			chatFrame, videoPkt, stopped, hasMore := c.popNext()
			if stopped {
				return
			}
			if videoPkt != nil {
				if err := c.writePayload(videoPkt, false); err != nil {
					c.Stop()
					return
				}
			} else if chatFrame.Payload != nil {
				if err := c.writePayload(chatFrame.Payload, chatFrame.Kind == domain.ChatText); err != nil {
					c.Stop()
					return
				}
			} else {
				break
			}
			if !hasMore {
				break
			}
		}

		select {
		case <-c.wake:
		case <-ticker.C:
			if !c.handleTick(&ticks) {
				return
			}
		}
	}
}

func (h *Handler) serveWebSocket(w http.ResponseWriter, r *http.Request, sid string, media bool) {
	// Security headers are included on the 101 Switching Protocols response as well.
	respHeaders := http.Header{
		"Cache-Control":          []string{"no-store"},
		"X-Content-Type-Options": []string{"nosniff"},
	}
	ws, err := wsUpgrader.Upgrade(w, r, respHeaders)
	if err != nil {
		return
	}

	ws.SetReadLimit(wsMaxMessageSize)
	conn := newWSConnection(h.hub, ws, media)

	h.wsMu.Lock()
	if h.wsClosing {
		h.wsMu.Unlock()
		conn.closeSocket()
		return
	}
	h.wsConns[conn] = struct{}{}
	h.wsWG.Add(1)
	h.wsMu.Unlock()

	defer func() {
		h.wsMu.Lock()
		delete(h.wsConns, conn)
		h.wsMu.Unlock()
		h.wsWG.Done()
	}()

	ws.SetPongHandler(func(string) error {
		conn.missedPongs.Store(0)
		return nil
	})
	ws.SetPingHandler(func(appData string) error {
		return ws.WriteControl(websocket.PongMessage, []byte(appData), time.Now().Add(wsWriteTimeout))
	})

	if media {
		conn.videoConn = &application.VideoConnection{
			Out:       conn,
			SessionID: sid,
		}
	} else {
		peer, err := h.hub.NewPeerForSession(conn, sid)
		if err != nil || !h.hub.Join(peer) {
			conn.closeSocket()
			return
		}
		conn.peer = peer
	}

	go conn.writeLoop()
	defer func() {
		conn.Stop()
		<-conn.writerDone
		if conn.peer != nil {
			h.hub.Leave(conn.peer)
		} else if conn.videoConn != nil && conn.videoConn.Key != "" {
			h.hub.Detach(conn.videoConn)
		}
	}()

	for {
		msgType, data, err := ws.ReadMessage()
		if err != nil {
			return
		}
		if conn.Done() {
			return
		}
		binary := msgType == websocket.BinaryMessage
		if !binary && msgType != websocket.TextMessage {
			return
		}
		if !binary && !domain.ValidUTF8(string(data)) {
			return
		}
		if conn.peer != nil {
			kind := application.InputText
			if binary {
				kind = application.InputAudio
			}
			if !h.hub.Receive(conn.peer, kind, data) {
				return
			}
			continue
		}

		// Video socket path.
		if conn.videoConn.Key == "" {
			if binary || len(data) != 64 {
				return
			}
			conn.videoConn.Key = string(data)
			conn.keyAttached.Store(true)
			if !h.hub.Attach(conn.videoConn) {
				conn.keyAttached.Store(false)
				conn.videoConn.Key = ""
				return
			}
			continue
		}
		if binary && !h.hub.ReceiveVideo(conn.videoConn, data) {
			return
		}
	}
}
