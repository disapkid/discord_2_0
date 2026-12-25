package identity

import (
	"crypto/pbkdf2"
	"crypto/rand"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/hex"
	"fmt"
)

const (
	pbkdf2Iterations = 600000
	pbkdf2KeyLen     = 32
)

// Token returns 32 cryptographically random bytes encoded as 64 lowercase hex characters.
func Token() (string, error) {
	var data [32]byte
	if _, err := rand.Read(data[:]); err != nil {
		return "", fmt.Errorf("rand failed: %w", err)
	}
	return hex.EncodeToString(data[:]), nil
}

// MustToken returns Token() or panics if the OS random source fails.
func MustToken() string {
	t, err := Token()
	if err != nil {
		panic(err)
	}
	return t
}

// Digest returns the lowercase hex SHA-256 hash of value.
func Digest(value string) string {
	sum := sha256.Sum256([]byte(value))
	return hex.EncodeToString(sum[:])
}

// Equal compares two strings in constant time when their lengths match.
func Equal(a, b string) bool {
	return subtle.ConstantTimeCompare([]byte(a), []byte(b)) == 1
}

// PasswordHash computes salt + "$" + hex(PBKDF2-HMAC-SHA256(password, salt, 600000, 32)).
// Format is byte-for-byte compatible with the C++/OpenSSL server database.
func PasswordHash(password, salt string) (string, error) {
	derived, err := pbkdf2.Key(sha256.New, password, []byte(salt), pbkdf2Iterations, pbkdf2KeyLen)
	if err != nil {
		return "", fmt.Errorf("pbkdf2 failed: %w", err)
	}
	return salt + "$" + hex.EncodeToString(derived), nil
}
