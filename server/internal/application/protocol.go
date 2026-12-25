package application

import (
	"bytes"
	"encoding/json"
	"errors"
	"io"
	"strconv"
	"unicode/utf8"

	"doscord/server/internal/domain"
)

// ErrBadJSON marks malformed JSON syntax or unexpected JSON field types (mapped to 400 / "Некорректная команда.").
var ErrBadJSON = errors.New("invalid json")

// CommandObject represents a parsed top-level JSON command object with exact json.Number tokens.
type CommandObject map[string]any

// ParseJSON enforces the 16 KiB size limit, valid UTF-8, nesting depth <= 4 (matching nlohmann/json), and strict object syntax.
func ParseJSON(raw []byte) (CommandObject, error) {
	if len(raw) > 16384 {
		return nil, domain.NewUserError("Слишком большой запрос.")
	}
	if !utf8.Valid(raw) {
		return nil, ErrBadJSON
	}
	if err := checkJSONDepth(raw, 4); err != nil {
		return nil, err
	}
	dec := json.NewDecoder(bytes.NewReader(raw))
	dec.UseNumber()
	var obj CommandObject
	if err := dec.Decode(&obj); err != nil {
		return nil, ErrBadJSON
	}
	if obj == nil {
		return nil, ErrBadJSON
	}
	// Reject trailing garbage after root JSON object.
	var extra any
	if err := dec.Decode(&extra); err != io.EOF {
		return nil, ErrBadJSON
	}
	return obj, nil
}

func checkJSONDepth(raw []byte, maxDepth int) error {
	dec := json.NewDecoder(bytes.NewReader(raw))
	depth := 0
	for {
		tok, err := dec.Token()
		if err == io.EOF {
			return nil
		}
		if err != nil {
			return ErrBadJSON
		}
		if delim, ok := tok.(json.Delim); ok {
			switch delim {
			case '{', '[':
				depth++
				if depth > maxDepth {
					return domain.NewUserError("Неверная структура запроса.")
				}
			case '}', ']':
				depth--
			}
		} else if depth > maxDepth {
			return domain.NewUserError("Неверная структура запроса.")
		}
	}
}

func parseStrictInt(v any) (int, bool) {
	num, ok := v.(json.Number)
	if !ok {
		return 0, false
	}
	s := num.String()
	if len(s) == 0 {
		return 0, false
	}
	start := 0
	if s[0] == '-' {
		if len(s) == 1 {
			return 0, false
		}
		start = 1
	}
	for i := start; i < len(s); i++ {
		if s[i] < '0' || s[i] > '9' {
			return 0, false
		}
	}
	n, err := strconv.ParseInt(s, 10, 64)
	if err != nil || n < -2147483647 || n > 2147483647 {
		return 0, false
	}
	return int(n), true
}

// Number reads an optional strict integer field in [-2147483647, 2147483647], returning fallback if absent.
func (o CommandObject) Number(key string, fallback int) (int, error) {
	v, ok := o[key]
	if !ok {
		return fallback, nil
	}
	n, valid := parseStrictInt(v)
	if !valid {
		return 0, domain.NewUserError("Неверный номер.")
	}
	return n, nil
}

// Text reads an optional string field, returning ErrBadJSON if present with a non-string type.
func (o CommandObject) Text(key string) (string, error) {
	v, ok := o[key]
	if !ok {
		return "", nil
	}
	s, ok := v.(string)
	if !ok {
		return "", ErrBadJSON
	}
	return s, nil
}

// RequireBool reads a required boolean field, returning ErrBadJSON if absent or non-boolean.
func (o CommandObject) RequireBool(key string) (bool, error) {
	v, ok := o[key]
	if !ok {
		return false, ErrBadJSON
	}
	b, ok := v.(bool)
	if !ok {
		return false, ErrBadJSON
	}
	return b, nil
}

// BoolOr reads an optional boolean field, returning ErrBadJSON if present with a non-boolean type.
func (o CommandObject) BoolOr(key string, fallback bool) (bool, error) {
	v, ok := o[key]
	if !ok {
		return fallback, nil
	}
	b, ok := v.(bool)
	if !ok {
		return false, ErrBadJSON
	}
	return b, nil
}
