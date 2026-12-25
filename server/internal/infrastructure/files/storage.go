package files

import (
	"fmt"
	"os"
	"path/filepath"

	"doscord/server/internal/domain"
)

// FileStorage stores binary message attachments on disk under a dedicated directory.
type FileStorage struct {
	directory string
}

// NewFileStorage creates the storage directory if needed.
func NewFileStorage(directory string) (*FileStorage, error) {
	if err := os.MkdirAll(directory, 0o700); err != nil {
		return nil, fmt.Errorf("create attachment directory: %w", err)
	}
	return &FileStorage{directory: directory}, nil
}

// PathFor validates id (64 lowercase hex chars) and returns its filesystem path, or "" if invalid.
func (s *FileStorage) PathFor(id string) string {
	if len(id) != 64 {
		return ""
	}
	for i := 0; i < len(id); i++ {
		c := id[i]
		if !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')) {
			return ""
		}
	}
	return filepath.Join(s.directory, id)
}

// Save writes attachment bytes to disk.
func (s *FileStorage) Save(id string, data []byte) error {
	path := s.PathFor(id)
	if path == "" {
		return domain.NewUserError("Не удалось сохранить файл.")
	}
	if err := os.WriteFile(path, data, 0o600); err != nil {
		return domain.NewUserError("Не удалось сохранить файл.")
	}
	return nil
}

// Remove deletes an attachment file, logging unexpected errors.
func (s *FileStorage) Remove(id string) {
	path := s.PathFor(id)
	if path == "" {
		return
	}
	if err := os.Remove(path); err != nil && !os.IsNotExist(err) {
		fmt.Fprintf(os.Stderr, "Attachment removal failed: %v\n", err)
	}
}
