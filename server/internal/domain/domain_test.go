package domain_test

import (
	"bytes"
	"strconv"
	"strings"
	"testing"
	"time"

	"doscord/server/internal/domain"
)

func TestAccessManagementAndBanPermissions(t *testing.T) {
	if domain.CanManageChannels("member") {
		t.Fatal("member must not manage channels")
	}
	if !domain.CanManageChannels("owner") || !domain.CanManageChannels("admin") {
		t.Fatal("owner and admin must manage channels")
	}
	if domain.CanBan(3, "member", 4, "member") {
		t.Fatal("member must not ban")
	}
	if !domain.CanBan(2, "admin", 3, "member") {
		t.Fatal("admin must ban member")
	}
	if domain.CanBan(2, "admin", 3, "admin") || domain.CanBan(2, "admin", 1, "owner") {
		t.Fatal("admin must not ban admin or owner")
	}
	if !domain.CanBan(1, "owner", 2, "admin") {
		t.Fatal("owner must ban admin")
	}
	if domain.CanBan(1, "owner", 1, "owner") {
		t.Fatal("owner must not ban self")
	}
	if domain.CanManageChannels("unknown") {
		t.Fatal("unknown role must not manage channels")
	}
	if !domain.IsUserError(domain.ValidateRole("owner")) {
		t.Fatal("owner role must not be assignable")
	}
	if err := domain.ValidateRole("admin"); err != nil {
		t.Fatal(err)
	}
	if err := domain.ValidateRole("member"); err != nil {
		t.Fatal(err)
	}
}

func TestRoutingRequiresMembershipSubscriptionAndCodecSupport(t *testing.T) {
	for _, room := range []int{-1, 13} {
		t.Run(strconv.Itoa(room), func(t *testing.T) {
			var host, viewer domain.Call
			host.Screen = true
			host.ScreenAudio = true
			host.Camera = true
			viewer.ScreenVP8 = true
			if viewer.CanWatch(host) {
				t.Fatal("cannot watch outside room")
			}
			host.Room = room
			viewer.Room = room + 1
			receives := func(stream domain.Stream, watching bool, codec domain.Codec) bool {
				return viewer.CanReceive(host, stream, codec, watching)
			}
			if viewer.CanWatch(host) {
				t.Fatal("cannot watch different room")
			}
			for _, stream := range []domain.Stream{domain.StreamVoice, domain.StreamScreenAudio, domain.StreamCamera, domain.StreamScreen} {
				if receives(stream, true, domain.CodecJpeg) {
					t.Fatalf("must not receive stream %v in different room", stream)
				}
			}
			viewer.Room = room
			if !viewer.CanWatch(host) {
				t.Fatal("must be able to watch in same room")
			}
			if !receives(domain.StreamVoice, false, domain.CodecJpeg) || !receives(domain.StreamCamera, false, domain.CodecJpeg) {
				t.Fatal("must receive voice and camera without watching")
			}
			if receives(domain.StreamScreen, false, domain.CodecJpeg) || receives(domain.StreamScreenAudio, false, domain.CodecJpeg) {
				t.Fatal("must not receive screen or screen audio without watching")
			}
			if !receives(domain.StreamScreen, true, domain.CodecVp8) {
				t.Fatal("must receive VP8 when supported")
			}
			if receives(domain.StreamScreen, true, domain.CodecH264) {
				t.Fatal("must not receive H264 without capability")
			}
			viewer.ScreenH264 = true
			if !receives(domain.StreamScreen, true, domain.CodecH264) {
				t.Fatal("must receive H264 when supported")
			}
			host.Muted = true
			if receives(domain.StreamVoice, true, domain.CodecJpeg) || !receives(domain.StreamScreenAudio, true, domain.CodecJpeg) {
				t.Fatal("mute must stop voice but preserve screen audio")
			}
			viewer.Deaf = true
			if receives(domain.StreamScreenAudio, true, domain.CodecJpeg) || !receives(domain.StreamScreen, true, domain.CodecJpeg) {
				t.Fatal("deaf viewer must not receive screen audio but still receive screen video")
			}
			viewer.Deaf = false
			host.Deaf = true
			if receives(domain.StreamScreenAudio, true, domain.CodecJpeg) {
				t.Fatal("deaf host must not publish screen audio")
			}
			host.Screen = false
			if viewer.CanWatch(host) || receives(domain.StreamScreen, true, domain.CodecJpeg) {
				t.Fatal("stopped screen must not be watchable or receivable")
			}
		})
	}
}

func TestRateResetsAtWindowBoundary(t *testing.T) {
	start := time.Unix(1000, 0)
	limit := domain.NewRate(start)
	if !limit.Allow(2, time.Second, start) {
		t.Fatal("1st allow failed")
	}
	if !limit.Allow(2, time.Second, start.Add(time.Millisecond)) {
		t.Fatal("2nd allow failed")
	}
	if limit.Allow(2, time.Second, start.Add(999*time.Millisecond)) {
		t.Fatal("3rd allow within window should fail")
	}
	if !limit.Allow(2, time.Second, start.Add(time.Second)) {
		t.Fatal("allow at boundary should succeed")
	}
}

func TestRepairBudgetIsPerSenderAndRolling(t *testing.T) {
	start := time.Unix(1000, 0)
	var host, other domain.Call
	if !host.AllowRepair(start) {
		t.Fatal("1st repair should succeed")
	}
	if !host.AllowRepair(start.Add(300 * time.Millisecond)) {
		t.Fatal("2nd repair should succeed")
	}
	if host.AllowRepair(start.Add(999 * time.Millisecond)) {
		t.Fatal("3rd repair within 1s should fail")
	}
	if !other.AllowRepair(start.Add(999 * time.Millisecond)) {
		t.Fatal("other host budget must be independent")
	}
	if !host.AllowRepair(start.Add(1000 * time.Millisecond)) {
		t.Fatal("repair at 1000ms should succeed")
	}
	if host.AllowRepair(start.Add(1299 * time.Millisecond)) {
		t.Fatal("repair at 1299ms should fail")
	}
	if !host.AllowRepair(start.Add(1300 * time.Millisecond)) {
		t.Fatal("repair at 1300ms should succeed")
	}
}

func TestValidationNamesAreCaseInsensitiveAndCountUnicodeCharacters(t *testing.T) {
	key, err := domain.NameKey("ПРИВЕТ-YoЁ")
	if err != nil || key != "привет-yoё" {
		t.Fatalf("got (%q, %v), want привет-yoё", key, err)
	}
	name := strings.Repeat("a", 23) + "🌙"
	if key, err := domain.NameKey(name); err != nil || key != name {
		t.Fatalf("24-char unicode name failed: %q, %v", key, err)
	}
	if !domain.IsUserError(errOnly(domain.NameKey(name + "я"))) {
		t.Fatal("25-char name must fail")
	}
	if !domain.IsUserError(errOnly(domain.NameKey("X\x00Y"))) {
		t.Fatal("nul byte in name must fail")
	}
	for _, invalid := range []string{"", " Анна", "Анна\u00a0", "Ан\u200bна", "a\nb", "a\u202eb"} {
		if !domain.IsUserError(errOnly(domain.NameKey(invalid))) {
			t.Fatalf("expected error for invalid name %q", invalid)
		}
	}
}

func TestValidationMessagesAllowLineBreaksButRequireVisibleContent(t *testing.T) {
	if err := domain.ValidateText("первая\n\tвторая"); err != nil {
		t.Fatal(err)
	}
	if err := domain.ValidateText(strings.Repeat("a", 1999) + "🌙"); err != nil {
		t.Fatal(err)
	}
	if !domain.IsUserError(domain.ValidateText(strings.Repeat("a", 2001))) {
		t.Fatal("2001 chars must fail")
	}
	if !domain.IsUserError(domain.ValidateText("\t\n\u200b\u00a0")) {
		t.Fatal("invisible-only text must fail")
	}
}

func TestValidationMalformedUtf8IsRejected(t *testing.T) {
	if !domain.ValidUTF8("Тест.bin 🌙") || !domain.ValidUTF8("") {
		t.Fatal("valid UTF-8 rejected")
	}
	for _, invalid := range []string{"\x80", "\xc0\xaf", "\xe0\x80\x80", "\xed\xa0\x80", "\xf0\x80\x80\x80", "\xf4\x90\x80\x80", "\xf0\x9f"} {
		if domain.ValidUTF8(invalid) {
			t.Fatalf("expected invalid UTF-8 for %x", invalid)
		}
		if !domain.IsUserError(domain.ValidateText(invalid)) {
			t.Fatalf("ValidateText should reject %x", invalid)
		}
		if !domain.IsUserError(errOnly(domain.NameKey(invalid))) {
			t.Fatalf("NameKey should reject %x", invalid)
		}
	}
}

func TestValidationPasswordAndNoncesAndReactions(t *testing.T) {
	if !domain.IsUserError(domain.ValidateCredentials("Анна", "примеря")) {
		t.Fatal("7-char password must fail")
	}
	if err := domain.ValidateCredentials("Анна", "восемь12"); err != nil {
		t.Fatal(err)
	}
	if err := domain.ValidateCredentials("Анна", strings.Repeat("x", 256)); err != nil {
		t.Fatal(err)
	}
	if !domain.IsUserError(domain.ValidateCredentials("Анна", strings.Repeat("x", 257))) {
		t.Fatal("257-byte password must fail")
	}

	if err := domain.ValidateNonce(strings.Repeat("x", 128)); err != nil {
		t.Fatal(err)
	}
	if !domain.IsUserError(domain.ValidateNonce(strings.Repeat("x", 129))) {
		t.Fatal("129-byte nonce must fail")
	}
	if !domain.IsUserError(domain.ValidateNonce("a\x00b")) {
		t.Fatal("nul nonce must fail")
	}
	if !domain.IsUserError(domain.ValidateNonce("")) {
		t.Fatal("empty nonce must fail")
	}
	if err := domain.ValidateReaction("👍"); err != nil {
		t.Fatal(err)
	}
	if !domain.IsUserError(domain.ValidateReaction("👍👍")) {
		t.Fatal("unknown reaction must fail")
	}
}

func errOnly(_ string, err error) error { return err }

func makePacket(marker byte, length int) *domain.SharedPayload {
	return domain.NewSharedPayload(bytes.Repeat([]byte{marker}, length))
}

func expectVideo(t *testing.T, q *domain.VideoQueue, marker byte) {
	t.Helper()
	if q.Empty() {
		t.Fatalf("missing frame, expected %q", marker)
	}
	pkt := q.Pop()
	if len(pkt.Data) == 0 || pkt.Data[0] != marker {
		t.Fatalf("got marker %q, want %q", pkt.Data[0], marker)
	}
}

func TestVideoQueueRoundRobinAcrossActiveStreams(t *testing.T) {
	q := domain.NewVideoQueue(0)
	q.Push(1, 1, makePacket('a', 8), domain.FrameJpeg)
	q.Push(1, 2, makePacket('b', 8), domain.FrameJpeg)
	q.Push(2, 1, makePacket('c', 8), domain.FrameJpeg)
	for i := 0; i < 1000; i++ {
		q.Push(1, 1, makePacket('x', 8), domain.FrameJpeg)
	}
	q.Push(1, 1, makePacket('A', 8), domain.FrameJpeg)
	expectVideo(t, q, 'A')
	q.Push(1, 1, makePacket('d', 8), domain.FrameJpeg)
	q.Push(1, 2, makePacket('B', 8), domain.FrameJpeg)
	expectVideo(t, q, 'B')
	expectVideo(t, q, 'c')
	expectVideo(t, q, 'd')
	if !q.Empty() {
		t.Fatal("duplicate pending frame")
	}
}

func TestVideoQueueEvictsOldFramesWithinByteAndStreamLimits(t *testing.T) {
	q := domain.NewVideoQueue(24)
	q.Push(1, 1, makePacket('a', 8), domain.FrameJpeg)
	q.Push(1, 2, makePacket('b', 8), domain.FrameJpeg)
	q.Push(2, 1, makePacket('c', 8), domain.FrameJpeg)
	q.Push(1, 1, makePacket('A', 16), domain.FrameJpeg)
	q.Push(2, 1, makePacket('!', 25), domain.FrameJpeg)
	expectVideo(t, q, 'A')
	expectVideo(t, q, 'c')
	if !q.Empty() {
		t.Fatal("byte limit exceeded")
	}

	q.Push(1, 1, makePacket('a', 24), domain.FrameJpeg)
	q.Push(1, 1, makePacket('A', 8), domain.FrameJpeg)
	q.Push(2, 1, makePacket('b', 8), domain.FrameJpeg)
	q.Push(3, 1, makePacket('c', 8), domain.FrameJpeg)
	expectVideo(t, q, 'A')
	q.Push(4, 1, makePacket('d', 24), domain.FrameJpeg)
	expectVideo(t, q, 'd')
	if !q.Empty() {
		t.Fatal("large frame left stale packets")
	}

	many := domain.NewVideoQueue(0)
	for i := 1; i <= 50; i++ {
		many.Push(i, 2, makePacket(byte(i), 8), domain.FrameJpeg)
	}
	for i := 3; i <= 50; i++ {
		expectVideo(t, many, byte(i))
	}
	if !many.Empty() {
		t.Fatal("stream limit exceeded")
	}
}

func TestVideoQueueMaintainsDependenciesAndHandlesCodecChanges(t *testing.T) {
	q := domain.NewVideoQueue(0)
	q.Push(1, 2, makePacket('K', 8), domain.FrameKey)
	q.Push(1, 2, makePacket('a', 8), domain.FrameDelta)
	q.Push(1, 1, makePacket('A', 8), domain.FrameJpeg)
	q.Push(2, 2, makePacket('L', 8), domain.FrameKey)
	q.Push(1, 2, makePacket('b', 8), domain.FrameDelta)
	q.Push(2, 2, makePacket('c', 8), domain.FrameDelta)
	for _, marker := range []byte("KALacb") {
		expectVideo(t, q, marker)
	}
	if !q.Empty() {
		t.Fatal("VP8 stream not drained")
	}

	q.Push(1, 2, makePacket('K', 8), domain.FrameKey)
	for ch := byte('a'); ch <= 'j'; ch++ {
		q.Push(1, 2, makePacket(ch, 8), domain.FrameDelta)
	}
	for ch := byte('c'); ch <= 'j'; ch++ {
		expectVideo(t, q, ch)
	}
	if !q.Empty() {
		t.Fatal("VP8 queue exceeded eight frames")
	}

	q.Push(1, 2, makePacket('a', 8), domain.FrameDelta)
	q.Push(1, 1, makePacket('A', 8), domain.FrameJpeg)
	q.Push(1, 2, makePacket('b', 8), domain.FrameDelta)
	q.Push(1, 2, makePacket('K', 8), domain.FrameKey)
	q.Push(1, 2, makePacket('c', 8), domain.FrameDelta)
	expectVideo(t, q, 'K')
	expectVideo(t, q, 'A')
	expectVideo(t, q, 'c')
	q.Push(1, 2, makePacket('d', 8), domain.FrameDelta)
	q.Push(1, 2, makePacket('J', 8), domain.FrameJpeg)
	expectVideo(t, q, 'J')
	if !q.Empty() {
		t.Fatal("stale VP8 data after JPEG fallback")
	}

	small := domain.NewVideoQueue(24)
	small.Push(1, 2, makePacket('K', 8), domain.FrameKey)
	small.Push(1, 2, makePacket('a', 8), domain.FrameDelta)
	small.Push(2, 2, makePacket('J', 8), domain.FrameJpeg)
	small.Push(1, 2, makePacket('b', 8), domain.FrameDelta)
	expectVideo(t, small, 'a')
	small.Discard(1, 2)
	small.Push(2, 2, makePacket('Z', 24), domain.FrameKey)
	expectVideo(t, small, 'Z')
	if !small.Empty() {
		t.Fatal("VP8 cleanup or budget accounting failed")
	}
}

func TestVideoQueueDiscardIsScopedToSenderAndRecipient(t *testing.T) {
	a := domain.NewVideoQueue(24)
	b := domain.NewVideoQueue(24)
	shared := makePacket('a', 8)
	a.Push(1, 1, shared, domain.FrameJpeg)
	b.Push(1, 1, shared, domain.FrameJpeg)
	a.Push(1, 2, makePacket('b', 8), domain.FrameJpeg)
	a.Push(2, 1, makePacket('c', 8), domain.FrameJpeg)
	a.Discard(1, 2)
	if a.Pop() != shared {
		t.Fatal("camera lost when screen stopped")
	}
	a.Push(2, 2, makePacket('d', 8), domain.FrameJpeg)
	a.Discard(2, 0)
	if !a.Empty() {
		t.Fatal("sender left frames in queue")
	}
	a.Push(3, 2, makePacket('e', 24), domain.FrameJpeg)
	a.Discard(0, 0)
	if !a.Empty() {
		t.Fatal("room switch retained frames")
	}
	if b.Pop() != shared {
		t.Fatal("one slow client affected another")
	}
}

func TestChatQueueAudioLimitsAndUnsubscribePreserveText(t *testing.T) {
	var q domain.ChatQueue
	stereo := func(i int) []byte { return bytes.Repeat([]byte{byte(i)}, 3848) }
	voice := func(i int) []byte { return bytes.Repeat([]byte{byte(i)}, 964) }
	expectFrame := func(data []byte, kind domain.ChatKind) {
		t.Helper()
		if q.Empty() {
			t.Fatal("missing chat or audio frame")
		}
		item := q.Pop()
		if item.Kind != kind || !bytes.Equal(item.Payload.Data, data) {
			t.Fatalf("wrong chat or audio frame: kind=%v", item.Kind)
		}
	}

	q.Push(domain.NewSharedPayload([]byte("start")), domain.ChatText)
	for i := 0; i < 24; i++ {
		q.Push(domain.NewSharedPayload(stereo(i)), domain.ChatScreenAudio)
		q.Push(domain.NewSharedPayload(voice(i)), domain.ChatVoice)
	}
	q.Push(domain.NewSharedPayload(voice(24)), domain.ChatVoice)
	expectFrame([]byte("start"), domain.ChatText)
	for i := 0; i < 24; i++ {
		if i >= 18 {
			expectFrame(stereo(i), domain.ChatScreenAudio)
		}
		if i < 23 {
			expectFrame(voice(i), domain.ChatVoice)
		}
	}
	if !q.Empty() {
		t.Fatal("audio queue limits failed")
	}

	q.Push(domain.NewSharedPayload(stereo(0)), domain.ChatScreenAudio)
	q.Push(domain.NewSharedPayload(voice(0)), domain.ChatVoice)
	q.Push(domain.NewSharedPayload(stereo(1)), domain.ChatScreenAudio)
	q.Push(domain.NewSharedPayload([]byte("users")), domain.ChatText)
	q.DiscardScreenAudio()
	q.DiscardScreenAudio()
	q.Push(domain.NewSharedPayload(stereo(2)), domain.ChatScreenAudio)
	expectFrame(voice(0), domain.ChatVoice)
	expectFrame([]byte("users"), domain.ChatText)
	expectFrame(stereo(2), domain.ChatScreenAudio)
	if !q.Empty() {
		t.Fatal("screen audio retained after unsubscribe")
	}
}

func TestChatQueueOverflowRejectsReliableMessagesUntilSpaceIsReleased(t *testing.T) {
	var q domain.ChatQueue
	for i := 0; i < 256; i++ {
		if !q.Push(domain.NewSharedPayload([]byte(strconv.Itoa(i))), domain.ChatText) {
			t.Fatalf("unexpected overflow at %d", i)
		}
	}
	if q.Push(domain.NewSharedPayload([]byte("overflow")), domain.ChatText) {
		t.Fatal("expected overflow")
	}
	if got := string(q.Pop().Payload.Data); got != "0" {
		t.Fatalf("got %q, want 0", got)
	}
	if !q.Push(domain.NewSharedPayload([]byte("retry")), domain.ChatText) {
		t.Fatal("expected push after pop to succeed")
	}
	for i := 1; i < 256; i++ {
		if got := string(q.Pop().Payload.Data); got != strconv.Itoa(i) {
			t.Fatalf("got %q, want %d", got, i)
		}
	}
	if got := string(q.Pop().Payload.Data); got != "retry" {
		t.Fatalf("got %q, want retry", got)
	}
	if !q.Empty() {
		t.Fatal("expected empty queue")
	}
}

func BenchmarkVideoQueuePushPop(b *testing.B) {
	q := domain.NewVideoQueue(0)
	pkt := makePacket('V', 64*1024)
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		q.Push(1, 2, pkt, domain.FrameDelta)
		q.Push(2, 1, pkt, domain.FrameJpeg)
		_ = q.Pop()
		_ = q.Pop()
	}
}

func BenchmarkFolded(b *testing.B) {
	for i := 0; i < b.N; i++ {
		_, _ = domain.Folded("Привет, мир! Тестовое сообщение 12345 ABCDEF")
	}
}
