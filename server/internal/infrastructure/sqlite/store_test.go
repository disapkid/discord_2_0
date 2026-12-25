package sqlite_test

import (
	"database/sql"
	"path/filepath"
	"reflect"
	"strconv"
	"strings"
	"testing"

	"doscord/server/internal/application"
	"doscord/server/internal/domain"
	"doscord/server/internal/infrastructure/sqlite"
	_ "modernc.org/sqlite"
)

func mustOpen(t *testing.T, path string) *sqlite.Store {
	t.Helper()
	db, err := sqlite.Open(path)
	if err != nil {
		t.Fatalf("open %s: %v", path, err)
	}
	t.Cleanup(func() { _ = db.Close() })
	return db
}

func TestAccountsRolesSessionRevocationAndLimits(t *testing.T) {
	db := mustOpen(t, ":memory:")
	users, err := db.Users()
	if err != nil || len(users) != 0 {
		t.Fatalf("expected empty users, got %v %v", users, err)
	}
	first, err := db.AddUser("ЁЖик-Ya", "hash")
	if err != nil {
		t.Fatal(err)
	}
	uid, hash, err := db.Credentials("ёжиК-YA")
	if err != nil || uid != first || hash != "hash" {
		t.Fatalf("credentials mismatch: %d %q %v", uid, hash, err)
	}
	uid, _, err = db.Credentials("Нет такого")
	if err != nil || uid != 0 {
		t.Fatalf("expected unknown user 0, got %d %v", uid, err)
	}
	users, _ = db.Users()
	if users[0].Role != "owner" || users[0].Banned {
		t.Fatalf("unexpected first user: %+v", users[0])
	}
	if _, err := db.AddUser("ёжиК-ya", "x"); !domain.IsUserError(err) {
		t.Fatal("expected duplicate name UserError")
	}
	if _, err := db.AddUser(" с пробелом", "x"); !domain.IsUserError(err) {
		t.Fatal("expected leading space UserError")
	}
	users, _ = db.Users()
	if len(users) != 1 {
		t.Fatalf("expected 1 user, got %d", len(users))
	}
	next, err := db.AddUser("二 🦊", "x")
	if err != nil {
		t.Fatal(err)
	}
	users, _ = db.Users()
	if users[len(users)-1].Role != "member" {
		t.Fatal("second user should be member")
	}
	if err := db.SetRole(first, "member"); !domain.IsUserError(err) {
		t.Fatal("owner role change must fail")
	}
	if err := db.SetRole(next, "owner"); !domain.IsUserError(err) {
		t.Fatal("promoting to owner must fail")
	}
	if err := db.SetRole(next, "admin"); err != nil {
		t.Fatal(err)
	}
	users, _ = db.Users()
	if users[len(users)-1].Role != "admin" {
		t.Fatal("expected admin role")
	}

	if err := db.SaveSession(next, "second", 9000000000); err != nil {
		t.Fatal(err)
	}
	for i := 0; i < 10; i++ {
		if err := db.SaveSession(first, strconv.Itoa(i), 100); err != nil {
			t.Fatal(err)
		}
	}
	if id, _ := db.LookupSession("1", 99); id != 0 {
		t.Fatal("session 1 should have been evicted by 8-session limit")
	}
	if id, _ := db.LookupSession("2", 99); id != first {
		t.Fatalf("session 2 should belong to first, got %d", id)
	}
	if id, _ := db.LookupSession("9", 100); id != 0 {
		t.Fatal("session 9 should be expired at t=100")
	}
	if id, _ := db.LookupSession("second", 8000000000); id != next {
		t.Fatal("session second should be valid")
	}
	if err := db.RevokeSession("second"); err != nil {
		t.Fatal(err)
	}
	if id, _ := db.LookupSession("second", 99); id != 0 {
		t.Fatal("revoked session should return 0")
	}

	if err := db.SetBanned(first, true); !domain.IsUserError(err) {
		t.Fatal("cannot ban owner")
	}
	if err := db.SetBanned(11111, true); !domain.IsUserError(err) {
		t.Fatal("cannot ban missing user")
	}
	b1, _ := db.IsBanned(first)
	b2, _ := db.IsBanned(next)
	if b1 || b2 {
		t.Fatal("expected unbanned")
	}
	_ = db.SaveSession(next, "mobile", 100)
	_ = db.SaveSession(next, "desktop", 100)
	if err := db.SetBanned(next, true); err != nil {
		t.Fatal(err)
	}
	if b, _ := db.IsBanned(next); !b {
		t.Fatal("expected banned")
	}
	if id, _ := db.LookupSession("mobile", 99); id != 0 {
		t.Fatal("mobile session must be revoked on ban")
	}
	if id, _ := db.LookupSession("desktop", 99); id != 0 {
		t.Fatal("desktop session must be revoked on ban")
	}
	if id, _ := db.LookupSession("9", 99); id != first {
		t.Fatal("other user session must stay valid")
	}
	if err := db.SaveSession(next, "replacement", 100); !domain.IsUserError(err) {
		t.Fatal("banned user cannot save session")
	}
	if err := db.SetRole(next, "member"); !domain.IsUserError(err) {
		t.Fatal("banned user role cannot change")
	}
	if err := db.SetBanned(next, false); err != nil {
		t.Fatal(err)
	}
	users, _ = db.Users()
	if b, _ := db.IsBanned(next); b || users[len(users)-1].Role != "admin" {
		t.Fatal("unbanned user should retain admin role")
	}
	if id, _ := db.LookupSession("desktop", 99); id != 0 {
		t.Fatal("old sessions stay revoked after unban")
	}
	if err := db.SaveSession(next, "new", 100); err != nil {
		t.Fatal(err)
	}
	if id, _ := db.LookupSession("new", 99); id != next {
		t.Fatal("new session after unban failed")
	}

	for i := 2; i < 16; i++ {
		if _, err := db.AddUser(strconv.Itoa(i), "x"); err != nil {
			t.Fatal(err)
		}
	}
	if _, err := db.AddUser("too many", "x"); !domain.IsUserError(err) {
		t.Fatal("17th user must fail")
	}
	chans, _ := db.Channels()
	if len(chans) != 3 {
		t.Fatalf("expected 3 seeded channels, got %d", len(chans))
	}
	if _, err := db.AddChannel("ОбЩиЙ"); !domain.IsUserError(err) {
		t.Fatal("duplicate channel must fail")
	}
	if _, err := db.OpenDM(first, next); err != nil {
		t.Fatal(err)
	}
	for i := 3; i < 24; i++ {
		if _, err := db.AddChannel(strconv.Itoa(i)); err != nil {
			t.Fatal(err)
		}
	}
	if _, err := db.AddChannel("too many"); !domain.IsUserError(err) {
		t.Fatal("25th public channel must fail")
	}
	forFirst, _ := db.ChannelsFor(first)
	if len(forFirst) != 25 {
		t.Fatalf("expected 25 channels (24 public + 1 DM), got %d", len(forFirst))
	}
}

func TestHistoryRepliesReactionsAndSearch(t *testing.T) {
	db := mustOpen(t, ":memory:")
	a, _ := db.AddUser("Аня", "x")
	b, _ := db.AddUser("Боря", "x")
	c, _ := db.AddUser("Саша", "x")
	ch, err := db.AddChannel("Лето ☀️")
	if err != nil {
		t.Fatal(err)
	}
	room := ch.ID
	if dm, _ := db.IsDM(room); dm {
		t.Fatal("expected public channel")
	}
	if r0, _ := db.CanRead(0, room); r0 {
		t.Fatal("uid 0 must not read")
	}
	if ra, _ := db.CanRead(a, room); !ra {
		t.Fatal("a must read room")
	}
	if h, _ := db.History(room, 0); len(h) != 0 {
		t.Fatal("expected empty history")
	}
	if _, err := db.Post(a, room, " \n　", "id", 0, nil); !domain.IsUserError(err) {
		t.Fatal("whitespace message must fail")
	}
	if _, err := db.Post(a, room, strings.Repeat("a", 2001), "id", 0, nil); !domain.IsUserError(err) {
		t.Fatal("overlong message must fail")
	}
	if _, err := db.Post(a, room, "text", "", 0, nil); !domain.IsUserError(err) {
		t.Fatal("empty nonce must fail")
	}
	if _, err := db.Post(a, 12345, "text", "id", 0, nil); !domain.IsUserError(err) {
		t.Fatal("missing channel must fail")
	}

	body := "100%_Ёж, Игра\nTea's on me!"
	original, err := db.Post(a, room, body, "id", 0, nil)
	if err != nil {
		t.Fatal(err)
	}
	id := original.ID
	if original.Time <= 1000000000000 || original.File != nil {
		t.Fatalf("unexpected original message: %+v", original)
	}
	retry, err := db.Post(a, room, body, "id", 0, nil)
	if err != nil || !reflect.DeepEqual(retry, original) {
		t.Fatalf("idempotent retry mismatch: %+v vs %+v (%v)", retry, original, err)
	}
	if chans, _ := db.Channels(); chans[len(chans)-1].Last != id {
		t.Fatal("channel last mismatch")
	}
	found, err := db.Search(b, room, "ёЖ, игра\nTEA")
	if err != nil || len(found) != 1 || !reflect.DeepEqual(found[0], original) {
		t.Fatalf("case-insensitive search failed: %+v %v", found, err)
	}
	if found, _ := db.Search(b, room, "%_"); len(found) != 1 {
		t.Fatal("literal %_ search failed")
	}
	if found, _ := db.Search(b, room, "%ж"); len(found) != 0 {
		t.Fatal("% must not act as wildcard")
	}
	if _, err := db.Post(b, 1, "reply", "id", id, nil); !domain.IsUserError(err) {
		t.Fatal("cross-channel reply must fail")
	}
	resp, err := db.Post(b, room, "reply", "id", id, nil)
	if err != nil || resp.Reply != id {
		t.Fatalf("reply failed: %+v %v", resp, err)
	}
	m, _ := db.React(b, id, "🦊")
	if !reflect.DeepEqual(m.Reactions["🦊"], []int{b}) {
		t.Fatal("reaction b failed")
	}
	m, _ = db.React(a, id, "🦊")
	if !reflect.DeepEqual(m.Reactions["🦊"], []int{a, b}) {
		t.Fatal("reaction a+b failed")
	}
	m, _ = db.React(b, id, "🦊")
	if !reflect.DeepEqual(m.Reactions["🦊"], []int{a}) {
		t.Fatal("unreact b failed")
	}
	m, _ = db.React(a, id, "🦊")
	if len(m.Reactions) != 0 {
		t.Fatal("unreact a failed")
	}

	if _, err := db.Edit(b, id, "edit"); !domain.IsUserError(err) {
		t.Fatal("other user edit must fail")
	}
	if _, err := db.Erase(b, id); !domain.IsUserError(err) {
		t.Fatal("member erase of other user must fail")
	}
	if _, err := db.Edit(a, id, ""); !domain.IsUserError(err) {
		t.Fatal("empty edit without file must fail")
	}
	edited, err := db.Edit(a, id, "edit")
	if err != nil || !edited.Edited {
		t.Fatal("edit failed")
	}
	if found, _ := db.Search(a, room, "Ёж"); len(found) != 0 {
		t.Fatal("old body still matched search")
	}
	if pinned, _ := db.Pin(id); !pinned.Pinned {
		t.Fatal("pin failed")
	}
	if pins, _ := db.Pins(room); len(pins) != 1 || pins[0].Body != "edit" {
		t.Fatal("pins mismatch")
	}
	if unpinned, _ := db.Pin(id); unpinned.Pinned {
		t.Fatal("unpin failed")
	}
	if pins, _ := db.Pins(room); len(pins) != 0 {
		t.Fatal("expected no pins")
	}
	_, _ = db.Pin(id)
	_ = db.SetRole(c, "admin")
	erased, err := db.Erase(c, id)
	if err != nil || erased.Channel != room {
		t.Fatal("admin erase failed")
	}
	if pins, _ := db.Pins(room); len(pins) != 0 {
		t.Fatal("erased message still pinned")
	}
	if _, err := db.Pin(id); !domain.IsUserError(err) {
		t.Fatal("pinning erased message must fail")
	}
	if _, err := db.React(b, id, "👍"); !domain.IsUserError(err) {
		t.Fatal("reacting to erased message must fail")
	}
	if _, err := db.Post(a, room, body, "id", 0, nil); !domain.IsUserError(err) {
		t.Fatal("retrying deleted nonce must fail")
	}
	if _, err := db.Post(a, room, body, "new", id, nil); !domain.IsUserError(err) {
		t.Fatal("replying to erased message must fail")
	}
	_, _ = db.Erase(a, resp.ID)
	if chans, _ := db.Channels(); chans[len(chans)-1].Last != 0 {
		t.Fatal("expected last=0 after erasing all messages")
	}

	for i := 0; i < 55; i++ {
		msg, err := db.Post(a, room, "Сообщение "+strconv.Itoa(i), "n"+strconv.Itoa(i), 0, nil)
		if err != nil {
			t.Fatal(err)
		}
		if i == 5 {
			_, _ = db.React(a, msg.ID, "👍")
			_, _ = db.React(b, msg.ID, "👍")
		}
	}
	page, err := db.History(room, 0)
	if err != nil || len(page) != 50 || page[0].Body != "Сообщение 5" || page[49].Body != "Сообщение 54" {
		t.Fatalf("pagination failed: len=%d", len(page))
	}
	if len(page[0].Reactions["👍"]) != 2 {
		t.Fatal("reactions lost at page boundary")
	}
	if found, _ := db.Search(b, room, "ОБЩЕН"); !reflect.DeepEqual(found, page) {
		t.Fatal("search page mismatch")
	}
	older, _ := db.History(room, page[0].ID)
	if len(older) != 5 || older[0].Body != "Сообщение 0" || older[4].Body != "Сообщение 4" {
		t.Fatal("older page mismatch")
	}
}

func TestPrivateChannelsAndFiles(t *testing.T) {
	db := mustOpen(t, ":memory:")
	owner, _ := db.AddUser("Owner", "x")
	b, _ := db.AddUser("Боря", "x")
	c, _ := db.AddUser("Саша", "x")
	_ = db.SetRole(c, "admin")
	if _, err := db.OpenDM(b, b); !domain.IsUserError(err) {
		t.Fatal("self DM must fail")
	}
	if _, err := db.OpenDM(b, 12345); !domain.IsUserError(err) {
		t.Fatal("missing peer DM must fail")
	}
	dm, err := db.OpenDM(b, c)
	if err != nil || dm.Peer != c || dm.Name != "Саша" {
		t.Fatalf("openDM failed: %+v %v", dm, err)
	}
	ch := dm.ID
	if dm2, _ := db.OpenDM(c, b); dm2.ID != ch {
		t.Fatal("reverse DM should reuse channel")
	}
	if ok, _ := db.CanRead(owner, ch); ok {
		t.Fatal("owner must not read other DM")
	}
	if err := db.RenameChannel(ch, "Публичный"); !domain.IsUserError(err) {
		t.Fatal("DM rename must fail")
	}
	if _, err := db.DeleteChannel(ch); !domain.IsUserError(err) {
		t.Fatal("DM delete must fail")
	}

	file := &application.FileInfo{Name: "фото.png", Type: "image/png", Size: 123, ID: "abc"}
	posted, err := db.Post(b, ch, "", "n", 0, file)
	if err != nil {
		t.Fatal(err)
	}
	if retry, _ := db.Post(b, ch, "", "n", 0, file); retry.ID != posted.ID {
		t.Fatal("file post retry mismatch")
	}
	if _, err := db.Post(b, ch, "", "other", 0, file); !domain.IsUserError(err) {
		t.Fatal("duplicate file_id must fail")
	}
	if h, _ := db.History(ch, 0); !reflect.DeepEqual(h[0].File, file) {
		t.Fatalf("file roundtrip mismatch: %+v", h[0].File)
	}
	hb, _ := db.HasFile(b, "abc")
	hc, _ := db.HasFile(c, "abc")
	ho, _ := db.HasFile(owner, "abc")
	if !hb || !hc || ho {
		t.Fatal("hasFile permissions wrong")
	}
	if _, err := db.Erase(c, posted.ID); !domain.IsUserError(err) {
		t.Fatal("admin cannot erase other user's DM message")
	}
	_, _ = db.Edit(b, posted.ID, "caption")
	if cleared, err := db.Edit(b, posted.ID, ""); err != nil || !reflect.DeepEqual(cleared.File, file) {
		t.Fatalf("empty edit with file failed: %v", err)
	}
	if erased, err := db.Erase(b, posted.ID); err != nil || !reflect.DeepEqual(erased.File, file) {
		t.Fatalf("erase file message failed: %v", err)
	}
	if hb, _ := db.HasFile(b, "abc"); hb {
		t.Fatal("erased file still accessible")
	}
}

func TestChannelLifecycle(t *testing.T) {
	db := mustOpen(t, ":memory:")
	rooms, _ := db.VoiceRooms()
	want := []application.VoiceRoom{{ID: -1, Name: "Гостиная"}, {ID: -2, Name: "В игре"}}
	if !reflect.DeepEqual(rooms, want) {
		t.Fatalf("initial voice rooms mismatch: %+v", rooms)
	}
	if _, err := db.AddVoiceRoom("ГОСТИНАЯ"); !domain.IsUserError(err) {
		t.Fatal("duplicate voice room must fail")
	}
	if _, err := db.AddVoiceRoom("  "); !domain.IsUserError(err) {
		t.Fatal("blank voice room must fail")
	}
	if err := db.RenameChannel(-1, "в иГРе"); !domain.IsUserError(err) {
		t.Fatal("duplicate voice rename must fail")
	}
	if err := db.RenameChannel(1, "ИГРЫ"); !domain.IsUserError(err) {
		t.Fatal("duplicate text rename must fail")
	}
	for _, id := range []int{0, 123, -123} {
		if err := db.RenameChannel(id, "Тест"); !domain.IsUserError(err) {
			t.Fatalf("rename %d should fail", id)
		}
		if _, err := db.DeleteChannel(id); !domain.IsUserError(err) {
			t.Fatalf("delete %d should fail", id)
		}
	}
	if err := db.RenameChannel(1, "Общий"); err != nil {
		t.Fatal(err)
	}
	if err := db.RenameChannel(-1, "Чайная"); err != nil {
		t.Fatal(err)
	}
	for i := 3; i <= 24; i++ {
		r, err := db.AddVoiceRoom("Комната " + strconv.Itoa(i))
		if err != nil || r.ID != -i {
			t.Fatalf("voice room %d failed: %+v %v", i, r, err)
		}
	}
	if _, err := db.AddVoiceRoom("Лишняя"); !domain.IsUserError(err) {
		t.Fatal("25th voice room must fail")
	}
	if files, err := db.DeleteChannel(-24); err != nil || len(files) != 0 {
		t.Fatal("delete voice room failed")
	}
	if r, err := db.AddVoiceRoom("Ещё одна"); err != nil || r.ID != -25 {
		t.Fatalf("expected id -25 after delete, got %+v %v", r, err)
	}
}

func execRawSQL(t *testing.T, path, script string) {
	t.Helper()
	raw, err := sql.Open("sqlite", path)
	if err != nil {
		t.Fatal(err)
	}
	defer raw.Close()
	if _, err := raw.Exec(script); err != nil {
		t.Fatal(err)
	}
}

func TestMigrationRollbackAndRestart(t *testing.T) {
	path := filepath.Join(t.TempDir(), "store.db")
	// Relevant 1.1.0 tables, plain primary keys and an existing conversation.
	execRawSQL(t, path, `
		CREATE TABLE users(id INTEGER PRIMARY KEY, name TEXT, name_key TEXT UNIQUE,
		                   password_hash TEXT, role TEXT);
		INSERT INTO users VALUES (1,'Антон','антон','hash','owner'), (2,'Боря','боря','b','member');
		CREATE TABLE channels(id INTEGER PRIMARY KEY, name TEXT, name_key TEXT UNIQUE,
		                      first_user INTEGER, second_user INTEGER, UNIQUE(first_user,second_user));
		INSERT INTO channels VALUES (1,'общий','общий',NULL,NULL),(2,'игры','игры',NULL,NULL),
		                            (3,'музыка','музыка',NULL,NULL),(6,NULL,NULL,1,2);
		CREATE TABLE messages(id INTEGER PRIMARY KEY, user_id INTEGER REFERENCES users(id),
		                      channel_id INTEGER REFERENCES channels(id), body TEXT, created_ms INTEGER,
		                      edited INTEGER DEFAULT 0, nonce TEXT, reply INTEGER REFERENCES messages(id),
		                      pinned INTEGER DEFAULT 0, file_id TEXT UNIQUE, file_json TEXT,
		                      UNIQUE(user_id, nonce));
		INSERT INTO messages(id,user_id,channel_id,body,created_ms,nonce)
		    VALUES(42,1,1,'Привет',100,'id'),(43,2,6,'Личное',101,'dm');
	`)

	var channelID, latest int
	{
		db, err := sqlite.Open(path)
		if err != nil {
			t.Fatal(err)
		}
		users, _ := db.Users()
		rooms, _ := db.VoiceRooms()
		chans, _ := db.Channels()
		if len(users) != 2 || len(rooms) != 2 || len(chans) != 3 {
			t.Fatalf("migration counts wrong: u=%d r=%d c=%d", len(users), len(rooms), len(chans))
		}
		_ = db.SaveSession(1, "test", 100)
		_ = db.SaveSession(2, "blocked", 100)
		_, _ = db.DeleteChannel(-1)
		_ = db.RenameChannel(-2, "Кино")
		_ = db.RenameChannel(1, "Лобби")
		_, _ = db.DeleteChannel(2)
		_, _ = db.DeleteChannel(3)
		if _, err := db.DeleteChannel(1); !domain.IsUserError(err) {
			t.Fatal("cannot delete last public channel (DM does not count)")
		}
		ch, err := db.AddChannel("Временный")
		if err != nil || ch.ID <= 6 {
			t.Fatalf("sequence channel ID failed: %+v %v", ch, err)
		}
		channelID = ch.ID
		first, err := db.Post(1, channelID, "", "a", 0, &application.FileInfo{ID: "photo"})
		if err != nil || first.ID <= 43 {
			t.Fatalf("sequence message ID failed: %+v %v", first, err)
		}
		_, _ = db.React(2, first.ID, "👍")
		second, err := db.Post(2, channelID, "ответ", "b", first.ID, &application.FileInfo{ID: "sound"})
		if err != nil {
			t.Fatal(err)
		}
		latest = second.ID
		_, _ = db.Pin(latest)
		history, _ := db.History(channelID, 0)

		execRawSQL(t, path, "CREATE TRIGGER fail_delete BEFORE DELETE ON channels BEGIN SELECT RAISE(ABORT,'test'); END;")
		_, delErr := db.DeleteChannel(channelID)
		if delErr == nil || !strings.HasPrefix(delErr.Error(), "SQLite:") {
			t.Fatalf("expected SQLite rollback error, got %v", delErr)
		}
		afterFail, _ := db.History(channelID, 0)
		if !reflect.DeepEqual(afterFail, history) {
			t.Fatal("transaction did not roll back cleanly")
		}
		execRawSQL(t, path, "DROP TRIGGER fail_delete;")

		files, err := db.DeleteChannel(channelID)
		if err != nil || !reflect.DeepEqual(files, []string{"photo", "sound"}) {
			t.Fatalf("delete channel files mismatch: %v %v", files, err)
		}
		if _, err := db.History(channelID, 0); !domain.IsUserError(err) {
			t.Fatal("deleted channel history should fail")
		}
		_ = db.SetBanned(2, true)
		_ = db.Close()
	}

	{
		db, err := sqlite.Open(path)
		if err != nil {
			t.Fatal(err)
		}
		if id, _ := db.LookupSession("test", 99); id != 1 {
			t.Fatal("session lost on restart")
		}
		if _, h, _ := db.Credentials("антон"); h != "hash" {
			t.Fatal("credentials lost on restart")
		}
		if chans, _ := db.Channels(); len(chans) != 1 || chans[0].Name != "Лобби" {
			t.Fatal("channels lost on restart")
		}
		if b, _ := db.IsBanned(2); !b {
			t.Fatal("ban lost on restart")
		}
		_ = db.SetBanned(2, false)
		if rooms, _ := db.VoiceRooms(); !reflect.DeepEqual(rooms, []application.VoiceRoom{{ID: -2, Name: "Кино"}}) {
			t.Fatal("voice rooms mismatch after restart")
		}
		_, _ = db.DeleteChannel(-2)
		c, _ := db.AddUser("Маша", "m")
		dm, _ := db.OpenDM(1, c)
		if dm.ID <= channelID {
			t.Fatal("DM ID reused deleted channel ID")
		}
		ch, _ := db.AddChannel("игры")
		if ch.ID <= dm.ID {
			t.Fatal("channel ID did not advance")
		}
		msg, _ := db.Post(1, 1, "Новый", "second", 0, nil)
		if msg.ID <= latest {
			t.Fatal("message ID did not advance")
		}
		_ = db.Close()
	}

	{
		db, err := sqlite.Open(path)
		if err != nil {
			t.Fatal(err)
		}
		if rooms, _ := db.VoiceRooms(); len(rooms) != 0 {
			t.Fatal("deleted voice rooms resurrected on restart")
		}
		if r, err := db.AddVoiceRoom("В игре"); err != nil || r.ID != -3 {
			t.Fatalf("expected voice room -3, got %+v %v", r, err)
		}
		_ = db.Close()
	}
}

func BenchmarkStoreLookupAndCanRead(b *testing.B) {
	db, err := sqlite.Open(":memory:")
	if err != nil {
		b.Fatal(err)
	}
	defer db.Close()
	uid, _ := db.AddUser("Бенч", "hash")
	_ = db.SaveSession(uid, "sess-digest", 9999999999)
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		_, _ = db.LookupSession("sess-digest", 1000)
		_, _ = db.CanRead(uid, 1)
	}
}
