package network_test

import (
	"bufio"
	"bytes"
	"context"
	"crypto/rand"
	"encoding/base64"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"io"
	"mime/multipart"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"reflect"
	"strconv"
	"strings"
	"sync"
	"testing"
	"time"

	"doscord/server/internal/application"
	"doscord/server/internal/infrastructure/files"
	"doscord/server/internal/infrastructure/identity"
	"doscord/server/internal/infrastructure/livekit"
	"doscord/server/internal/infrastructure/network"
	"doscord/server/internal/infrastructure/sqlite"
	"github.com/gorilla/websocket"
)

type testID struct{}

func (testID) Token() (string, error) { return identity.Token() }
func (testID) Digest(v string) string { return identity.Digest(v) }
func (testID) Equal(a, b string) bool { return identity.Equal(a, b) }
func (testID) PasswordHash(p, s string) (string, error) {
	return identity.PasswordHash(p, s)
}

func prefixID(id int) []byte {
	var b [4]byte
	binary.LittleEndian.PutUint32(b[:], uint32(id))
	return b[:]
}

func findItem(list []any, match map[string]any) map[string]any {
	for _, raw := range list {
		entry, ok := raw.(map[string]any)
		if !ok {
			continue
		}
		allMatch := true
		for k, want := range match {
			got, exists := entry[k]
			if !exists || !jsonEqual(got, want) {
				allMatch = false
				break
			}
		}
		if allMatch {
			return entry
		}
	}
	return nil
}

func jsonEqual(a, b any) bool {
	ab, _ := json.Marshal(a)
	bb, _ := json.Marshal(b)
	return bytes.Equal(ab, bb)
}

func asInt(v any) int {
	switch n := v.(type) {
	case float64:
		return int(n)
	case int:
		return n
	case json.Number:
		i, _ := n.Int64()
		return int(i)
	}
	return 0
}

type testServer struct {
	t        *testing.T
	dir      string
	dbPath   string
	invite   string
	password string
	origin   string
	addr     string

	srv *network.Server
	db  *sqlite.Store
	lk  *livekit.Control
	hc  *http.Client
}

func newTestServer(t *testing.T) *testServer {
	t.Helper()
	dir := t.TempDir()
	ts := &testServer{
		t:        t,
		dir:      dir,
		dbPath:   filepath.Join(dir, "test.sqlite"),
		invite:   identity.MustToken(),
		password: identity.MustToken(),
		hc: &http.Client{
			Timeout: 10 * time.Second,
			CheckRedirect: func(*http.Request, []*http.Request) error {
				return http.ErrUseLastResponse
			},
		},
	}
	t.Cleanup(ts.stop)
	return ts
}

type startOpts struct {
	closed      bool
	origin      string
	lkURL       string
	lkKey       string
	lkSecret    string
	lkAPI       string
	serverName  string
}

func (s *testServer) stop() {
	if s.srv != nil {
		ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
		_ = s.srv.Shutdown(ctx)
		cancel()
		s.srv = nil
	}
	if s.lk != nil {
		s.lk.Close()
		s.lk = nil
	}
	if s.db != nil {
		_ = s.db.Close()
		s.db = nil
	}
}

func (s *testServer) start(opts startOpts) {
	s.t.Helper()
	s.stop()

	db, err := sqlite.Open(s.dbPath)
	if err != nil {
		s.t.Fatalf("open sqlite: %v", err)
	}
	storage, err := files.NewFileStorage(s.dbPath + ".files")
	if err != nil {
		_ = db.Close()
		s.t.Fatalf("open files: %v", err)
	}
	var lk *livekit.Control
	var rtc application.RtcControl
	if opts.lkURL != "" {
		lk, err = livekit.MakeLiveKit(opts.lkURL, opts.lkKey, opts.lkSecret, opts.lkAPI)
		if err != nil {
			_ = db.Close()
			s.t.Fatalf("makeLiveKit: %v", err)
		}
		rtc = lk
	}
	name := opts.serverName
	if name == "" {
		name = "Доскорд"
	}
	hub := application.NewHub(db, storage, testID{}, name, s.invite, opts.closed, rtc)
	settings := network.Settings{
		Host:     "127.0.0.1",
		Port:     0,
		Origin:   opts.origin,
		Database: s.dbPath,
		Name:     name,
		Closed:   opts.closed,
	}
	srv, err := network.Start(settings, hub, storage, testID{})
	if err != nil {
		if lk != nil {
			lk.Close()
		}
		_ = db.Close()
		s.t.Fatalf("start server: %v", err)
	}
	s.db = db
	s.lk = lk
	s.srv = srv
	s.addr = srv.Addr()
	s.origin = "http://" + s.addr

	resp, err := s.hc.Get(s.origin + "/health")
	if err != nil {
		s.t.Fatalf("health check failed: %v", err)
	}
	defer resp.Body.Close()
	if resp.StatusCode != 200 || resp.Header.Get("X-Krug") != "1" {
		s.t.Fatalf("unexpected health response: %d X-Krug=%q", resp.StatusCode, resp.Header.Get("X-Krug"))
	}
}

func (s *testServer) headers(cookie string) http.Header {
	h := http.Header{}
	h.Set("Origin", s.origin)
	if cookie != "" {
		h.Set("Cookie", cookie)
	}
	return h
}

func (s *testServer) doReq(method, path string, hdr http.Header, body io.Reader, contentType string) *http.Response {
	s.t.Helper()
	req, err := http.NewRequest(method, s.origin+path, body)
	if err != nil {
		s.t.Fatal(err)
	}
	for k, vals := range hdr {
		for _, v := range vals {
			req.Header.Add(k, v)
		}
	}
	if contentType != "" {
		req.Header.Set("Content-Type", contentType)
	}
	resp, err := s.hc.Do(req)
	if err != nil {
		s.t.Fatalf("%s %s failed: %v", method, path, err)
	}
	return resp
}

func (s *testServer) get(path, cookie string, expected int) string {
	s.t.Helper()
	resp := s.doReq(http.MethodGet, path, s.headers(cookie), nil, "")
	defer resp.Body.Close()
	raw, _ := io.ReadAll(resp.Body)
	if resp.StatusCode != expected {
		s.t.Fatalf("GET %s: got %d want %d (body=%s)", path, resp.StatusCode, expected, string(raw))
	}
	return string(raw)
}

func (s *testServer) auth(name string, create bool, expected int, pass string) string {
	s.t.Helper()
	if pass == "" {
		pass = s.password
	}
	payload := map[string]any{"name": name, "password": pass}
	if create {
		payload["invite"] = s.invite
	}
	raw, _ := json.Marshal(payload)
	path := "/api/login"
	if create {
		path = "/api/register"
	}
	resp := s.doReq(http.MethodPost, path, s.headers(""), bytes.NewReader(raw), "application/json")
	defer resp.Body.Close()
	body, _ := io.ReadAll(resp.Body)
	if expected != 0 {
		if resp.StatusCode != expected {
			s.t.Fatalf("POST %s (%s): got %d want %d (%s)", path, name, resp.StatusCode, expected, string(body))
		}
	} else if resp.StatusCode != 200 && resp.StatusCode != 403 {
		s.t.Fatalf("POST %s (%s): unexpected status %d", path, name, resp.StatusCode)
	}
	if resp.StatusCode != 200 {
		return ""
	}
	cookie := resp.Header.Get("Set-Cookie")
	if !strings.Contains(cookie, "HttpOnly") {
		s.t.Fatalf("missing HttpOnly in Set-Cookie: %q", cookie)
	}
	return strings.SplitN(cookie, ";", 2)[0]
}

func (s *testServer) rejectWrongInvite() {
	s.t.Helper()
	raw, _ := json.Marshal(map[string]any{"name": "Ира", "password": s.password, "invite": "wrong"})
	resp := s.doReq(http.MethodPost, "/api/register", s.headers(""), bytes.NewReader(raw), "application/json")
	defer resp.Body.Close()
	if resp.StatusCode != 403 {
		s.t.Fatalf("wrong invite status=%d want 403", resp.StatusCode)
	}
}

func (s *testServer) wsURL(video bool) string {
	if video {
		return "ws://" + s.addr + "/video"
	}
	return "ws://" + s.addr + "/ws"
}

func (s *testServer) dialWS(url string, hdr http.Header) (*websocket.Conn, int, error) {
	dialer := websocket.Dialer{HandshakeTimeout: 6 * time.Second}
	conn, resp, err := dialer.Dial(url, hdr)
	status := 0
	if resp != nil {
		status = resp.StatusCode
		_ = resp.Body.Close()
	}
	return conn, status, err
}

type testPeer struct {
	t      *testing.T
	server *testServer
	cookie string
	chat   *websocket.Conn
	video  *websocket.Conn
	hello  map[string]any
	id     int
}

func newTestPeer(t *testing.T, server *testServer, cookie string) *testPeer {
	t.Helper()
	conn, status, err := server.dialWS(server.wsURL(false), server.headers(cookie))
	if err != nil {
		t.Fatalf("ws connect failed (status=%d): %v", status, err)
	}
	p := &testPeer{t: t, server: server, cookie: cookie, chat: conn}
	t.Cleanup(p.closeAll)
	p.hello = p.wait("hello", nil)
	p.id = asInt(p.hello["me"])
	for _, f := range []string{"screenWatch", "screenRepair", "screenAudio"} {
		if p.hello[f] != true {
			t.Fatalf("hello[%s] != true", f)
		}
	}
	if _, ok := p.hello["voiceRooms"].([]any); !ok {
		t.Fatal("hello.voiceRooms not array")
	}
	for _, u := range p.hello["users"].([]any) {
		if _, ok := u.(map[string]any)["banned"].(bool); !ok {
			t.Fatal("user.banned not bool")
		}
	}
	return p
}

func (p *testPeer) closeAll() {
	if p.video != nil {
		_ = p.video.Close()
	}
	if p.chat != nil {
		_ = p.chat.Close()
	}
}

func (p *testPeer) connectMedia() *websocket.Conn {
	p.t.Helper()
	conn, status, err := p.server.dialWS(p.server.wsURL(true), p.server.headers(p.cookie))
	if err != nil {
		p.t.Fatalf("video ws connect failed (status=%d): %v", status, err)
	}
	return conn
}

func (p *testPeer) attach() {
	p.t.Helper()
	next := p.connectMedia()
	_ = next.SetWriteDeadline(time.Now().Add(6 * time.Second))
	if err := next.WriteMessage(websocket.TextMessage, []byte(p.hello["videoKey"].(string))); err != nil {
		p.t.Fatalf("send videoKey: %v", err)
	}
	_ = next.SetReadDeadline(time.Now().Add(6 * time.Second))
	mt, data, err := next.ReadMessage()
	if err != nil || mt != websocket.TextMessage || string(data) != "ready" {
		p.t.Fatalf("expected ready text, got mt=%d data=%q err=%v", mt, string(data), err)
	}
	if p.video != nil {
		_ = p.video.Close()
	}
	p.video = next
}

func (p *testPeer) send(op string, fields map[string]any) {
	p.t.Helper()
	msg := make(map[string]any, len(fields)+1)
	for k, v := range fields {
		msg[k] = v
	}
	msg["type"] = op
	raw, _ := json.Marshal(msg)
	_ = p.chat.SetWriteDeadline(time.Now().Add(6 * time.Second))
	if err := p.chat.WriteMessage(websocket.TextMessage, raw); err != nil {
		p.t.Fatalf("send %s: %v", op, err)
	}
}

func (p *testPeer) wait(op string, match map[string]any) map[string]any {
	p.t.Helper()
	for i := 0; i < 256; i++ {
		_ = p.chat.SetReadDeadline(time.Now().Add(6 * time.Second))
		mt, data, err := p.chat.ReadMessage()
		if err != nil {
			p.t.Fatalf("wait %s: read err=%v", op, err)
		}
		if mt != websocket.TextMessage {
			p.t.Fatalf("wait %s: expected text frame, got binary (%d bytes)", op, len(data))
		}
		var ev map[string]any
		if err := json.Unmarshal(data, &ev); err != nil {
			p.t.Fatalf("wait %s: invalid json: %v", op, err)
		}
		typ, _ := ev["type"].(string)
		if typ == op {
			if match == nil {
				return ev
			}
			users, _ := ev["users"].([]any)
			if findItem(users, match) != nil {
				return ev
			}
		}
		if typ != "users" && typ != "channels" && typ != "message" && typ != "deleted" {
			p.t.Fatalf("wait %s: received %s (error=%v)", op, typ, ev["error"])
		}
	}
	p.t.Fatalf("no matching %s", op)
	return nil
}

func (p *testPeer) state(user int, fields map[string]any) []any {
	p.t.Helper()
	m := make(map[string]any, len(fields)+1)
	for k, v := range fields {
		m[k] = v
	}
	m["id"] = user
	return p.wait("users", m)["users"].([]any)
}

func (p *testPeer) voice(room int, options map[string]any) {
	p.t.Helper()
	cmd := make(map[string]any, len(options)+2)
	want := make(map[string]any, len(options)+1)
	for k, v := range options {
		cmd[k] = v
		want[k] = v
	}
	cmd["active"] = room != 0
	cmd["room"] = room
	want["room"] = room
	p.send("voice", cmd)
	p.state(p.id, want)
}

func (p *testPeer) watch(host *testPeer, viewers []int) {
	p.t.Helper()
	p.send("watch", map[string]any{"id": host.id})
	host.state(host.id, map[string]any{"screenViewers": viewers})
}

func (p *testPeer) reject(op string, fields map[string]any) {
	p.t.Helper()
	p.send(op, fields)
	ev := p.wait("error", nil)
	if ev["op"] != op {
		p.t.Fatalf("reject %s: got op=%v", op, ev["op"])
	}
	if errMsg, _ := ev["error"].(string); errMsg == "" {
		p.t.Fatalf("reject %s: empty error message", op)
	}
}

func (p *testPeer) history(channel, before int) []any {
	p.t.Helper()
	p.send("history", map[string]any{"channel": channel, "before": before})
	ev := p.wait("history", nil)
	if asInt(ev["channel"]) != channel || asInt(ev["before"]) != before {
		p.t.Fatalf("history reply mismatch: %v", ev)
	}
	return ev["messages"].([]any)
}

func (p *testPeer) binary(data []byte, stream bool) {
	p.t.Helper()
	sock := p.chat
	if stream {
		sock = p.video
	}
	if sock == nil {
		p.t.Fatal("nil socket")
	}
	_ = sock.SetWriteDeadline(time.Now().Add(6 * time.Second))
	if err := sock.WriteMessage(websocket.BinaryMessage, data); err != nil {
		p.t.Fatalf("binary send failed: %v", err)
	}
}

func (p *testPeer) receive(sender *testPeer, expected []byte, stream bool) {
	p.t.Helper()
	sock := p.chat
	if stream {
		sock = p.video
	}
	if sock == nil {
		p.t.Fatal("nil socket")
	}
	for {
		_ = sock.SetReadDeadline(time.Now().Add(6 * time.Second))
		mt, data, err := sock.ReadMessage()
		if err != nil {
			p.t.Fatalf("receive failed: %v", err)
		}
		if !stream && mt == websocket.TextMessage {
			var ev map[string]any
			if json.Unmarshal(data, &ev) == nil && ev["type"] == "users" {
				continue
			}
		}
		if mt != websocket.BinaryMessage {
			p.t.Fatalf("expected binary message, got %d (%q)", mt, string(data))
		}
		want := append(prefixID(sender.id), expected...)
		if !bytes.Equal(data, want) {
			p.t.Fatalf("unexpected sender or media payload: got len=%d want len=%d", len(data), len(want))
		}
		return
	}
}

func (p *testPeer) relay(viewer *testPeer, data []byte) {
	p.t.Helper()
	p.binary(data, true)
	viewer.receive(p, data, true)
}

func uploadFile(t *testing.T, s *testServer, sender, receiver *testPeer, channel int) map[string]any {
	t.Helper()
	content := make([]byte, 8192)
	var body bytes.Buffer
	mw := multipart.NewWriter(&body)
	_ = mw.WriteField("channel", strconv.Itoa(channel))
	_ = mw.WriteField("body", "Вложение")
	_ = mw.WriteField("reply", "0")
	_ = mw.WriteField("nonce", identity.MustToken())
	fw, _ := mw.CreateFormFile("file", "Тест.bin")
	_, _ = fw.Write(content)
	_ = mw.Close()

	resp := s.doReq(http.MethodPost, "/api/files", s.headers(sender.cookie), &body, mw.FormDataContentType())
	defer resp.Body.Close()
	raw, _ := io.ReadAll(resp.Body)
	if resp.StatusCode != 200 {
		t.Fatalf("upload failed: %d %s", resp.StatusCode, string(raw))
	}
	var reply map[string]any
	_ = json.Unmarshal(raw, &reply)
	msg := receiver.wait("message", nil)["message"].(map[string]any)
	if asInt(msg["channel"]) != channel || asInt(msg["id"]) != asInt(reply["id"]) {
		t.Fatalf("uploaded message mismatch: %v vs %v", msg, reply)
	}
	fileObj := msg["file"].(map[string]any)
	if fileObj["name"] != "Тест.bin" {
		t.Fatalf("filename mismatch: %v", fileObj["name"])
	}
	fid := fileObj["id"].(string)
	disk, err := os.ReadFile(filepath.Join(s.dbPath+".files", fid))
	if err != nil || !bytes.Equal(disk, content) {
		t.Fatalf("file on disk mismatch: %v", err)
	}
	downloaded := s.get("/api/files/"+fid, receiver.cookie, 200)
	if downloaded != string(content) {
		t.Fatal("downloaded content mismatch")
	}
	return msg
}

func TestOriginInvitationAndRevokedSession(t *testing.T) {
	s := newTestServer(t)
	s.start(startOpts{})
	s.get("/api/me", "", 401)
	s.rejectWrongInvite()
	alice := s.auth("Ира", true, 200, "")
	bob := s.auth("Олег", true, 200, "")
	s.auth("Ира", false, 401, "wrong-password")

	var inv map[string]any
	_ = json.Unmarshal([]byte(s.get("/api/invite", alice, 200)), &inv)
	if inv["invite"] != s.invite {
		t.Fatalf("invite mismatch: %v", inv)
	}
	s.get("/api/invite", bob, 403)
	if _, st, err := s.dialWS(s.wsURL(false), s.headers("invalid=1")); err == nil || st != 401 {
		t.Fatalf("expected 401 on invalid cookie, got st=%d err=%v", st, err)
	}
	badHdr := http.Header{"Origin": {"https://other.invalid"}, "Cookie": {alice}}
	if _, st, err := s.dialWS(s.wsURL(false), badHdr); err == nil || st != 403 {
		t.Fatalf("expected 403 on wrong origin, got st=%d err=%v", st, err)
	}
	resp := s.doReq(http.MethodPost, "/api/logout", s.headers(alice), strings.NewReader("{}"), "application/json")
	_ = resp.Body.Close()
	if resp.StatusCode != 200 {
		t.Fatalf("logout status=%d", resp.StatusCode)
	}
	s.get("/api/me", alice, 401)
	if _, st, err := s.dialWS(s.wsURL(false), s.headers(alice)); err == nil || st != 401 {
		t.Fatalf("expected 401 after logout, got st=%d", st)
	}
}

func TestDuplicateOriginAndUnknownUpgradesCannotBypassAccessChecks(t *testing.T) {
	s := newTestServer(t)
	s.start(startOpts{})
	cookie := s.auth("Ира", true, 200, "")
	dup := s.headers(cookie)
	dup.Add("Origin", s.origin)

	resp := s.doReq(http.MethodPost, "/api/logout", dup, strings.NewReader("{}"), "application/json")
	_ = resp.Body.Close()
	if resp.StatusCode != 403 {
		t.Fatalf("duplicate Origin POST status=%d want 403", resp.StatusCode)
	}
	if _, st, err := s.dialWS(s.wsURL(false), dup); err == nil || st != 403 {
		t.Fatalf("duplicate Origin /ws status=%d want 403", st)
	}
	if _, st, err := s.dialWS(s.wsURL(true), dup); err == nil || st != 403 {
		t.Fatalf("duplicate Origin /video status=%d want 403", st)
	}
	if _, st, err := s.dialWS("ws://"+s.addr+"/WS", s.headers(cookie)); err == nil || st != 404 {
		t.Fatalf("uppercase /WS status=%d want 404", st)
	}
	s.get("/api/me", cookie, 200)
}

func TestHeaderLimitsCountRepeatedFieldsAndIncludeLineEndings(t *testing.T) {
	s := newTestServer(t)
	s.start(startOpts{})

	check := func(count, lineLength, expected int, conflictingLengths bool) {
		t.Helper()
		conn, err := net.DialTimeout("tcp", s.addr, 3*time.Second)
		if err != nil {
			t.Fatal(err)
		}
		defer conn.Close()
		_ = conn.SetDeadline(time.Now().Add(5 * time.Second))
		var req strings.Builder
		req.WriteString("GET /health HTTP/1.1\r\n")
		req.WriteString("Host: " + s.addr + "\r\n")
		for i := 1; i < count; i++ {
			req.WriteString("X: " + strings.Repeat("a", lineLength-5) + "\r\n")
		}
		if conflictingLengths {
			req.WriteString("Content-Length: 0\r\n")
			req.WriteString("content-length: 1\r\n")
		}
		req.WriteString("\r\n")
		if _, err := conn.Write([]byte(req.String())); err != nil {
			t.Fatal(err)
		}
		br := bufio.NewReader(conn)
		line, err := br.ReadString('\n')
		if err != nil {
			t.Fatalf("read status line: %v", err)
		}
		fields := strings.Fields(line)
		if len(fields) < 2 {
			t.Fatalf("malformed status line: %q", line)
		}
		got, _ := strconv.Atoi(fields[1])
		if got != expected {
			t.Fatalf("count=%d lineLen=%d conflict=%v: got %d want %d (line=%q)",
				count, lineLength, conflictingLengths, got, expected, line)
		}
	}

	check(100, 6, 200, false)
	check(101, 6, 400, false)
	check(2, 8192, 200, false)
	check(2, 8193, 400, false)
	check(1, 0, 400, true)
	s.get("/health", "", 200)
}

// Port of drogon_test.cpp: RFC 6455 section 5.4 control frames interrupting fragmented messages.
func TestWebSocketControlFramesDoNotBreakFragmentedChatOrVideo(t *testing.T) {
	s := newTestServer(t)
	s.start(startOpts{})
	cookie := s.auth("Ира", true, 200, "")

	conn, err := net.DialTimeout("tcp", s.addr, 3*time.Second)
	if err != nil {
		t.Fatal(err)
	}
	defer conn.Close()
	_ = conn.SetDeadline(time.Now().Add(5 * time.Second))

	var keyBytes [16]byte
	_, _ = rand.Read(keyBytes[:])
	wsKey := base64.StdEncoding.EncodeToString(keyBytes[:])
	handshake := fmt.Sprintf("GET /ws HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nOrigin: %s\r\nCookie: %s\r\nSec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n",
		s.addr, s.origin, cookie, wsKey)
	if _, err := conn.Write([]byte(handshake)); err != nil {
		t.Fatal(err)
	}
	br := bufio.NewReader(conn)
	statusLine, err := br.ReadString('\n')
	if err != nil || !strings.Contains(statusLine, "101") {
		t.Fatalf("upgrade failed: %q %v", statusLine, err)
	}
	for {
		line, err := br.ReadString('\n')
		if err != nil {
			t.Fatal(err)
		}
		if line == "\r\n" {
			break
		}
	}

	writeMaskedFrame := func(fin bool, opcode byte, payload []byte) {
		var hdr [6]byte
		if fin {
			hdr[0] = 0x80 | opcode
		} else {
			hdr[0] = opcode
		}
		hdr[1] = 0x80 | byte(len(payload))
		mask := [4]byte{0x12, 0x34, 0x56, 0x78}
		copy(hdr[2:6], mask[:])
		masked := make([]byte, len(payload))
		for i, b := range payload {
			masked[i] = b ^ mask[i%4]
		}
		wire := append(hdr[:], masked...)
		// Send one byte at a time to mimic byte-by-byte fragmented delivery.
		for i := range wire {
			if _, err := conn.Write(wire[i : i+1]); err != nil {
				t.Fatal(err)
			}
		}
	}

	// Send fragmented JSON history command interrupted by a Ping frame.
	part1 := []byte(`{"type":"hist`)
	part2 := []byte(`ory","channel":1}`)
	writeMaskedFrame(false, 1, part1)        // Text, FIN=0
	writeMaskedFrame(true, 9, []byte("hi"))  // Ping, FIN=1
	writeMaskedFrame(true, 0, part2)         // Continuation, FIN=1

	gotPong := false
	gotHistory := false
	for !(gotPong && gotHistory) {
		b0, err := br.ReadByte()
		if err != nil {
			t.Fatalf("read frame header: %v", err)
		}
		b1, err := br.ReadByte()
		if err != nil {
			t.Fatal(err)
		}
		opcode := b0 & 0x0f
		length := int(b1 & 0x7f)
		if length == 126 {
			var ext [2]byte
			_, _ = io.ReadFull(br, ext[:])
			length = int(binary.BigEndian.Uint16(ext[:]))
		}
		payload := make([]byte, length)
		if _, err := io.ReadFull(br, payload); err != nil {
			t.Fatal(err)
		}
		if opcode == 10 && string(payload) == "hi" {
			gotPong = true
		} else if opcode == 1 {
			var ev map[string]any
			if json.Unmarshal(payload, &ev) == nil && ev["type"] == "history" {
				gotHistory = true
			}
		}
	}
}

func TestPrivateResponsesAreNeverCachedAndWorkingDirectoryIsNotServed(t *testing.T) {
	s := newTestServer(t)
	s.start(startOpts{})
	cookie := s.auth("Ира", true, 200, "")
	_ = os.WriteFile(filepath.Join(s.dir, "index.html"), []byte(s.invite), 0o600)
	_ = os.WriteFile(filepath.Join(s.dir, "private.txt"), []byte(s.password), 0o600)
	for _, p := range []string{"/", "/index.html", "/private.txt", "/test.sqlite"} {
		body := s.get(p, cookie, 404)
		if strings.Contains(body, s.invite) || strings.Contains(body, s.password) {
			t.Fatalf("secret leaked on %s", p)
		}
	}
	for _, p := range []string{"/health", "/api/me", "/api/invite", "/private.txt"} {
		resp := s.doReq(http.MethodGet, p, s.headers(cookie), nil, "")
		_ = resp.Body.Close()
		if resp.Header.Get("Cache-Control") != "no-store" || resp.Header.Get("X-Content-Type-Options") != "nosniff" {
			t.Fatalf("missing security headers on %s: %v", p, resp.Header)
		}
	}
}

func TestExternalOriginRequiresExactMatchAndSecureCookie(t *testing.T) {
	s := newTestServer(t)
	origin := "https://chat.example.org:8443"
	s.start(startOpts{origin: origin})

	body, _ := json.Marshal(map[string]any{"name": "Ира", "password": s.password, "invite": s.invite})
	rej := s.doReq(http.MethodPost, "/api/register", s.headers(""), bytes.NewReader(body), "application/json")
	_ = rej.Body.Close()
	if rej.StatusCode != 403 {
		t.Fatalf("expected 403 for mismatched origin, got %d", rej.StatusCode)
	}
	okResp := s.doReq(http.MethodPost, "/api/register", http.Header{"Origin": {origin}}, bytes.NewReader(body), "application/json")
	_ = okResp.Body.Close()
	if okResp.StatusCode != 200 {
		t.Fatalf("expected 200 for exact origin, got %d", okResp.StatusCode)
	}
	cookie := okResp.Header.Get("Set-Cookie")
	for _, flag := range []string{"; Secure", "; HttpOnly", "; SameSite=Strict"} {
		if !strings.Contains(cookie, flag) {
			t.Fatalf("missing %q in cookie %q", flag, cookie)
		}
	}
	sess := strings.SplitN(cookie, ";", 2)[0]
	if _, st, err := s.dialWS(s.wsURL(false), s.headers(sess)); err == nil || st != 403 {
		t.Fatalf("expected 403 on wrong ws origin, got %d", st)
	}
	conn, _, err := s.dialWS(s.wsURL(false), http.Header{"Origin": {origin}, "Cookie": {sess}})
	if err != nil {
		t.Fatalf("expected ws with matching origin to succeed: %v", err)
	}
	_ = conn.Close()
}

func TestMultipartPreservesLargeBinaryFilesAndRejectsInvalidText(t *testing.T) {
	s := newTestServer(t)
	s.start(startOpts{})
	peer := newTestPeer(t, s, s.auth("Ира", true, 200, ""))

	data := make([]byte, 768*1024)
	for i := range data {
		data[i] = byte(i % 256)
	}
	nonce := identity.MustToken()

	sendMultipart := func(caption string) *http.Response {
		var buf bytes.Buffer
		mw := multipart.NewWriter(&buf)
		_ = mw.WriteField("channel", "1")
		_ = mw.WriteField("nonce", nonce)
		_ = mw.WriteField("body", caption)
		fw, _ := mw.CreateFormFile("file", "Кадр.bin")
		_, _ = fw.Write(data)
		_ = mw.Close()
		return s.doReq(http.MethodPost, "/api/files", s.headers(peer.cookie), &buf, mw.FormDataContentType())
	}

	rej := sendMultipart("\xff")
	_ = rej.Body.Close()
	if rej.StatusCode != 400 {
		t.Fatalf("expected 400 for invalid utf-8 caption, got %d", rej.StatusCode)
	}
	if len(peer.history(1, 0)) != 0 {
		t.Fatal("rejected upload left a message")
	}

	saved := sendMultipart("файл")
	_ = saved.Body.Close()
	if saved.StatusCode != 200 {
		t.Fatalf("expected 200 for valid upload, got %d", saved.StatusCode)
	}
	fileObj := peer.wait("message", nil)["message"].(map[string]any)["file"].(map[string]any)
	if fileObj["name"] != "Кадр.bin" {
		t.Fatalf("filename mismatch: %v", fileObj["name"])
	}
	dl := s.doReq(http.MethodGet, "/api/files/"+fileObj["id"].(string), s.headers(peer.cookie), nil, "")
	defer dl.Body.Close()
	gotBytes, _ := io.ReadAll(dl.Body)
	if dl.StatusCode != 200 || dl.Header.Get("Content-Disposition") != "attachment" ||
		dl.Header.Get("Cache-Control") != "no-store" || !bytes.Equal(gotBytes, data) {
		t.Fatalf("download mismatch: status=%d len=%d", dl.StatusCode, len(gotBytes))
	}
}

func TestVideoRequiresKeyBeforeDeadlineAndLogoutClosesBothSockets(t *testing.T) {
	s := newTestServer(t)
	s.start(startOpts{})
	peer := newTestPeer(t, s, s.auth("Ира", true, 200, ""))

	pending := peer.connectMedia()
	defer pending.Close()
	_ = pending.SetReadDeadline(time.Now().Add(6 * time.Second))
	if _, _, err := pending.ReadMessage(); err == nil {
		t.Fatal("expected unauthenticated video socket to close after 3s deadline")
	}

	peer.attach()
	resp := s.doReq(http.MethodPost, "/api/logout", s.headers(peer.cookie), strings.NewReader("{}"), "application/json")
	_ = resp.Body.Close()
	if resp.StatusCode != 200 {
		t.Fatalf("logout failed: %d", resp.StatusCode)
	}

	_ = peer.video.SetReadDeadline(time.Now().Add(4 * time.Second))
	if _, _, err := peer.video.ReadMessage(); err == nil {
		t.Fatal("video socket still open after logout")
	}
	_ = peer.chat.SetReadDeadline(time.Now().Add(4 * time.Second))
	for {
		mt, _, err := peer.chat.ReadMessage()
		if err != nil {
			break
		}
		if mt != websocket.TextMessage {
			t.Fatal("unexpected non-text frame after logout")
		}
	}
}

func TestClosedBootstrapAdmitsOnlyOneOwnerAndSurvivesRestart(t *testing.T) {
	s := newTestServer(t)
	s.start(startOpts{closed: true})
	s.rejectWrongInvite()

	var one string
	var wg sync.WaitGroup
	wg.Add(1)
	go func() {
		defer wg.Done()
		one = s.auth("Анна", true, 0, "")
	}()
	second := s.auth("Борис", true, 0, "")
	wg.Wait()
	if (one == "") == (second == "") {
		t.Fatalf("expected exactly one owner registration, got one=%q second=%q", one, second)
	}
	owner, member, ownerCookie := "Борис", "Анна", second
	if one != "" {
		owner, member, ownerCookie = "Анна", "Борис", one
	}
	{
		peer := newTestPeer(t, s, ownerCookie)
		s.get("/api/invite", peer.cookie, 403)
		users := peer.hello["users"].([]any)
		if len(users) != 1 || users[0].(map[string]any)["role"] != "owner" {
			t.Fatalf("unexpected users after closed bootstrap: %v", users)
		}
		peer.closeAll()
	}
	s.start(startOpts{closed: true})
	s.auth(owner, false, 200, "")
	s.auth(member, true, 403, "")
	s.start(startOpts{closed: false})
	if s.auth(member, true, 200, "") == "" {
		t.Fatal("expected registration to open after restart")
	}
}

func TestChatBroadcastPermissionsSearchAndPersistence(t *testing.T) {
	s := newTestServer(t)
	s.start(startOpts{})

	var session string
	var pinned map[string]any
	var channel int
	{
		a := newTestPeer(t, s, s.auth("Ира", true, 200, ""))
		b := newTestPeer(t, s, s.auth("Олег", true, 200, ""))
		c := newTestPeer(t, s, s.auth("Сева", true, 200, ""))
		d := newTestPeer(t, s, s.auth("Лера", true, 200, ""))
		session = a.cookie
		users := a.state(d.id, map[string]any{"online": true})
		onlineCount := 0
		for _, u := range users {
			if u.(map[string]any)["online"] == true {
				onlineCount++
			}
		}
		if onlineCount != 4 {
			t.Fatalf("expected 4 online, got %d", onlineCount)
		}

		a.send("create", map[string]any{"name": "Новинки"})
		for _, p := range []*testPeer{a, b, c, d} {
			list := p.wait("channels", nil)["channels"].([]any)
			id := asInt(findItem(list, map[string]any{"name": "Новинки"})["id"])
			if channel != 0 && channel != id {
				t.Fatalf("channel id mismatch: %d vs %d", channel, id)
			}
			channel = id
		}

		post := map[string]any{"channel": channel, "body": "Привет! 🚀", "nonce": identity.MustToken()}
		a.send("post", post)
		msg := a.wait("message", nil)["message"].(map[string]any)
		if asInt(msg["user"]) != a.id || msg["body"] != post["body"] {
			t.Fatalf("posted message mismatch: %v", msg)
		}
		for _, p := range []*testPeer{b, c, d} {
			if !jsonEqual(p.wait("message", nil)["message"], msg) {
				t.Fatal("broadcast message mismatch")
			}
		}
		a.send("post", post) // idempotent retry
		if !jsonEqual(a.history(channel, 0), []any{msg}) {
			t.Fatal("duplicate message created on retry")
		}
		if !jsonEqual(d.history(channel, 0), []any{msg}) {
			t.Fatal("d history mismatch after retry")
		}
		if len(c.history(1, 0)) != 0 {
			t.Fatal("channel 1 should be empty")
		}

		mid := asInt(msg["id"])
		b.reject("edit", map[string]any{"id": mid, "body": "Подмена"})
		c.reject("delete", map[string]any{"id": mid})
		a.send("edit", map[string]any{"id": mid, "body": "Всем привет!"})
		edited := d.wait("message", nil)["message"].(map[string]any)
		if asInt(edited["id"]) != mid || edited["body"] != "Всем привет!" {
			t.Fatal("edit failed")
		}
		c.send("react", map[string]any{"id": mid, "emoji": "👍"})
		finalMsg := d.wait("message", nil)["message"].(map[string]any)
		if !jsonEqual(finalMsg["reactions"].(map[string]any)["👍"], []int{c.id}) {
			t.Fatalf("react mismatch: %v", finalMsg["reactions"])
		}
		b.send("post", map[string]any{"channel": channel, "reply": mid, "nonce": identity.MustToken(), "body": "Привет!"})
		reply := d.wait("message", nil)["message"].(map[string]any)
		if asInt(reply["reply"]) != mid {
			t.Fatal("reply link mismatch")
		}
		if !jsonEqual(d.history(channel, asInt(reply["id"])), []any{finalMsg}) {
			t.Fatal("before pagination mismatch")
		}
		b.send("delete", map[string]any{"id": asInt(reply["id"])})
		if asInt(d.wait("deleted", nil)["id"]) != asInt(reply["id"]) {
			t.Fatal("deleted event mismatch")
		}
		b.reject("create", map[string]any{"name": "Без прав"})
		c.reject("role", map[string]any{"id": c.id, "role": "admin"})
		c.reject("pin", map[string]any{"id": mid})
		a.send("role", map[string]any{"id": c.id, "role": "admin"})
		c.state(c.id, map[string]any{"role": "admin"})
		c.send("pin", map[string]any{"id": mid})
		pinned = d.wait("message", nil)["message"].(map[string]any)
		if pinned["pinned"] != true {
			t.Fatal("expected pinned=true")
		}
		c.send("pins", map[string]any{"channel": channel})
		if !jsonEqual(c.wait("pins", nil)["messages"], []any{pinned}) {
			t.Fatal("pins mismatch")
		}
		d.send("search", map[string]any{"channel": channel, "query": "ПРИВЕТ"})
		if !jsonEqual(d.wait("search", nil)["messages"], []any{pinned}) {
			t.Fatal("search mismatch")
		}
		a.voice(-1, nil)
		for _, p := range []*testPeer{a, b, c, d} {
			p.closeAll()
		}
	}

	s.start(startOpts{})
	s.get("/api/me", session, 200)
	cur := newTestPeer(t, s, s.auth("Ира", false, 200, ""))
	if cur.id != asInt(pinned["user"]) || !jsonEqual(cur.history(channel, 0), []any{pinned}) {
		t.Fatal("history lost across restart")
	}
	for _, u := range cur.hello["users"].([]any) {
		if u.(map[string]any)["voice"] != false {
			t.Fatal("voice flag survived restart")
		}
	}
}

func TestPrivateAttachmentPermissionsAndDelete(t *testing.T) {
	s := newTestServer(t)
	s.start(startOpts{})
	a := newTestPeer(t, s, s.auth("Ира", true, 200, ""))
	b := newTestPeer(t, s, s.auth("Олег", true, 200, ""))
	c := newTestPeer(t, s, s.auth("Миша", true, 200, ""))

	a.send("dm", map[string]any{"id": b.id})
	dm := asInt(a.wait("channels", nil)["open"])
	if findItem(b.wait("channels", nil)["channels"].([]any), map[string]any{"id": dm, "peer": a.id}) == nil {
		t.Fatal("DM missing for peer b")
	}
	c.reject("history", map[string]any{"channel": dm})
	c.reject("voice", map[string]any{"room": dm, "active": true})
	msg := uploadFile(t, s, a, b, dm)
	url := "/api/files/" + msg["file"].(map[string]any)["id"].(string)
	s.get(url, "", 401)
	s.get(url, c.cookie, 404)
	a.send("delete", map[string]any{"id": asInt(msg["id"])})
	if asInt(b.wait("deleted", nil)["id"]) != asInt(msg["id"]) {
		t.Fatal("delete notification mismatch")
	}
	s.get(url, a.cookie, 404)
}

type callFixture struct {
	s      *testServer
	first  *testPeer
	second *testPeer
	third  *testPeer
	fourth *testPeer
	sound  []byte
	mic    []byte
	camera []byte
}

func newCallFixture(t *testing.T) *callFixture {
	t.Helper()
	s := newTestServer(t)
	s.start(startOpts{})
	return &callFixture{
		s:      s,
		first:  newTestPeer(t, s, s.auth("Иван", true, 200, "")),
		second: newTestPeer(t, s, s.auth("Анна", true, 200, "")),
		third:  newTestPeer(t, s, s.auth("Катя", true, 200, "")),
		fourth: newTestPeer(t, s, s.auth("Пётр", true, 200, "")),
		sound:  append([]byte("KSA1"), bytes.Repeat([]byte{'s'}, 3840)...),
		mic:    bytes.Repeat([]byte{'m'}, 960),
		camera: []byte("\x01camera"),
	}
}

func (f *callFixture) attachAll() {
	for _, p := range []*testPeer{f.first, f.second, f.third, f.fourth} {
		p.attach()
	}
}

func (f *callFixture) silent() {
	for _, p := range []*testPeer{f.first, f.second, f.third, f.fourth} {
		p.history(1, 0)
	}
}

func TestBackloggedCameraDoesNotBlockOtherSocketsOrTheChat(t *testing.T) {
	f := newCallFixture(t)
	f.attachAll()
	f.first.voice(-1, map[string]any{"screen": true, "camera": true})
	f.second.voice(-1, nil)
	f.third.voice(-1, nil)
	for n := 0; n < 20; n++ {
		img := append(append([]byte{}, f.camera...), bytes.Repeat([]byte{byte(n)}, 512*1024)...)
		f.first.relay(f.second, img)
	}
	f.third.history(1, 0)
	f.second.history(1, 0)
}

func TestVoiceMembershipMuteAndDeafen(t *testing.T) {
	f := newCallFixture(t)
	a, b, c, d := f.first, f.second, f.third, f.fourth
	a.voice(-1, nil)
	b.voice(-1, nil)
	a.binary(f.mic, false)
	b.receive(a, f.mic, false)
	f.silent()
	c.voice(-1, nil)
	d.voice(-1, nil)
	b.binary(f.mic, false)
	for _, p := range []*testPeer{a, c, d} {
		p.receive(b, f.mic, false)
	}
	a.voice(-1, map[string]any{"muted": true})
	c.voice(-1, map[string]any{"muted": true, "deaf": true})
	a.binary(f.mic, false)
	a.history(1, 0)
	d.binary(f.mic, false)
	for _, p := range []*testPeer{a, b} {
		p.receive(d, f.mic, false)
	}
	c.history(1, 0)
	d.voice(0, nil)
	b.binary(f.mic, false)
	a.receive(b, f.mic, false)
	f.silent()
}

func TestSeparateRoomsAndCodecCapabilities(t *testing.T) {
	f := newCallFixture(t)
	a, b, c, d := f.first, f.second, f.third, f.fourth
	sharing := map[string]any{"screen": true, "camera": true}
	f.attachAll()
	a.voice(-1, sharing)
	b.voice(-1, sharing)
	c.voice(-2, sharing)
	d.voice(-2, sharing)
	b.watch(a, []int{b.id})
	d.watch(c, []int{d.id})
	for _, kind := range []byte{1, 2} {
		a.relay(b, append([]byte{kind}, bytes.Repeat([]byte{'a'}, 70000)...))
		c.relay(d, append([]byte{3 - kind}, bytes.Repeat([]byte{'c'}, 70000)...))
	}
	vp8 := map[string]any{"screenHD": true, "screenVP8": true, "screen": false}
	b.voice(-1, vp8)
	makeFrame := func(codec string, key byte, seq int) []byte {
		buf := make([]byte, 0, 17)
		buf = append(buf, 2)
		buf = append(buf, codec...)
		buf = append(buf, key)
		buf = append(buf, prefixID(seq)...)
		buf = append(buf, "encoded"...)
		return buf
	}
	a.binary(makeFrame("KVP8", 1, 0), true)
	a.relay(b, f.camera)
	sender := map[string]any{"screenHD": true, "screenVP8": true, "screen": true, "camera": true}
	a.voice(-1, sender)
	a.binary(makeFrame("KVP8", 1, 0)[:10], true)
	a.binary(makeFrame("KVP8", 2, 0), true)
	a.binary(makeFrame("KH26", 1, 0), true)
	a.relay(b, f.camera)
	sender["screenH264"] = true
	a.voice(-1, sender)
	a.binary(makeFrame("KH26", 1, 0), true)
	a.relay(b, f.camera)
	receiver := map[string]any{"screenHD": true, "screenVP8": true, "screen": false, "screenH264": true}
	b.voice(-1, receiver)
	a.binary(makeFrame("KH26", 1, 0)[:10], true)
	a.binary(makeFrame("KH26", 3, 0), true)
	a.relay(b, f.camera)
	a.relay(b, makeFrame("KH26", 1, 0))
	a.relay(b, makeFrame("KH26", 0, 1))
	b.voice(-1, vp8)
	a.state(b.id, map[string]any{"screenH264": false})
	a.binary(makeFrame("KH26", 1, 0), true)
	a.relay(b, f.camera)
	for i := 0; i < 60; i++ {
		var key byte
		if i == 0 {
			key = 1
		}
		a.relay(b, makeFrame("KVP8", key, 0x1234500+i))
		if i%3 == 0 {
			a.relay(b, f.camera)
		}
	}
	b.voice(-1, map[string]any{"screenHD": false, "screenVP8": false})
	a.binary(makeFrame("KVP8", 1, 0), true)
	a.relay(b, f.camera)
	a.relay(b, []byte("\x02jpeg"))
	b.voice(-1, receiver)
	b.voice(0, nil)
	users := a.state(b.id, map[string]any{"voice": false, "screenHD": false, "screenVP8": false})
	if !jsonEqual(findItem(users, map[string]any{"id": a.id})["screenViewers"], []int{}) {
		t.Fatal("screenViewers not cleared when viewer left")
	}
}

func TestSubscriptionSwitchDisconnectAndPrivateCall(t *testing.T) {
	f := newCallFixture(t)
	a, b, c, d := f.first, f.second, f.third, f.fourth
	sharing := map[string]any{"screen": true, "camera": true}

	a.send("dm", map[string]any{"id": b.id})
	dm := asInt(a.wait("channels", nil)["open"])
	a.attach()
	c.attach()
	d.attach()
	a.voice(-1, sharing)
	b.voice(-1, nil)
	c.voice(-2, sharing)
	d.voice(-2, nil)
	b.reject("watch", map[string]any{"id": a.id})
	b.attach()
	a.reject("watch", map[string]any{"id": a.id})
	b.reject("watch", map[string]any{"id": c.id})
	b.reject("watch", map[string]any{"id": 9999})
	b.reject("watch", nil)

	cameraOnly := func() {
		a.binary([]byte("\x02private"), true)
		a.relay(b, f.camera)
	}
	cameraOnly()
	b.watch(a, []int{b.id})
	audience := b.state(b.id, map[string]any{"screenViewers": []int{}})
	for _, u := range audience {
		um := u.(map[string]any)
		if asInt(um["id"]) != b.id {
			if _, ok := um["screenViewers"]; ok {
				t.Fatal("screenViewers leaked to non-self user")
			}
		}
	}
	{
		device := newTestPeer(t, f.s, a.cookie)
		for _, u := range device.hello["users"].([]any) {
			if _, ok := u.(map[string]any)["screenViewers"]; ok {
				t.Fatal("screenViewers leaked to second device not in call")
			}
		}
		device.closeAll()
	}
	b.reject("watch", map[string]any{"id": c.id})
	a.relay(b, []byte("\x02first"))
	d.voice(-1, nil)
	d.watch(a, []int{b.id, d.id})
	c.voice(-1, sharing)
	b.watch(c, []int{b.id})
	a.state(a.id, map[string]any{"screenViewers": []int{d.id}})
	cameraOnly()
	c.relay(b, []byte("\x02second"))
	b.send("watch", map[string]any{"id": 0})
	c.state(c.id, map[string]any{"screenViewers": []int{}})
	b.watch(c, []int{b.id})
	c.voice(-1, map[string]any{"screen": false})
	b.reject("watch", map[string]any{"id": c.id})
	c.voice(-1, sharing)
	d.voice(-2, nil)
	a.state(a.id, map[string]any{"screenViewers": []int{}})
	d.voice(-1, nil)
	d.watch(a, []int{d.id})
	_ = d.chat.Close()
	a.state(a.id, map[string]any{"screenViewers": []int{}})
	b.watch(a, []int{b.id})
	b.attach()
	a.state(a.id, map[string]any{"screenViewers": []int{}})
	cameraOnly()
	b.watch(a, []int{b.id})
	_ = b.video.Close()
	a.state(a.id, map[string]any{"screenViewers": []int{}})
	b.reject("watch", map[string]any{"id": a.id})
	b.attach()
	b.watch(a, []int{b.id})
	_ = a.video.Close()
	a.state(a.id, map[string]any{"screen": false, "screenViewers": []int{}})
	a.attach()
	a.voice(-1, sharing)
	cameraOnly()
	b.voice(dm, nil)
	if asInt(a.wait("ring", nil)["channel"]) != dm {
		t.Fatal("missing ring for DM call")
	}
	a.voice(dm, map[string]any{"screen": true, "screenAudio": true})
	c.reject("watch", map[string]any{"id": a.id})
	b.watch(a, []int{b.id})
	a.relay(b, []byte("\x02private-call"))
	b.send("screenRepair", map[string]any{"id": a.id})
	if len(a.wait("screenRepair", nil)) != 1 {
		t.Fatal("screenRepair should have 1 key")
	}
	a.binary(f.sound, false)
	b.receive(a, f.sound, false)
	c.history(1, 0)
	_ = a.chat.Close()
	b.state(a.id, map[string]any{"voice": false, "screen": false})
	b.reject("watch", map[string]any{"id": a.id})
}

func TestRepairTargetsSubscribedHostAndSharesItsBudget(t *testing.T) {
	f := newCallFixture(t)
	a, b, c, d := f.first, f.second, f.third, f.fourth
	other := newTestPeer(t, f.s, a.cookie)
	f.attachAll()
	for _, p := range []*testPeer{a, b, c, d} {
		room := -1
		if p == d {
			room = -2
		}
		p.voice(room, map[string]any{"screen": p == a || p == c, "screenVP8": true, "screenH264": p != c})
	}
	repair := map[string]any{"id": a.id}
	failed := map[string]any{"id": a.id, "h264Failed": true}
	b.send("screenRepair", repair)
	d.send("screenRepair", failed)
	for _, p := range []*testPeer{b, d, a, other} {
		p.history(1, 0)
	}
	b.watch(a, []int{b.id})
	c.watch(a, []int{b.id, c.id})
	b.send("screenRepair", nil)
	// Test invalid id values including raw float JSON (1.0) which must not match integer.
	for _, raw := range []string{
		`{"type":"screenRepair","id":0}`,
		fmt.Sprintf(`{"type":"screenRepair","id":%d}`, c.id),
		fmt.Sprintf(`{"type":"screenRepair","id":"%d"}`, a.id),
		fmt.Sprintf(`{"type":"screenRepair","id":%d.0}`, a.id),
		fmt.Sprintf(`{"type":"screenRepair","id":%d,"h264Failed":"true"}`, a.id),
	} {
		_ = b.chat.WriteMessage(websocket.TextMessage, []byte(raw))
	}
	b.history(1, 0)
	c.history(1, 0)
	a.history(1, 0)
	b.send("screenRepair", repair)
	b.send("screenRepair", failed)
	if len(a.wait("screenRepair", nil)) != 1 {
		t.Fatal("first repair must have 1 field")
	}
	if a.wait("screenRepair", nil)["h264Failed"] != true {
		t.Fatal("second repair must include h264Failed:true")
	}
	for i := 0; i < 40; i++ {
		b.send("screenRepair", repair)
	}
	c.send("screenRepair", repair)
	for _, p := range []*testPeer{b, c, a, d, other} {
		p.history(1, 0)
	}
	b.watch(c, []int{b.id})
	b.send("screenRepair", map[string]any{"id": c.id, "h264Failed": true})
	if len(c.wait("screenRepair", nil)) != 1 {
		t.Fatal("host without H264 must not get h264Failed flag")
	}
	b.send("watch", map[string]any{"id": 0})
	c.state(c.id, map[string]any{"screenViewers": []int{}})
	b.send("screenRepair", map[string]any{"id": c.id})
	b.history(1, 0)
	c.history(1, 0)
	time.Sleep(1050 * time.Millisecond)
	c.send("screenRepair", failed)
	if len(a.wait("screenRepair", nil)) != 1 {
		t.Fatal("viewer without H264 must not trigger h264Failed")
	}
	other.history(1, 0)
}

func TestStereoAudioRequiresSubscriptionAndIsIndependentFromMicrophone(t *testing.T) {
	f := newCallFixture(t)
	a, b, c, d := f.first, f.second, f.third, f.fourth
	a.send("voice", map[string]any{"active": true, "screen": true, "screenAudio": true})
	a.state(a.id, map[string]any{"voice": true, "screen": false, "screenAudio": false})
	a.reject("voice", map[string]any{"active": true, "screenAudio": "yes"})
	f.attachAll()
	b.voice(-1, nil)
	c.voice(-1, nil)
	d.voice(-2, nil)
	share := map[string]any{"screen": true, "screenAudio": true, "deaf": false, "muted": false}
	a.voice(-1, share)
	muted := func() {
		a.binary(f.sound, false)
		f.silent()
	}
	muted()
	b.watch(a, []int{b.id})
	for _, malformed := range [][]byte{f.sound[1:], append(append([]byte{}, f.sound...), '!'), append([]byte("BAD!"), f.sound[4:]...)} {
		a.binary(malformed, false)
	}
	a.binary(f.sound, false)
	b.receive(a, f.sound, false)
	f.silent()
	a.voice(-1, map[string]any{"screen": true, "screenAudio": true, "muted": true})
	a.binary(f.mic, false)
	a.binary(f.sound, false)
	b.receive(a, f.sound, false)
	f.silent()
	a.voice(-1, map[string]any{"screen": true, "deaf": true, "screenAudio": false})
	muted()
	a.voice(-1, map[string]any{"screen": true, "deaf": false, "screenAudio": false})
	muted()
	a.voice(-1, share)
	b.voice(-1, map[string]any{"deaf": true})
	muted()
	b.voice(-1, map[string]any{"deaf": false})
	for i := 0; i < 50; i++ {
		frame := append([]byte{}, f.sound...)
		frame[len(frame)-1] = byte(i)
		a.binary(frame, false)
		a.binary(f.mic, false)
		b.receive(a, frame, false)
		b.receive(a, f.mic, false)
		c.receive(a, f.mic, false)
	}
	f.silent()
	b.send("watch", map[string]any{"id": 0})
	a.state(a.id, map[string]any{"screenViewers": []int{}})
	muted()
	b.watch(a, []int{b.id})
	a.voice(-1, map[string]any{"screen": false, "screenAudio": false})
	muted()
	a.voice(-1, share)
	muted()
	b.watch(a, []int{b.id})
	_ = b.video.Close()
	a.state(a.id, map[string]any{"screenViewers": []int{}})
	muted()
	_ = a.video.Close()
	a.state(a.id, map[string]any{"screen": false, "screenAudio": false})
}

func TestChannelPermissionsBroadcastAndAttachmentCleanup(t *testing.T) {
	f := newCallFixture(t)
	a, b, c, d := f.first, f.second, f.third, f.fourth
	a.send("role", map[string]any{"id": c.id, "role": "admin"})
	c.state(c.id, map[string]any{"role": "admin"})
	a.send("dm", map[string]any{"id": b.id})
	dm := asInt(a.wait("channels", nil)["open"])
	b.wait("channels", nil)
	for _, p := range []*testPeer{a, c} {
		p.reject("renameChannel", map[string]any{"id": dm, "name": "Личный"})
		p.reject("deleteChannel", map[string]any{"id": dm})
	}
	b.reject("createVoice", map[string]any{"name": "Без прав"})
	for _, ch := range []int{1, -1} {
		b.reject("renameChannel", map[string]any{"id": ch, "name": "Без прав"})
		b.reject("deleteChannel", map[string]any{"id": ch})
	}
	c.send("create", map[string]any{"name": "Проект"})
	ch := asInt(c.wait("channels", nil)["open"])
	if ch <= 0 {
		t.Fatal("expected positive channel id")
	}
	for _, p := range []*testPeer{a, b, d} {
		if asInt(p.wait("channels", nil)["open"]) != 0 {
			t.Fatal("non-initiator should get open=0")
		}
	}
	a.send("renameChannel", map[string]any{"id": ch, "name": "Проект 2"})
	for _, p := range []*testPeer{a, b, c, d} {
		list := p.wait("channels", nil)["channels"].([]any)
		if findItem(list, map[string]any{"id": ch, "name": "Проект 2"}) == nil {
			t.Fatal("renamed channel missing")
		}
		hasDM := findItem(list, map[string]any{"id": dm}) != nil
		if hasDM != (p == a || p == b) {
			t.Fatal("DM visibility wrong")
		}
	}
	fid := uploadFile(t, f.s, b, d, ch)["file"].(map[string]any)["id"].(string)
	c.send("deleteChannel", map[string]any{"id": ch})
	for _, p := range []*testPeer{a, b, c, d} {
		if findItem(p.wait("channels", nil)["channels"].([]any), map[string]any{"id": ch}) != nil {
			t.Fatal("deleted channel still present")
		}
	}
	if _, err := os.Stat(filepath.Join(f.s.dbPath+".files", fid)); !os.IsNotExist(err) {
		t.Fatal("deleted channel attachment still on disk")
	}
	f.s.get("/api/files/"+fid, b.cookie, 404)
	b.reject("history", map[string]any{"channel": ch})
	a.reject("deleteChannel", map[string]any{"id": ch})
}

func TestRemovingOccupiedRoomEndsCallsAndSubscriptions(t *testing.T) {
	f := newCallFixture(t)
	a, b, c, d := f.first, f.second, f.third, f.fourth
	rooms := func() []any {
		updated := a.wait("channels", nil)["voiceRooms"].([]any)
		for _, p := range []*testPeer{b, c, d} {
			if !reflect.DeepEqual(p.wait("channels", nil)["voiceRooms"], updated) {
				t.Fatal("voiceRooms mismatch across peers")
			}
		}
		return updated
	}
	a.send("role", map[string]any{"id": c.id, "role": "admin"})
	c.state(c.id, map[string]any{"role": "admin"})
	c.send("createVoice", map[string]any{"name": "Игровая"})
	room := asInt(findItem(rooms(), map[string]any{"name": "Игровая"})["id"])
	if room >= -2 {
		t.Fatalf("expected room < -2, got %d", room)
	}
	a.send("renameChannel", map[string]any{"id": room, "name": "Совещание"})
	if findItem(rooms(), map[string]any{"id": room, "name": "Совещание"}) == nil {
		t.Fatal("renamed voice room missing")
	}
	for _, p := range []*testPeer{a, b} {
		p.attach()
		p.voice(room, map[string]any{"screen": true, "screenAudio": true})
	}
	b.watch(a, []int{b.id})
	c.send("deleteChannel", map[string]any{"id": room})
	if findItem(rooms(), map[string]any{"id": room}) != nil {
		t.Fatal("deleted voice room still listed")
	}
	for _, p := range []*testPeer{a, b} {
		p.state(p.id, map[string]any{"voice": false, "room": 0, "screen": false, "screenAudio": false})
		p.reject("voice", map[string]any{"active": true, "room": room})
	}
	b.reject("watch", map[string]any{"id": a.id})
	a.binary(f.mic, false)
	a.history(1, 0)
	b.history(1, 0)
	a.voice(-1, nil)
	b.voice(-1, nil)
	a.send("voice", map[string]any{"active": true, "screen": true})
	a.state(a.id, map[string]any{"screen": true, "screenViewers": []int{}})
}

func TestDeletedVoiceRoomsStayDeletedOnRestart(t *testing.T) {
	s := newTestServer(t)
	s.start(startOpts{})
	sess := s.auth("Иван", true, 200, "")
	{
		owner := newTestPeer(t, s, sess)
		if len(owner.hello["voiceRooms"].([]any)) != 2 {
			t.Fatal("expected 2 initial voice rooms")
		}
		for _, id := range []int{-1, -2} {
			owner.send("deleteChannel", map[string]any{"id": id})
			if findItem(owner.wait("channels", nil)["voiceRooms"].([]any), map[string]any{"id": id}) != nil {
				t.Fatalf("voice room %d not deleted", id)
			}
		}
		owner.closeAll()
	}
	s.start(startOpts{})
	owner := newTestPeer(t, s, sess)
	if len(owner.hello["voiceRooms"].([]any)) != 0 {
		t.Fatal("voice rooms resurrected on restart")
	}
	owner.reject("voice", map[string]any{"active": true, "room": -1})
}

func TestBanRevokesAllSessionsAndMediaAndSurvivesRestart(t *testing.T) {
	s := newTestServer(t)
	s.start(startOpts{})
	owner := s.auth("Иван", true, 200, "")
	var fresh string
	var target int
	{
		a := newTestPeer(t, s, owner)
		b := newTestPeer(t, s, s.auth("Анна", true, 200, ""))
		c := newTestPeer(t, s, s.auth("Катя", true, 200, ""))
		d := newTestPeer(t, s, s.auth("Пётр", true, 200, ""))
		extra := newTestPeer(t, s, s.auth("Пётр", false, 200, ""))
		target = d.id
		a.send("role", map[string]any{"id": c.id, "role": "admin"})
		c.state(c.id, map[string]any{"role": "admin"})
		b.reject("ban", map[string]any{"id": target, "banned": true})
		a.reject("ban", map[string]any{"id": a.id, "banned": true})
		for _, id := range []int{c.id, a.id} {
			c.reject("ban", map[string]any{"id": id, "banned": true})
		}
		a.send("role", map[string]any{"id": b.id, "role": "admin"})
		c.state(b.id, map[string]any{"role": "admin"})
		c.reject("ban", map[string]any{"id": b.id, "banned": true})
		c.reject("ban", map[string]any{"id": target, "banned": "true"})
		a.attach()
		d.attach()
		a.voice(-1, map[string]any{"screen": true})
		d.voice(-1, nil)
		d.watch(a, []int{target})
		c.send("ban", map[string]any{"id": target, "banned": true})
		users := a.state(target, map[string]any{"banned": true, "online": false, "voice": false})
		if !jsonEqual(findItem(users, map[string]any{"id": a.id})["screenViewers"], []int{}) {
			t.Fatal("banned viewer still in screenViewers")
		}
		for _, sock := range []*websocket.Conn{d.chat, extra.chat, d.video} {
			_ = sock.SetReadDeadline(time.Now().Add(4 * time.Second))
			for {
				mt, _, err := sock.ReadMessage()
				if err != nil {
					break
				}
				if mt != websocket.TextMessage {
					t.Fatal("expected socket close after ban")
				}
			}
		}
		for _, ck := range []string{d.cookie, extra.cookie} {
			s.get("/api/me", ck, 401)
			if _, st, err := s.dialWS(s.wsURL(false), s.headers(ck)); err == nil || st != 401 {
				t.Fatalf("expected 401 for banned cookie, got %d", st)
			}
		}
		s.auth("Пётр", false, 403, "")
		s.auth("Пётр", false, 401, "wrong-password")
		a.reject("role", map[string]any{"id": target, "role": "admin"})
		c.send("ban", map[string]any{"id": target, "banned": false})
		a.state(target, map[string]any{"banned": false, "online": false})
		for _, ck := range []string{d.cookie, extra.cookie} {
			s.get("/api/me", ck, 401)
		}
		fresh = s.auth("Пётр", false, 200, "")
		s.get("/api/me", fresh, 200)
		a.send("ban", map[string]any{"id": c.id, "banned": true})
		a.state(c.id, map[string]any{"banned": true, "role": "admin", "online": false})
		b.reject("ban", map[string]any{"id": c.id, "banned": false})
		a.send("ban", map[string]any{"id": c.id, "banned": false})
		a.state(c.id, map[string]any{"banned": false, "role": "admin"})
		a.send("ban", map[string]any{"id": target, "banned": true})
		a.state(target, map[string]any{"banned": true})
		for _, p := range []*testPeer{a, b, c, d, extra} {
			p.closeAll()
		}
	}
	s.start(startOpts{})
	s.auth("Пётр", false, 403, "")
	s.get("/api/me", fresh, 401)
	a := newTestPeer(t, s, owner)
	a.send("ban", map[string]any{"id": target, "banned": false})
	a.state(target, map[string]any{"banned": false})
	s.auth("Пётр", false, 200, "")
}

func TestSlowBodyRequestsDoNotBlockHealthOrLogin(t *testing.T) {
	s := newTestServer(t)
	s.start(startOpts{})
	s.auth("Ира", true, 200, "")

	// Open 4 stalled raw TCP connections with incomplete POST /api/login bodies.
	stalled := make([]net.Conn, 4)
	for i := range stalled {
		c, err := net.DialTimeout("tcp", s.addr, 3*time.Second)
		if err != nil {
			t.Fatal(err)
		}
		defer c.Close()
		req := fmt.Sprintf("POST /api/login HTTP/1.1\r\nHost: %s\r\nOrigin: %s\r\nContent-Type: application/json\r\nContent-Length: 100\r\n\r\n{\"name\":",
			s.addr, s.origin)
		if _, err := c.Write([]byte(req)); err != nil {
			t.Fatal(err)
		}
		stalled[i] = c
	}

	// Give the server a moment to enter Read on all 4 stalled connections.
	time.Sleep(50 * time.Millisecond)

	// Both /health and a real /api/login must still succeed promptly without blocking on stalled clients.
	s.get("/health", "", 200)
	if ck := s.auth("Ира", false, 200, ""); ck == "" {
		t.Fatal("login blocked by stalled connections")
	}
}

func TestInvalidUTF8InHTTPAuthJSONIsRejected(t *testing.T) {
	s := newTestServer(t)
	s.start(startOpts{})

	badBody := []byte(fmt.Sprintf("{\"name\":\"Ира\xff\",\"password\":\"%s\",\"invite\":\"%s\"}", s.password, s.invite))
	resp := s.doReq(http.MethodPost, "/api/register", s.headers(""), bytes.NewReader(badBody), "application/json")
	defer resp.Body.Close()
	if resp.StatusCode != 400 {
		t.Fatalf("expected 400 for invalid UTF-8 in HTTP JSON, got %d", resp.StatusCode)
	}
	users, err := s.db.Users()
	if err != nil || len(users) != 0 {
		t.Fatalf("invalid UTF-8 created a user: %+v %v", users, err)
	}
}

func TestKeepAliveExpectContinueAndBadWebSocketUpgradeReturnSecureJSON(t *testing.T) {
	s := newTestServer(t)
	s.start(startOpts{})
	cookie := s.auth("Ира", true, 200, "")

	// Reused keep-alive connection sending GET /health followed by POST /api/login with Expect: 100-continue.
	conn, err := net.DialTimeout("tcp", s.addr, 3*time.Second)
	if err != nil {
		t.Fatal(err)
	}
	defer conn.Close()
	_ = conn.SetDeadline(time.Now().Add(5 * time.Second))
	br := bufio.NewReader(conn)

	if _, err := conn.Write([]byte(fmt.Sprintf("GET /health HTTP/1.1\r\nHost: %s\r\n\r\n", s.addr))); err != nil {
		t.Fatal(err)
	}
	resp1, err := http.ReadResponse(br, &http.Request{Method: http.MethodGet})
	if err != nil {
		t.Fatal(err)
	}
	_, _ = io.ReadAll(resp1.Body)
	_ = resp1.Body.Close()
	if resp1.StatusCode != 200 {
		t.Fatalf("first keep-alive GET status=%d", resp1.StatusCode)
	}

	body, _ := json.Marshal(map[string]string{"name": "Ира", "password": s.password})
	req2 := fmt.Sprintf("POST /api/login HTTP/1.1\r\nHost: %s\r\nOrigin: %s\r\nContent-Type: application/json\r\nExpect: 100-continue\r\nContent-Length: %d\r\n\r\n",
		s.addr, s.origin, len(body))
	if _, err := conn.Write([]byte(req2)); err != nil {
		t.Fatal(err)
	}
	line, err := br.ReadString('\n')
	if err != nil || !strings.Contains(line, "100") {
		t.Fatalf("expected 100 Continue on keep-alive conn, got %q (%v)", line, err)
	}
	_, _ = br.ReadString('\n') // blank line after 100 Continue
	if _, err := conn.Write(body); err != nil {
		t.Fatal(err)
	}
	resp2, err := http.ReadResponse(br, &http.Request{Method: http.MethodPost})
	if err != nil {
		t.Fatal(err)
	}
	_, _ = io.ReadAll(resp2.Body)
	_ = resp2.Body.Close()
	if resp2.StatusCode != 200 {
		t.Fatalf("second keep-alive POST status=%d", resp2.StatusCode)
	}

	// Non-upgrade GET /ws with valid Origin/Cookie/Sec-WebSocket headers must return JSON + no-store.
	hdr := s.headers(cookie)
	hdr.Set("Sec-WebSocket-Version", "13")
	hdr.Set("Sec-WebSocket-Key", "dGhlIHNhbXBsZSBub25jZQ==")
	badWS := s.doReq(http.MethodGet, "/ws", hdr, nil, "")
	defer badWS.Body.Close()
	raw, _ := io.ReadAll(badWS.Body)
	if badWS.StatusCode != 400 || badWS.Header.Get("Cache-Control") != "no-store" ||
		!strings.Contains(badWS.Header.Get("Content-Type"), "application/json") ||
		!strings.Contains(string(raw), `"error"`) {
		t.Fatalf("bad WS upgrade response: status=%d hdr=%v body=%s", badWS.StatusCode, badWS.Header, string(raw))
	}
}


