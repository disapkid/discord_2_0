package application_test

import (
	"errors"
	"maps"
	"testing"
	"time"

	"doscord/server/internal/application"
	"doscord/server/internal/domain"
	"doscord/server/internal/infrastructure/identity"
	"doscord/server/internal/infrastructure/sqlite"
)

type testIdentity struct{}

func (testIdentity) Token() (string, error) { return identity.Token() }
func (testIdentity) Digest(v string) string { return identity.Digest(v) }
func (testIdentity) Equal(a, b string) bool { return identity.Equal(a, b) }
func (testIdentity) PasswordHash(p, s string) (string, error) {
	return identity.PasswordHash(p, s)
}

type testFiles struct {
	files      map[string]string
	afterWrite func() error
	writes     int
}

func (f *testFiles) Save(id string, data []byte) error {
	f.writes++
	f.files[id] = string(data)
	if f.afterWrite != nil {
		return f.afterWrite()
	}
	return nil
}

func (f *testFiles) Remove(id string) {
	delete(f.files, id)
}

type attachmentFixture struct {
	db        *sqlite.Store
	storage   *testFiles
	hub       *application.Hub
	owner     int
	sender    int
	recipient int
	channel   int
	sid       string
}

func newAttachmentFixture(t *testing.T) *attachmentFixture {
	t.Helper()
	db, err := sqlite.Open(":memory:")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { _ = db.Close() })
	storage := &testFiles{files: make(map[string]string)}
	hub := application.NewHub(db, storage, testIdentity{}, "Тест", identity.MustToken(), false, nil)
	owner, _ := db.AddUser("Иван", "unused")
	sender, _ := db.AddUser("Анна", "unused")
	recipient, _ := db.AddUser("Елена", "unused")
	dm, err := db.OpenDM(sender, recipient)
	if err != nil {
		t.Fatal(err)
	}
	f := &attachmentFixture{
		db:        db,
		storage:   storage,
		hub:       hub,
		owner:     owner,
		sender:    sender,
		recipient: recipient,
		channel:   dm.ID,
	}
	f.sid = f.session(sender)
	return f
}

func (f *attachmentFixture) session(user int) string {
	id := identity.Digest(identity.MustToken())
	_ = f.db.SaveSession(user, id, time.Now().Unix()+application.SessionLifetime)
	return id
}

func (f *attachmentFixture) upload() (int, error) {
	return f.hub.Upload(f.sid, f.channel, 0, "фото", "first", "test.bin", []byte("data"))
}

func TestOnlyParticipantsMayReadPrivateFiles(t *testing.T) {
	f := newAttachmentFixture(t)
	outsider := f.session(f.owner)
	if _, err := f.hub.Upload(outsider, f.channel, 0, "", "other", "x", []byte("file")); !domain.IsUserError(err) {
		t.Fatalf("expected UserError, got %v", err)
	}
	if f.storage.writes != 0 {
		t.Fatal("outsider upload must fail before touching storage")
	}
	if _, err := f.upload(); err != nil {
		t.Fatal(err)
	}
	if len(f.storage.files) != 1 {
		t.Fatalf("expected 1 stored file, got %d", len(f.storage.files))
	}
	var id string
	for k := range f.storage.files {
		id = k
	}
	if ok, _ := f.hub.CanDownload(f.sid, id); !ok {
		t.Fatal("sender must download")
	}
	if ok, _ := f.hub.CanDownload(f.session(f.recipient), id); !ok {
		t.Fatal("recipient must download")
	}
	if ok, _ := f.hub.CanDownload(outsider, id); ok {
		t.Fatal("outsider must not download")
	}
	_ = f.hub.Logout(f.sid)
	if ok, _ := f.hub.CanDownload(f.sid, id); ok {
		t.Fatal("logged-out sender must not download")
	}
}

func TestRetryKeepsOnlyOriginalFileAndMessage(t *testing.T) {
	f := newAttachmentFixture(t)
	original, err := f.upload()
	if err != nil {
		t.Fatal(err)
	}
	before := maps.Clone(f.storage.files)
	retried, err := f.upload()
	if err != nil || retried != original {
		t.Fatalf("retry mismatch: %d vs %d (%v)", retried, original, err)
	}
	if !maps.Equal(f.storage.files, before) {
		t.Fatalf("duplicate file not cleaned up: %v vs %v", f.storage.files, before)
	}
	if h, _ := f.db.History(f.channel, 0); len(h) != 1 {
		t.Fatal("expected 1 message")
	}
}

func TestSignOutDuringWriteRollsBackUpload(t *testing.T) {
	f := newAttachmentFixture(t)
	f.storage.afterWrite = func() error {
		return f.hub.Logout(f.sid)
	}
	if _, err := f.upload(); !domain.IsUserError(err) {
		t.Fatalf("expected UserError after sign-out, got %v", err)
	}
	if f.storage.writes != 1 || len(f.storage.files) != 0 {
		t.Fatalf("orphan file left after sign-out: writes=%d files=%d", f.storage.writes, len(f.storage.files))
	}
	if h, _ := f.db.History(f.channel, 0); len(h) != 0 {
		t.Fatal("expected empty history")
	}
}

func TestInterruptedWriteRemovesPartialFileAndAllowsRetry(t *testing.T) {
	f := newAttachmentFixture(t)
	writeErr := errors.New("write failed")
	f.storage.afterWrite = func() error { return writeErr }
	if _, err := f.upload(); !errors.Is(err, writeErr) {
		t.Fatalf("expected write error, got %v", err)
	}
	if len(f.storage.files) != 0 {
		t.Fatal("partial file not removed")
	}
	if h, _ := f.db.History(f.channel, 0); len(h) != 0 {
		t.Fatal("expected empty history")
	}
	f.storage.afterWrite = nil
	id, err := f.upload()
	if err != nil || id <= 0 || len(f.storage.files) != 1 {
		t.Fatalf("retry failed: id=%d err=%v files=%d", id, err, len(f.storage.files))
	}
}

func TestInvalidReplyDoesNotLeaveAnOrphan(t *testing.T) {
	f := newAttachmentFixture(t)
	if _, err := f.hub.Upload(f.sid, f.channel, 42, "", "other", "x", []byte("file")); !domain.IsUserError(err) {
		t.Fatalf("expected UserError, got %v", err)
	}
	if f.storage.writes != 1 || len(f.storage.files) != 0 {
		t.Fatal("orphan file left on invalid reply")
	}
	if h, _ := f.db.History(f.channel, 0); len(h) != 0 {
		t.Fatal("expected empty history")
	}
}

func TestParseJSONRejectsInvalidUTF8AndExcessiveDepth(t *testing.T) {
	if _, err := application.ParseJSON([]byte("{\"type\":\"post\",\"body\":\"bad\xff\"}")); !errors.Is(err, application.ErrBadJSON) {
		t.Fatalf("expected ErrBadJSON for invalid UTF-8, got %v", err)
	}
	// Depth 4 is allowed; depth 5 must be rejected.
	if _, err := application.ParseJSON([]byte(`{"a":{"b":{"c":{"d":1}}}}`)); err != nil {
		t.Fatalf("depth 4 should be accepted, got %v", err)
	}
	if _, err := application.ParseJSON([]byte(`{"a":{"b":{"c":{"d":{"e":1}}}}}`)); !domain.IsUserError(err) {
		t.Fatalf("depth 5 should be rejected with UserError, got %v", err)
	}
}

