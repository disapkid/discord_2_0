package network

import (
	"errors"
	"fmt"
	"io"
	"net/http"
	"os"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"doscord/server/internal/application"
	"doscord/server/internal/domain"
	"doscord/server/internal/infrastructure/files"
)

const (
	maxUploadBodyBytes = 26 * 1024 * 1024
	maxAttachmentBytes = 25 * 1024 * 1024
	maxJSONBodyBytes   = 16384

	httpBodyReadTimeout  = 10 * time.Second
	httpStreamIOTimeout  = 15 * time.Second
	httpWriteRespTimeout = 10 * time.Second
	maxConcurrentUploads = 4
)

var fileCopyBufPool = sync.Pool{
	New: func() any {
		buf := make([]byte, 32*1024)
		return &buf
	},
}

type uploadForm struct {
	channel  string
	body     string
	nonce    string
	filename string
	content  []byte
	reply    string
	hasReply bool
}

// deadlineReader refreshes the underlying connection read deadline on each Read so
// stalled clients time out without cutting off legitimate large uploads.
type deadlineReader struct {
	r       io.Reader
	rc      *http.ResponseController
	timeout time.Duration
}

func (d *deadlineReader) Read(p []byte) (int, error) {
	_ = d.rc.SetReadDeadline(time.Now().Add(d.timeout))
	return d.r.Read(p)
}

// deadlineWriter refreshes the underlying connection write deadline on each Write so
// stalled downloaders time out cleanly without blocking the worker pool.
type deadlineWriter struct {
	w       io.Writer
	rc      *http.ResponseController
	timeout time.Duration
}

func (d *deadlineWriter) Write(p []byte) (int, error) {
	_ = d.rc.SetWriteDeadline(time.Now().Add(d.timeout))
	return d.w.Write(p)
}

// Handler binds HTTP and WebSocket routes to Hub and FileStorage.
type Handler struct {
	hub      *application.Hub
	files    *files.FileStorage
	id       application.Identity
	origin   string
	workers  chan struct{}
	uploads  chan struct{}
	inflight atomic.Int32

	wsMu      sync.Mutex
	wsClosing bool
	wsConns   map[*wsConnection]struct{}
	wsWG      sync.WaitGroup
}

// NewHandler creates the root HTTP/WebSocket handler with bounded worker concurrency.
func NewHandler(hub *application.Hub, storage *files.FileStorage, id application.Identity, origin string) *Handler {
	return &Handler{
		hub:     hub,
		files:   storage,
		id:      id,
		origin:  origin,
		workers: make(chan struct{}, maxHTTPWorkers),
		uploads: make(chan struct{}, maxConcurrentUploads),
		wsConns: make(map[*wsConnection]struct{}, 48),
	}
}

// CloseAllWebSockets terminates all active hijacked WebSocket connections and waits for Hub cleanup.
func (h *Handler) CloseAllWebSockets() {
	h.wsMu.Lock()
	h.wsClosing = true
	conns := make([]*wsConnection, 0, len(h.wsConns))
	for c := range h.wsConns {
		conns = append(conns, c)
	}
	h.wsMu.Unlock()

	for _, c := range conns {
		c.Stop()
	}
	h.wsWG.Wait()
}

func (h *Handler) sessionDigest(r *http.Request) string {
	cookie, err := r.Cookie("krug_session")
	if err != nil || len(cookie.Value) != 64 {
		return ""
	}
	return h.id.Digest(cookie.Value)
}

func (h *Handler) authenticated(sid string) bool {
	if sid == "" {
		return false
	}
	uid, err := h.hub.CurrentUser(sid)
	return err == nil && uid != 0
}

func validOrigin(r *http.Request, configured string) bool {
	origins := r.Header.Values("Origin")
	if len(origins) != 1 {
		return false
	}
	value := origins[0]
	if configured != "" {
		return value == configured
	}
	host := r.Host
	searchFrom := 0
	if strings.HasPrefix(host, "[::1]") {
		searchFrom = 5
	}
	colon := -1
	if idx := strings.IndexByte(host[searchFrom:], ':'); idx >= 0 {
		colon = searchFrom + idx
	}
	name := host
	if colon >= 0 {
		name = host[:colon]
	}
	if name != "127.0.0.1" && name != "localhost" && name != "[::1]" {
		return false
	}
	if colon >= 0 {
		portPart := host[colon+1:]
		if len(portPart) == 0 {
			return false
		}
		for i := 0; i < len(portPart); i++ {
			if portPart[i] < '0' || portPart[i] > '9' {
				return false
			}
		}
	}
	return value == "http://"+host
}

func setSecurityHeaders(w http.ResponseWriter) {
	hdr := w.Header()
	hdr.Set("Cache-Control", "no-store")
	hdr.Set("X-Content-Type-Options", "nosniff")
}

func writeJSON(w http.ResponseWriter, status int, body []byte) {
	rc := http.NewResponseController(w)
	_ = rc.SetWriteDeadline(time.Now().Add(httpWriteRespTimeout))
	setSecurityHeaders(w)
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	_, _ = w.Write(body)
	_ = rc.Flush()
	_ = rc.SetWriteDeadline(time.Time{})
}

func writeError(w http.ResponseWriter, status int, msg string) {
	body := application.MustMarshalJSON(struct {
		Error string `json:"error"`
	}{Error: msg})
	writeJSON(w, status, body)
}

func (h *Handler) acquireWorker(w http.ResponseWriter, r *http.Request) (func(), bool) {
	if h.inflight.Add(1) > maxHTTPInflight {
		h.inflight.Add(-1)
		writeError(w, http.StatusTooManyRequests, "Сервер занят. Повторите запрос позже.")
		return nil, false
	}
	select {
	case h.workers <- struct{}{}:
		return func() {
			<-h.workers
			h.inflight.Add(-1)
		}, true
	case <-r.Context().Done():
		h.inflight.Add(-1)
		return nil, false
	}
}

func (h *Handler) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	if badStatus := checkHeaderLimits(r); badStatus != 0 {
		if badStatus == http.StatusForbidden {
			writeError(w, http.StatusForbidden, "Проверьте адрес сервера.")
		} else {
			writeError(w, http.StatusBadRequest, "Некорректный запрос.")
		}
		return
	}

	path := r.URL.Path
	isWS := path == "/ws" || path == "/video"
	sid := h.sessionDigest(r)

	if (isWS || r.Method == http.MethodPost) && !validOrigin(r, h.origin) {
		writeError(w, http.StatusForbidden, "Проверьте адрес сервера.")
		return
	}
	if (isWS || strings.HasPrefix(path, "/api/files")) && !h.authenticated(sid) {
		writeError(w, http.StatusUnauthorized, "Войдите снова.")
		return
	}
	if !isWS && (r.Header.Get("Upgrade") != "" || len(path) > 128 ||
		(path != "/health" && !strings.HasPrefix(path, "/api/"))) {
		writeError(w, http.StatusNotFound, "Адрес не найден.")
		return
	}
	if isWS {
		if r.Method != http.MethodGet ||
			r.Header.Get("Sec-WebSocket-Version") != "13" ||
			len(r.Header.Get("Sec-WebSocket-Key")) != 24 {
			writeError(w, http.StatusBadRequest, "Некорректный запрос.")
			return
		}
		h.serveWebSocket(w, r, sid, path == "/video")
		return
	}

	if r.Method != http.MethodGet && r.Method != http.MethodPost {
		writeError(w, http.StatusMethodNotAllowed, "Метод не поддерживается.")
		return
	}

	// Lightweight health check never waits behind PBKDF2 or file transfers.
	if r.Method == http.MethodGet && path == "/health" {
		w.Header().Set("X-Krug", "1")
		writeJSON(w, http.StatusOK, []byte(`{"ok":true}`))
		return
	}

	h.serveAPI(w, r, path, sid)
}

func (h *Handler) serveAPI(w http.ResponseWriter, r *http.Request, path, sid string) {
	if r.Method == http.MethodPost {
		switch path {
		case "/api/register", "/api/login":
			// Read and validate the small JSON body with a strict deadline BEFORE acquiring a worker slot.
			rc := http.NewResponseController(w)
			_ = rc.SetReadDeadline(time.Now().Add(httpBodyReadTimeout))
			raw, err := io.ReadAll(io.LimitReader(r.Body, maxJSONBodyBytes+1))
			if err != nil {
				writeError(w, http.StatusBadRequest, "Некорректный запрос.")
				return
			}
			cmd, err := application.ParseJSON(raw)
			if err != nil {
				h.handleErr(w, err)
				return
			}
			release, ok := h.acquireWorker(w, r)
			if !ok {
				return
			}
			sess, err := h.hub.Authenticate(cmd, path == "/api/register")
			release()
			if err != nil {
				h.handleErr(w, err)
				return
			}
			cookie := fmt.Sprintf("krug_session=%s; Path=/; Max-Age=%d; HttpOnly; SameSite=Strict",
				sess.Token, application.SessionLifetime)
			if h.origin != "" {
				cookie += "; Secure"
			}
			w.Header().Add("Set-Cookie", cookie)
			writeJSON(w, http.StatusOK, application.MustMarshalJSON(struct {
				Me int `json:"me"`
			}{Me: sess.User}))
			return

		case "/api/logout":
			release, ok := h.acquireWorker(w, r)
			if !ok {
				return
			}
			err := h.hub.Logout(sid)
			release()
			if err != nil {
				h.handleErr(w, err)
				return
			}
			w.Header().Add("Set-Cookie", "krug_session=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict")
			writeJSON(w, http.StatusOK, []byte(`{"ok":true}`))
			return

		case "/api/files":
			h.serveUpload(w, r, sid)
			return
		}
		writeError(w, http.StatusNotFound, "Адрес не найден.")
		return
	}

	// GET routes
	switch {
	case path == "/api/me":
		release, ok := h.acquireWorker(w, r)
		if !ok {
			return
		}
		uid, err := h.hub.CurrentUser(sid)
		release()
		if err != nil {
			h.handleErr(w, err)
			return
		}
		if uid == 0 {
			writeError(w, http.StatusUnauthorized, "Войдите снова.")
			return
		}
		writeJSON(w, http.StatusOK, application.MustMarshalJSON(struct {
			Me int `json:"me"`
		}{Me: uid}))
		return

	case path == "/api/invite":
		release, ok := h.acquireWorker(w, r)
		if !ok {
			return
		}
		code, err := h.hub.Invitation(sid)
		release()
		if err != nil {
			h.handleErr(w, err)
			return
		}
		writeJSON(w, http.StatusOK, application.MustMarshalJSON(struct {
			Invite string `json:"invite"`
		}{Invite: code}))
		return

	case strings.HasPrefix(path, "/api/files/"):
		id := path[len("/api/files/"):]
		filePath := h.files.PathFor(id)
		if filePath == "" {
			writeError(w, http.StatusNotFound, "Файл недоступен.")
			return
		}
		allowed, err := h.hub.CanDownload(sid, id)
		if err != nil {
			h.handleErr(w, err)
			return
		}
		if !allowed {
			writeError(w, http.StatusNotFound, "Файл недоступен.")
			return
		}
		f, err := os.Open(filePath)
		if err != nil {
			writeError(w, http.StatusNotFound, "Файл недоступен.")
			return
		}
		defer f.Close()
		info, err := f.Stat()
		if err != nil || !info.Mode().IsRegular() {
			writeError(w, http.StatusNotFound, "Файл недоступен.")
			return
		}
		// Stream outside h.workers with a sliding write deadline so slow downloaders never starve HTTP API.
		rc := http.NewResponseController(w)
		_ = rc.SetWriteDeadline(time.Now().Add(httpStreamIOTimeout))
		setSecurityHeaders(w)
		w.Header().Set("Content-Type", "application/octet-stream")
		w.Header().Set("Content-Disposition", "attachment")
		w.Header().Set("Content-Length", strconv.FormatInt(info.Size(), 10))
		w.WriteHeader(http.StatusOK)

		bufPtr := fileCopyBufPool.Get().(*[]byte)
		defer fileCopyBufPool.Put(bufPtr)
		dw := &deadlineWriter{w: w, rc: rc, timeout: httpStreamIOTimeout}
		_, _ = io.CopyBuffer(dw, f, *bufPtr)
		_ = rc.Flush()
		_ = rc.SetWriteDeadline(time.Time{})
		return
	}

	writeError(w, http.StatusNotFound, "Адрес не найден.")
}

func (h *Handler) serveUpload(w http.ResponseWriter, r *http.Request, sid string) {
	// Bound concurrent large multipart buffers independently of the general API worker pool.
	select {
	case h.uploads <- struct{}{}:
		defer func() { <-h.uploads }()
	default:
		writeError(w, http.StatusTooManyRequests, "Сервер занят. Повторите запрос позже.")
		return
	}

	rc := http.NewResponseController(w)
	_ = rc.SetReadDeadline(time.Now().Add(httpStreamIOTimeout))
	limited := http.MaxBytesReader(w, r.Body, maxUploadBodyBytes)
	r.Body = io.NopCloser(&deadlineReader{r: limited, rc: rc, timeout: httpStreamIOTimeout})

	mr, err := r.MultipartReader()
	if err != nil {
		writeError(w, http.StatusBadRequest, "Не удалось прочитать файл.")
		return
	}
	var form uploadForm
	readErr := func(err error) {
		var maxErr *http.MaxBytesError
		if errors.As(err, &maxErr) {
			writeError(w, http.StatusRequestEntityTooLarge, "Выберите непустой файл размером до 25 МБ.")
			return
		}
		writeError(w, http.StatusBadRequest, "Не удалось прочитать файл.")
	}
	for {
		part, err := mr.NextPart()
		if errors.Is(err, io.EOF) {
			break
		}
		if err != nil {
			readErr(err)
			return
		}
		name := part.FormName()
		switch {
		case name == "file" && part.FileName() != "":
			form.filename = part.FileName()
			data, err := io.ReadAll(io.LimitReader(part, maxAttachmentBytes+1))
			_ = part.Close()
			if err != nil {
				readErr(err)
				return
			}
			form.content = data
		case name == "channel":
			b, err := io.ReadAll(io.LimitReader(part, 64))
			_ = part.Close()
			if err != nil {
				readErr(err)
				return
			}
			form.channel = string(b)
		case name == "body":
			b, err := io.ReadAll(io.LimitReader(part, 32*1024))
			_ = part.Close()
			if err != nil {
				readErr(err)
				return
			}
			form.body = string(b)
		case name == "reply":
			b, err := io.ReadAll(io.LimitReader(part, 64))
			_ = part.Close()
			if err != nil {
				readErr(err)
				return
			}
			form.reply = string(b)
			form.hasReply = true
		case name == "nonce":
			b, err := io.ReadAll(io.LimitReader(part, 512))
			_ = part.Close()
			if err != nil {
				readErr(err)
				return
			}
			form.nonce = string(b)
		default:
			_, _ = io.Copy(io.Discard, part)
			_ = part.Close()
		}
	}

	if form.filename == "" {
		writeError(w, http.StatusBadRequest, "Не удалось прочитать файл.")
		return
	}
	if len(form.content) == 0 || len(form.content) > maxAttachmentBytes ||
		len(form.filename) > 512 || !domain.ValidUTF8(form.filename) {
		writeError(w, http.StatusBadRequest, "Выберите непустой файл размером до 25 МБ.")
		return
	}
	channel, err := strconv.Atoi(strings.TrimSpace(form.channel))
	if err != nil {
		writeError(w, http.StatusBadRequest, "Неверный номер канала.")
		return
	}
	reply := 0
	if form.hasReply {
		reply, err = strconv.Atoi(strings.TrimSpace(form.reply))
		if err != nil {
			writeError(w, http.StatusBadRequest, "Неверный номер канала.")
			return
		}
	}
	if !domain.ValidUTF8(form.body) || !domain.ValidUTF8(form.nonce) {
		writeError(w, http.StatusBadRequest, "Некорректный текст.")
		return
	}
	msgID, err := h.hub.Upload(sid, channel, reply, form.body, form.nonce, form.filename, form.content)
	if err != nil {
		h.handleErr(w, err)
		return
	}
	writeJSON(w, http.StatusOK, application.MustMarshalJSON(struct {
		ID int `json:"id"`
	}{ID: msgID}))
}

func (h *Handler) handleErr(w http.ResponseWriter, err error) {
	var re *application.RequestError
	if errors.As(err, &re) {
		status := http.StatusForbidden
		switch re.Reason {
		case application.ReasonUnauthorized:
			status = http.StatusUnauthorized
		case application.ReasonForbidden:
			status = http.StatusForbidden
		case application.ReasonRateLimited:
			status = http.StatusTooManyRequests
		}
		writeError(w, status, re.Error())
		return
	}
	var ue *domain.UserError
	if errors.As(err, &ue) {
		writeError(w, http.StatusBadRequest, ue.Error())
		return
	}
	if errors.Is(err, application.ErrBadJSON) {
		writeError(w, http.StatusBadRequest, "Некорректный запрос.")
		return
	}
	writeError(w, http.StatusInternalServerError, "Произошла ошибка сервера.")
}
