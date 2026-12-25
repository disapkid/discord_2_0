package network_test

import (
	"crypto/hmac"
	"crypto/sha256"
	"encoding/base64"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strconv"
	"strings"
	"sync"
	"testing"
	"time"

	"doscord/server/internal/infrastructure/identity"
	"doscord/server/internal/infrastructure/network"
)

type liveKitFixture struct {
	t         *testing.T
	s         *testServer
	secret    string
	url       string
	sfu       *httptest.Server
	mu        sync.Mutex
	deletions map[string][]string
	failOnce  string
	notify    chan struct{}
}

func newLiveKitFixture(t *testing.T) *liveKitFixture {
	t.Helper()
	f := &liveKitFixture{
		t:         t,
		s:         newTestServer(t),
		secret:    identity.MustToken(),
		url:       "ws://127.0.0.1:7880",
		deletions: make(map[string][]string),
		notify:    make(chan struct{}, 32),
	}
	mux := http.NewServeMux()
	mux.HandleFunc("/twirp/livekit.RoomService/DeleteRoom", func(w http.ResponseWriter, r *http.Request) {
		var body struct {
			Room string `json:"room"`
		}
		_ = json.NewDecoder(r.Body).Decode(&body)
		header := r.Header.Get("Authorization")
		f.mu.Lock()
		f.deletions[body.Room] = append(f.deletions[body.Room], header)
		count := len(f.deletions[body.Room])
		status := http.StatusOK
		if body.Room == f.failOnce && count == 1 {
			status = http.StatusServiceUnavailable
		}
		f.mu.Unlock()
		select {
		case f.notify <- struct{}{}:
		default:
		}
		w.Header().Set("Content-Type", "application/json")
		w.WriteHeader(status)
		_, _ = w.Write([]byte("{}"))
	})
	f.sfu = httptest.NewServer(mux)
	t.Cleanup(f.sfu.Close)
	f.s.start(startOpts{
		lkURL:    f.url,
		lkKey:    "test",
		lkSecret: f.secret,
		lkAPI:    f.sfu.URL,
	})
	return f
}

func (f *liveKitFixture) expectDelete(room string, minimum int) {
	f.t.Helper()
	deadline := time.After(5 * time.Second)
	for {
		f.mu.Lock()
		calls := f.deletions[room]
		if len(calls) >= minimum {
			header := calls[len(calls)-1]
			f.mu.Unlock()
			if !strings.HasPrefix(header, "Bearer ") {
				f.t.Fatalf("missing Bearer prefix: %q", header)
			}
			claims := f.claimsFor(strings.TrimPrefix(header, "Bearer "))
			if int64(claims["exp"].(float64)) > time.Now().Unix()+30 {
				f.t.Fatal("service token exp too long")
			}
			if !jsonEqual(claims["video"], map[string]any{"roomCreate": true}) {
				f.t.Fatalf("unexpected service grant: %v", claims["video"])
			}
			return
		}
		f.mu.Unlock()
		select {
		case <-f.notify:
		case <-deadline:
			f.t.Fatalf("timed out waiting for %d DeleteRoom calls for %q", minimum, room)
		}
	}
}

func (f *liveKitFixture) voice(peer *testPeer, room int, options map[string]any) {
	f.t.Helper()
	cmd := make(map[string]any, len(options)+3)
	for k, v := range options {
		cmd[k] = v
	}
	cmd["rtc"] = true
	cmd["active"] = room != 0
	cmd["room"] = room
	peer.send("voice", cmd)
	peer.history(1, 0)
}

func (f *liveKitFixture) refresh(peer *testPeer) map[string]any {
	f.t.Helper()
	peer.history(1, 0)
	peer.send("rtcRefresh", nil)
	return peer.wait("users", nil)
}

func (f *liveKitFixture) claimsFor(token string) map[string]any {
	f.t.Helper()
	parts := strings.Split(token, ".")
	if len(parts) != 3 {
		f.t.Fatalf("invalid JWT: %q", token)
	}
	hdrBytes, err := base64.RawURLEncoding.DecodeString(parts[0])
	if err != nil {
		f.t.Fatal(err)
	}
	var hdr map[string]any
	_ = json.Unmarshal(hdrBytes, &hdr)
	if hdr["alg"] != "HS256" {
		f.t.Fatalf("unexpected alg: %v", hdr["alg"])
	}
	mac := hmac.New(sha256.New, []byte(f.secret))
	mac.Write([]byte(parts[0] + "." + parts[1]))
	sig, err := base64.RawURLEncoding.DecodeString(parts[2])
	if err != nil || !hmac.Equal(sig, mac.Sum(nil)) {
		f.t.Fatal("JWT HMAC verification failed")
	}
	claimBytes, err := base64.RawURLEncoding.DecodeString(parts[1])
	if err != nil {
		f.t.Fatal(err)
	}
	var claims map[string]any
	_ = json.Unmarshal(claimBytes, &claims)
	if claims["iss"] != "test" {
		f.t.Fatalf("unexpected iss: %v", claims["iss"])
	}
	now := time.Now().Unix()
	if int64(claims["nbf"].(float64)) > now || int64(claims["exp"].(float64)) <= now ||
		int64(claims["exp"].(float64)) > now+120 {
		f.t.Fatalf("unexpected nbf/exp: %v %v (now=%d)", claims["nbf"], claims["exp"], now)
	}
	return claims
}

func (f *liveKitFixture) grant(peer *testPeer, entry map[string]any) map[string]any {
	f.t.Helper()
	claims := f.claimsFor(entry["token"].(string))
	if claims["sub"] != strconv.Itoa(peer.id) {
		f.t.Fatalf("sub mismatch: %v vs %d", claims["sub"], peer.id)
	}
	video := claims["video"].(map[string]any)
	if video["roomJoin"] != true || video["room"] != entry["name"] || video["canPublishData"] != false {
		f.t.Fatalf("unexpected video grant: %v", video)
	}
	for _, forbidden := range []string{"roomAdmin", "roomCreate", "roomList"} {
		if video[forbidden] == true {
			f.t.Fatalf("privileged grant %s leaked to client", forbidden)
		}
	}
	return video
}

func TestLiveKitDeleteRetiredScreenAndCallOnSfuAndRetryTransientFailure(t *testing.T) {
	f := newLiveKitFixture(t)
	a := newTestPeer(t, f.s, f.s.auth("Ирина", true, 200, ""))
	b := newTestPeer(t, f.s, f.s.auth("Олег", true, 200, ""))
	a.attach()
	b.attach()
	f.voice(a, -1, map[string]any{"screen": true})
	f.voice(b, -1, nil)
	b.watch(a, []int{b.id})
	active := f.refresh(a)["rtc"].(map[string]any)
	call := active["call"].(map[string]any)["name"].(string)
	screen := active["publish"].(map[string]any)["name"].(string)

	f.mu.Lock()
	f.failOnce = screen
	f.mu.Unlock()

	b.send("watch", map[string]any{"id": 0})
	a.state(a.id, map[string]any{"screenViewers": []int{}})
	f.expectDelete(screen, 2)
	if f.refresh(a)["rtc"].(map[string]any)["call"].(map[string]any)["name"] != call {
		t.Fatal("call room should not rotate when only screen retired")
	}
	f.mu.Lock()
	_, callDeleted := f.deletions[call]
	f.mu.Unlock()
	if callDeleted {
		t.Fatal("call room should not be deleted yet")
	}
	a.send("ban", map[string]any{"id": b.id, "banned": true})
	a.state(b.id, map[string]any{"banned": true})
	f.expectDelete(call, 1)
	if f.refresh(a)["rtc"].(map[string]any)["call"].(map[string]any)["name"] == call {
		t.Fatal("call room must rotate after ban")
	}
}

func TestLiveKitIncrementalMuteAndCameraOnlyChangeTheRequestingPeerGrant(t *testing.T) {
	f := newLiveKitFixture(t)
	a := newTestPeer(t, f.s, f.s.auth("Ирина", true, 200, ""))
	b := newTestPeer(t, f.s, f.s.auth("Олег", true, 200, ""))
	c := newTestPeer(t, f.s, f.s.auth("Кирилл", true, 200, ""))
	c.attach()
	f.voice(a, -1, nil)
	f.voice(b, -1, nil)
	f.voice(c, -1, map[string]any{"rtcId": "first"})
	shared := f.refresh(a)["rtc"].(map[string]any)["call"].(map[string]any)["name"].(string)

	f.voice(c, -1, map[string]any{"rtcId": "second", "rtcUpdate": "first", "muted": true})
	silent := f.refresh(c)["rtc"].(map[string]any)["call"].(map[string]any)
	if silent["name"] != shared || !jsonEqual(silent["sources"], []string{}) || f.grant(c, silent)["canPublish"] != false {
		t.Fatalf("incremental mute failed: %v", silent)
	}
	f.voice(c, -1, map[string]any{"rtcId": "third", "rtcUpdate": "second", "camera": true})
	pub := f.refresh(c)["rtc"].(map[string]any)["call"].(map[string]any)
	if pub["name"] != shared || !jsonEqual(pub["sources"], []string{"microphone", "camera"}) ||
		!jsonEqual(f.grant(c, pub)["canPublishSources"], pub["sources"]) {
		t.Fatalf("incremental camera failed: %v", pub)
	}
	for _, p := range []*testPeer{a, b} {
		stable := f.refresh(p)["rtc"].(map[string]any)["call"].(map[string]any)
		if stable["name"] != shared || !jsonEqual(stable["sources"], []string{"microphone"}) {
			t.Fatalf("other peer changed unexpectedly: %v", stable)
		}
	}
	f.voice(c, -1, map[string]any{"rtcId": "fourth", "rtcUpdate": "first", "muted": true})
	replacement := f.refresh(a)["rtc"].(map[string]any)["call"].(map[string]any)["name"].(string)
	if replacement == shared {
		t.Fatal("stale rtcUpdate must rotate room")
	}
	f.voice(c, -2, map[string]any{"rtcId": "fifth", "rtcUpdate": "fourth"})
	if f.refresh(a)["rtc"].(map[string]any)["call"].(map[string]any)["name"] == replacement {
		t.Fatal("room departure must rotate room")
	}
}

func TestLiveKitGrantsFollowConnectionRoomMuteAndBan(t *testing.T) {
	f := newLiveKitFixture(t)
	a := newTestPeer(t, f.s, f.s.auth("Ирина", true, 200, ""))
	b := newTestPeer(t, f.s, f.s.auth("Олег", true, 200, ""))
	other := newTestPeer(t, f.s, a.cookie)
	if a.hello["rtc"] != true {
		t.Fatal("hello.rtc must be true")
	}
	a.attach()
	f.voice(a, -1, map[string]any{"camera": true})
	initial := f.refresh(a)["rtc"].(map[string]any)
	if initial["url"] != f.url || asInt(initial["room"]) != -1 {
		t.Fatalf("unexpected initial rtc: %v", initial)
	}
	av := f.grant(a, initial["call"].(map[string]any))
	if av["canPublish"] != true || av["canSubscribe"] != true || !jsonEqual(av["canPublishSources"], []string{"microphone", "camera"}) {
		t.Fatalf("unexpected av grant: %v", av)
	}
	if _, ok := f.refresh(other)["rtc"]; ok {
		t.Fatal("other device must not receive rtc")
	}
	other.reject("voice", map[string]any{"rtc": true, "active": true, "room": -1})
	f.voice(b, -1, nil)
	joined := f.refresh(b)["rtc"].(map[string]any)["call"].(map[string]any)
	if joined["name"] == initial["call"].(map[string]any)["name"] ||
		joined["name"] != f.refresh(a)["rtc"].(map[string]any)["call"].(map[string]any)["name"] {
		t.Fatal("room name did not rotate/match on join")
	}
	f.voice(b, -1, map[string]any{"muted": true})
	muted := f.refresh(b)["rtc"].(map[string]any)["call"].(map[string]any)
	if muted["name"] == joined["name"] || f.grant(b, muted)["canPublish"] != false {
		t.Fatal("mute without selfUpdate must rotate room")
	}
	f.voice(b, -2, nil)
	if f.refresh(a)["rtc"].(map[string]any)["call"].(map[string]any)["name"] ==
		f.refresh(b)["rtc"].(map[string]any)["call"].(map[string]any)["name"] {
		t.Fatal("different rooms must have different names")
	}
	f.voice(b, -1, nil)
	back := f.refresh(b)["rtc"].(map[string]any)["call"].(map[string]any)
	if back["name"] == joined["name"] {
		t.Fatal("rejoin must mint fresh room name")
	}
	a.send("ban", map[string]any{"id": b.id, "banned": true})
	a.state(b.id, map[string]any{"banned": true})
	if f.refresh(a)["rtc"].(map[string]any)["call"].(map[string]any)["name"] == back["name"] {
		t.Fatal("ban must rotate room")
	}
	f.voice(a, 0, nil)
	left := f.refresh(a)
	if asInt(left["rtcRoom"]) != 0 {
		t.Fatal("expected rtcRoom=0")
	}
	if _, ok := left["rtc"]; ok {
		t.Fatal("rtc must be absent after leaving")
	}
}

func TestLiveKitOnlyCurrentSubscribersReceiveScreenGrants(t *testing.T) {
	f := newLiveKitFixture(t)
	a := newTestPeer(t, f.s, f.s.auth("Ирина", true, 200, ""))
	b := newTestPeer(t, f.s, f.s.auth("Олег", true, 200, ""))
	c := newTestPeer(t, f.s, f.s.auth("Пётр", true, 200, ""))
	for _, p := range []*testPeer{a, b, c} {
		p.attach()
		f.voice(p, -1, map[string]any{"screen": p == a, "screenAudio": p == a})
	}
	if _, ok := f.refresh(a)["rtc"].(map[string]any)["publish"]; ok {
		t.Fatal("host must not get publish grant without viewers")
	}
	b.watch(a, []int{b.id})
	sender := f.refresh(a)["rtc"].(map[string]any)["publish"].(map[string]any)
	viewer := f.refresh(b)["rtc"].(map[string]any)["watch"].(map[string]any)
	outsider := f.refresh(c)
	if _, ok := outsider["rtc"].(map[string]any)["watch"]; ok {
		t.Fatal("outsider must not get watch grant")
	}
	outsiderRaw, _ := json.Marshal(outsider)
	if strings.Contains(string(outsiderRaw), sender["name"].(string)) {
		t.Fatal("screen room name leaked to outsider")
	}
	if viewer["name"] != sender["name"] || asInt(viewer["host"]) != a.id {
		t.Fatal("watch grant mismatch")
	}
	pub := f.grant(a, sender)
	if pub["canSubscribe"] != false || pub["canPublish"] != true ||
		!jsonEqual(pub["canPublishSources"], []string{"screen_share", "screen_share_audio"}) {
		t.Fatalf("pub grant mismatch: %v", pub)
	}
	sub := f.grant(b, viewer)
	if sub["canSubscribe"] != true || sub["canPublish"] != false {
		t.Fatalf("sub grant mismatch: %v", sub)
	}
	c.watch(a, []int{b.id, c.id})
	shared := f.refresh(c)["rtc"].(map[string]any)["watch"].(map[string]any)["name"].(string)
	b.send("watch", map[string]any{"id": 0})
	a.state(a.id, map[string]any{"screenViewers": []int{c.id}})
	if _, ok := f.refresh(b)["rtc"].(map[string]any)["watch"]; ok {
		t.Fatal("unsubscribed peer still has watch grant")
	}
	remaining := f.refresh(c)["rtc"].(map[string]any)["watch"].(map[string]any)["name"].(string)
	if remaining == shared {
		t.Fatal("screen room must rotate when subscriber leaves")
	}
	f.voice(a, -1, map[string]any{"screen": true})
	videoOnly := f.refresh(a)["rtc"].(map[string]any)["publish"].(map[string]any)
	if videoOnly["name"] == remaining || !jsonEqual(f.grant(a, videoOnly)["canPublishSources"], []string{"screen_share"}) {
		t.Fatal("stopping screenAudio must rotate and narrow publish sources")
	}
	_ = c.video.Close()
	a.state(a.id, map[string]any{"screenViewers": []int{}})
	if _, ok := f.refresh(a)["rtc"].(map[string]any)["publish"]; ok {
		t.Fatal("publish grant remained after last viewer disconnected")
	}
}

func TestLiveKitLegacyAndDeafUseWebSocketWithoutDuplicateMedia(t *testing.T) {
	f := newLiveKitFixture(t)
	a := newTestPeer(t, f.s, f.s.auth("Ирина", true, 200, ""))
	b := newTestPeer(t, f.s, f.s.auth("Олег", true, 200, ""))
	mic := make([]byte, 960)
	for i := range mic {
		mic[i] = 'a'
	}
	f.voice(a, -1, nil)
	b.voice(-1, nil)
	mixed := f.refresh(a)
	if _, ok := mixed["rtc"]; ok || asInt(mixed["rtcRoom"]) != -1 {
		t.Fatalf("mixed call should fall back to WS: %v", mixed)
	}
	a.binary(mic, false)
	b.receive(a, mic, false)
	f.voice(b, -1, nil)
	first := f.refresh(a)["rtc"].(map[string]any)["call"].(map[string]any)["name"].(string)
	// In RTC mode, WS binary audio must be suppressed.
	a.binary(mic, false)
	a.history(1, 0)
	b.history(1, 0)
	f.voice(b, -1, map[string]any{"deaf": true})
	if _, ok := f.refresh(a)["rtc"]; ok {
		t.Fatal("deaf participant must disable RTC for call")
	}
	if _, ok := f.refresh(b)["rtc"]; ok {
		t.Fatal("deaf participant must not have RTC")
	}
	a.binary(mic, false)
	a.history(1, 0)
	b.history(1, 0)
	f.voice(b, -1, nil)
	if f.refresh(a)["rtc"].(map[string]any)["call"].(map[string]any)["name"] == first {
		t.Fatal("re-entering RTC must mint new room name")
	}
}

func TestLiveKitOnlyCurrentVoiceRequestCanTriggerFallback(t *testing.T) {
	f := newLiveKitFixture(t)
	a := newTestPeer(t, f.s, f.s.auth("Ирина", true, 200, ""))
	b := newTestPeer(t, f.s, f.s.auth("Олег", true, 200, ""))
	f.voice(a, -1, map[string]any{"rtcId": "old"})
	f.voice(b, -1, map[string]any{"rtcId": "other"})
	f.voice(a, -2, map[string]any{"rtcId": "new"})
	a.send("rtcFallback", map[string]any{"rtcId": "old"})
	cur := f.refresh(a)
	if cur["rtcId"] != "new" || asInt(cur["rtcRoom"]) != -2 || asInt(cur["rtc"].(map[string]any)["room"]) != -2 {
		t.Fatalf("stale rtcFallback affected new call: %v", cur)
	}
	a.reject("voice", map[string]any{"active": true, "rtc": true, "rtcId": strings.Repeat("x", 37)})
	if f.refresh(a)["rtcId"] != "new" {
		t.Fatal("rejected voice modified rtcId")
	}
	f.voice(a, -1, map[string]any{"rtcId": "back"})
	a.send("rtcFallback", map[string]any{"rtcId": "back"})
	reply := a.wait("users", nil)
	if reply["rtcId"] != "back" || asInt(reply["rtcRoom"]) != -1 {
		t.Fatalf("fallback reply mismatch: %v", reply)
	}
	if _, ok := reply["rtc"]; ok {
		t.Fatal("fallback did not remove rtc")
	}
	a.send("rtcFallback", map[string]any{"rtcId": "back"})
	a.send("history", map[string]any{"channel": 1})
	rep := a.wait("users", nil)
	if rep["rtcId"] != "back" {
		t.Fatal("repeated fallback rtcId mismatch")
	}
	if _, ok := rep["rtc"]; ok {
		t.Fatal("repeated fallback must not restore rtc")
	}
	a.wait("history", nil)
	other := f.refresh(b)
	if other["rtcId"] != "other" {
		t.Fatal("other peer rtcId changed")
	}
	if _, ok := other["rtc"]; ok {
		t.Fatal("other peer must also fall back to WS")
	}
	mic := make([]byte, 960)
	for i := range mic {
		mic[i] = 'x'
	}
	b.binary(mic, false)
	a.receive(b, mic, false)
}

func TestLiveKitPrivateCallSecretsRotateOnReconnectAndStayPrivate(t *testing.T) {
	f := newLiveKitFixture(t)
	a := newTestPeer(t, f.s, f.s.auth("Ирина", true, 200, ""))
	b := newTestPeer(t, f.s, f.s.auth("Олег", true, 200, ""))
	c := newTestPeer(t, f.s, f.s.auth("Пётр", true, 200, ""))
	a.send("dm", map[string]any{"id": b.id})
	dm := asInt(a.wait("channels", nil)["open"])
	b.wait("channels", nil)
	f.voice(a, dm, nil)
	b.wait("ring", nil)
	f.voice(b, dm, nil)
	shared := f.refresh(a)["rtc"].(map[string]any)["call"].(map[string]any)["name"].(string)
	if f.refresh(b)["rtc"].(map[string]any)["call"].(map[string]any)["name"] != shared {
		t.Fatal("DM call room name mismatch")
	}
	c.reject("voice", map[string]any{"active": true, "rtc": true, "room": dm})
	denied := f.refresh(c)
	if _, ok := denied["rtc"]; ok {
		t.Fatal("outsider got rtc for DM")
	}
	deniedRaw, _ := json.Marshal(denied)
	if strings.Contains(string(deniedRaw), shared) {
		t.Fatal("DM room secret leaked to outsider")
	}
	if asInt(findItem(denied["users"].([]any), map[string]any{"id": a.id})["room"]) != 0 {
		t.Fatal("DM room id leaked to outsider")
	}
	_ = b.chat.Close()
	a.state(b.id, map[string]any{"voice": false})
	if f.refresh(a)["rtc"].(map[string]any)["call"].(map[string]any)["name"] == shared {
		t.Fatal("DM room must rotate on disconnect")
	}
	reconnected := newTestPeer(t, f.s, b.cookie)
	f.voice(reconnected, dm, nil)
	replacement := f.refresh(reconnected)["rtc"].(map[string]any)["call"].(map[string]any)["name"].(string)
	if replacement == shared || f.refresh(a)["rtc"].(map[string]any)["call"].(map[string]any)["name"] != replacement {
		t.Fatal("DM room did not rotate properly on reconnect")
	}
}

func TestSettingsAndInvitationValidation(t *testing.T) {
	t.Setenv("KRUG_BIND", "0.0.0.0")
	t.Setenv("KRUG_ORIGIN", "")
	if _, err := network.ReadSettings(); err == nil {
		t.Fatal("non-loopback without KRUG_ORIGIN must fail")
	}
	t.Setenv("KRUG_ORIGIN", "https://chat.example.org:8443/")
	if _, err := network.ReadSettings(); err == nil {
		t.Fatal("trailing slash in KRUG_ORIGIN must fail")
	}
	t.Setenv("KRUG_ORIGIN", "https://chat.example.org:8443")
	t.Setenv("KRUG_PORT", "8787")
	t.Setenv("KRUG_REGISTRATION", "closed")
	settings, err := network.ReadSettings()
	if err != nil || !settings.Closed || settings.Port != 8787 {
		t.Fatalf("unexpected settings: %+v %v", settings, err)
	}

	t.Setenv("KRUG_INVITE", "")
	dbPath := t.TempDir() + "/krug.sqlite"
	code1, err := network.Invitation(dbPath, testID{})
	if err != nil || len(code1) != 24 {
		t.Fatalf("generated invite failed: %q %v", code1, err)
	}
	code2, err := network.Invitation(dbPath, testID{})
	if err != nil || code2 != code1 {
		t.Fatalf("persisted invite changed: %q vs %q (%v)", code2, code1, err)
	}
	t.Setenv("KRUG_INVITE", "short")
	if _, err := network.Invitation(dbPath, testID{}); err == nil {
		t.Fatal("short KRUG_INVITE must fail")
	}
}
