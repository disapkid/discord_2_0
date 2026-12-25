package domain

import (
	"errors"
	"strings"
	"unicode/utf8"
)

// UserError represents a validation or domain rule violation safe to display to users.
type UserError struct {
	Msg string
}

func (e *UserError) Error() string {
	return e.Msg
}

func NewUserError(msg string) *UserError {
	return &UserError{Msg: msg}
}

func IsUserError(err error) bool {
	var ue *UserError
	return errors.As(err, &ue)
}

func isSpace(c rune) bool {
	return c <= 0x20 || c == 0xa0 || c == 0x1680 ||
		(c >= 0x2000 && c <= 0x200d) ||
		c == 0x2028 || c == 0x2029 || c == 0x202f ||
		c == 0x205f || c == 0x2060 || c == 0x3000 || c == 0xfeff
}

// ValidUTF8 reports whether text is strictly valid UTF-8.
func ValidUTF8(text string) bool {
	return utf8.ValidString(text)
}

func validate(s string, name bool) error {
	count := 0
	visible := false
	maxLen := 2000
	if name {
		maxLen = 24
	}
	for pos := 0; pos < len(s); {
		r, size := utf8.DecodeRuneInString(s[pos:])
		if r == utf8.RuneError && size == 1 {
			return NewUserError("Некорректный текст UTF-8")
		}
		pos += size
		count++
		if count > maxLen {
			if name {
				return NewUserError("В имени может быть до 24 символов")
			}
			return NewUserError("В сообщении может быть до 2000 символов")
		}
		lineBreak := r == '\n' || r == '\r' || r == '\t'
		if (r < 32 && (name || !lineBreak)) ||
			(r >= 0x7f && r <= 0x9f) ||
			(r >= 0x202a && r <= 0x202e) ||
			(r >= 0x2066 && r <= 0x2069) ||
			(name && (r == 0x061c || r == 0x200b || r == 0x200e || r == 0x200f ||
				r == 0x2028 || r == 0x2029 || r == 0x2060 || r == 0xfeff)) {
			return NewUserError("В тексте есть недопустимые символы")
		}
		if !isSpace(r) {
			visible = true
		} else if name && (count == 1 || pos == len(s)) {
			return NewUserError("Уберите пробелы по краям имени")
		}
	}
	if !visible {
		if name {
			return NewUserError("Введите имя")
		}
		return NewUserError("Введите сообщение")
	}
	return nil
}

// ValidateText validates a chat message or search query.
func ValidateText(text string) error {
	return validate(text, false)
}

// Folded lowers ASCII A-Z and Cyrillic А-Я, Ё using the exact mapping shared by names and SQLite search.
func Folded(text string) (string, error) {
	needsCopy := false
	for pos := 0; pos < len(text); {
		r, size := utf8.DecodeRuneInString(text[pos:])
		if r == utf8.RuneError && size == 1 {
			return "", NewUserError("Некорректный текст UTF-8")
		}
		if (r >= 'A' && r <= 'Z') || (r >= 0x410 && r <= 0x42f) || r == 0x401 {
			needsCopy = true
		}
		pos += size
	}
	if !needsCopy {
		return text, nil
	}
	buf := make([]byte, len(text))
	copy(buf, text)
	for pos := 0; pos < len(buf); {
		r, size := utf8.DecodeRune(buf[pos:])
		if r >= 'A' && r <= 'Z' {
			buf[pos] = byte(r + 32)
		} else if (r >= 0x410 && r <= 0x42f) || r == 0x401 {
			lower := r + 32
			if r == 0x401 {
				lower = 0x451
			}
			buf[pos] = byte(0xc0 | (lower >> 6))
			buf[pos+1] = byte(0x80 | (lower & 63))
		}
		pos += size
	}
	return string(buf), nil
}

// NameKey validates a user or channel name and returns its case-folded lookup key.
func NameKey(name string) (string, error) {
	if err := validate(name, true); err != nil {
		return "", err
	}
	return Folded(name)
}

// ValidateCredentials checks username length and password UTF-8 code-point count and byte limit.
func ValidateCredentials(user, password string) error {
	starters := 0
	for i := 0; i < len(password); i++ {
		if (password[i] & 0xc0) != 0x80 {
			starters++
		}
	}
	if len(user) == 0 || len(user) > 96 || len(password) > 256 || starters < 8 {
		return NewUserError("Введите имя и пароль от 8 символов (до 256 байт).")
	}
	return nil
}

// ValidateNonce checks message deduplication nonce constraints.
func ValidateNonce(nonce string) error {
	if len(nonce) == 0 || len(nonce) > 128 || strings.IndexByte(nonce, 0) >= 0 {
		return NewUserError("Некорректный идентификатор сообщения")
	}
	return nil
}

// ValidateReaction validates that emoji is in the allowed reaction set.
func ValidateReaction(emoji string) error {
	switch emoji {
	case "👍", "❤️", "😂", "🔥", "🎉", "👀", "😢", "👎", "🚀", "✅":
		return nil
	default:
		return NewUserError("Неизвестная реакция.")
	}
}

// ValidateRole checks assignable roles (admin or member).
func ValidateRole(role string) error {
	if role != "admin" && role != "member" {
		return NewUserError("Недопустимая роль")
	}
	return nil
}

// CanManageChannels reports whether role may create, rename, or delete channels.
func CanManageChannels(role string) bool {
	return role == "admin" || role == "owner"
}

// CanBan reports whether actor with role may ban or unban target with targetRole.
func CanBan(actor int, role string, target int, targetRole string) bool {
	return actor != target && targetRole != "owner" &&
		(role == "owner" || (role == "admin" && targetRole == "member"))
}
