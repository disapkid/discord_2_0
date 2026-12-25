package identity_test

import (
	"strings"
	"testing"

	"doscord/server/internal/infrastructure/identity"
)

func TestIdentityHelpersAndPBKDF2Format(t *testing.T) {
	tok1, err := identity.Token()
	if err != nil {
		t.Fatal(err)
	}
	tok2, err := identity.Token()
	if err != nil {
		t.Fatal(err)
	}
	if len(tok1) != 64 || tok1 == tok2 {
		t.Fatalf("unexpected tokens: %q vs %q", tok1, tok2)
	}
	// Known SHA-256 vector for "abc".
	if got := identity.Digest("abc"); got != "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" {
		t.Fatalf("unexpected sha256 digest: %s", got)
	}
	if !identity.Equal(tok1, tok1) || identity.Equal(tok1, tok2) {
		t.Fatal("constant time equality failed")
	}

	salt := strings.Repeat("a", 64)
	h1, err := identity.PasswordHash("secret-pass", salt)
	if err != nil {
		t.Fatal(err)
	}
	h2, err := identity.PasswordHash("secret-pass", salt)
	if err != nil {
		t.Fatal(err)
	}
	if h1 != h2 {
		t.Fatal("PBKDF2 not deterministic")
	}
	parts := strings.Split(h1, "$")
	if len(parts) != 2 || parts[0] != salt || len(parts[1]) != 64 {
		t.Fatalf("unexpected password hash format: %q", h1)
	}
}
