package application

import (
	"time"

	"doscord/server/internal/domain"
)

func (h *Hub) registrationClosed() (bool, error) {
	if !h.closed {
		return false, nil
	}
	users, err := h.db.Users()
	if err != nil {
		return false, err
	}
	return len(users) > 0, nil
}

// Authenticate registers a new account or logs in an existing one, running PBKDF2 outside Hub.mu.
func (h *Hub) Authenticate(cmd CommandObject, create bool) (Session, error) {
	user, err := cmd.Text("name")
	if err != nil {
		return Session{}, err
	}
	password, err := cmd.Text("password")
	if err != nil {
		return Session{}, err
	}
	var cmdInvite string
	if create {
		cmdInvite, err = cmd.Text("invite")
		if err != nil {
			return Session{}, err
		}
	}
	if err := domain.ValidateCredentials(user, password); err != nil {
		return Session{}, err
	}

	var credUID int
	var credHash string
	h.mu.Lock()
	if create {
		closed, err := h.registrationClosed()
		if err != nil {
			h.mu.Unlock()
			return Session{}, err
		}
		if closed {
			h.mu.Unlock()
			return Session{}, NewRequestError(ReasonForbidden, "Регистрация на сервере закрыта.")
		}
	}
	if !h.auth.Allow(40, 60*time.Second, time.Now()) {
		h.mu.Unlock()
		return Session{}, NewRequestError(ReasonRateLimited, "Лимит входов. Повторите через минуту.")
	}
	if create && !h.id.Equal(h.invite, cmdInvite) {
		h.mu.Unlock()
		return Session{}, NewRequestError(ReasonForbidden, "Неверный код приглашения.")
	}
	if !create {
		credUID, credHash, err = h.db.Credentials(user)
		if err != nil {
			h.mu.Unlock()
			return Session{}, err
		}
	}
	h.mu.Unlock()

	// Password derivation runs intentionally outside Hub.mu.
	var salt string
	if credUID != 0 && len(credHash) >= 64 {
		salt = credHash[:64]
	} else {
		salt, err = h.id.Token()
		if err != nil {
			return Session{}, err
		}
	}
	hash, err := h.id.PasswordHash(password, salt)
	if err != nil {
		return Session{}, err
	}
	if !create && (credUID == 0 || !h.id.Equal(hash, credHash)) {
		return Session{}, NewRequestError(ReasonUnauthorized, "Неверное имя или пароль.")
	}
	token, err := h.id.Token()
	if err != nil {
		return Session{}, err
	}

	h.mu.Lock()
	defer h.mu.Unlock()

	// Another registration could have created the owner during PBKDF2.
	if create {
		closed, err := h.registrationClosed()
		if err != nil {
			return Session{}, err
		}
		if closed {
			return Session{}, NewRequestError(ReasonForbidden, "Регистрация на сервере закрыта.")
		}
	}
	// A ban may have been issued while verifying the password outside the lock.
	if !create {
		banned, err := h.db.IsBanned(credUID)
		if err != nil {
			return Session{}, err
		}
		if banned {
			return Session{}, NewRequestError(ReasonForbidden, "Вход на сервер заблокирован.")
		}
	}
	var uid int
	if create {
		uid, err = h.db.AddUser(user, hash)
		if err != nil {
			return Session{}, err
		}
	} else {
		uid = credUID
	}
	if err := h.db.SaveSession(uid, h.id.Digest(token), h.now()+SessionLifetime); err != nil {
		return Session{}, err
	}
	if create {
		h.usersChanged(nil)
	}
	return Session{User: uid, Token: token}, nil
}

// CurrentUser resolves a session digest to a user ID (or 0 if invalid/expired/banned).
func (h *Hub) CurrentUser(sid string) (int, error) {
	h.mu.Lock()
	defer h.mu.Unlock()
	return h.db.LookupSession(sid, h.now())
}

// Invitation returns the server invite code to an admin/owner when registration is open.
func (h *Hub) Invitation(sid string) (string, error) {
	h.mu.Lock()
	defer h.mu.Unlock()

	uid, err := h.db.LookupSession(sid, h.now())
	if err != nil {
		return "", err
	}
	if uid == 0 {
		return "", NewRequestError(ReasonForbidden, "Приглашения доступны только администраторам.")
	}
	r, err := h.role(uid)
	if err != nil {
		return "", err
	}
	if r == "member" {
		return "", NewRequestError(ReasonForbidden, "Приглашения доступны только администраторам.")
	}
	closed, err := h.registrationClosed()
	if err != nil {
		return "", err
	}
	if closed {
		return "", NewRequestError(ReasonForbidden, "Регистрация на сервере закрыта.")
	}
	return h.invite, nil
}

// Logout revokes the session and disconnects every active chat and video socket using it.
func (h *Hub) Logout(sid string) error {
	h.mu.Lock()
	defer h.mu.Unlock()

	if err := h.db.RevokeSession(sid); err != nil {
		return err
	}
	changed := false
	for p := range h.peers {
		if p.SessionID == sid {
			h.disconnectPeer(p)
			changed = true
		}
	}
	if changed {
		h.usersChanged(nil)
	}
	return nil
}

// CanDownload reports whether the session owner may download attachment id.
func (h *Hub) CanDownload(sid, id string) (bool, error) {
	h.mu.Lock()
	defer h.mu.Unlock()

	uid, err := h.db.LookupSession(sid, h.now())
	if err != nil || uid == 0 {
		return false, err
	}
	return h.db.HasFile(uid, id)
}

// Upload saves an attachment outside Hub.mu, revalidates session & channel, and posts the message.
func (h *Hub) Upload(sid string, ch, reply int, body, nonce, filename string, content []byte) (int, error) {
	fileID, err := h.id.Token()
	if err != nil {
		return 0, err
	}

	h.mu.Lock()
	uid, err := h.db.LookupSession(sid, h.now())
	if err != nil {
		h.mu.Unlock()
		return 0, err
	}
	if err := h.check(uid, ch); err != nil {
		h.mu.Unlock()
		return 0, err
	}
	if !h.uploads.Allow(40, 60*time.Second, time.Now()) {
		h.mu.Unlock()
		return 0, NewRequestError(ReasonRateLimited, "Подождите минуту и попробуйте снова.")
	}
	h.mu.Unlock()

	info := FileInfo{
		ID:   fileID,
		Name: filename,
		Size: int64(len(content)),
		Type: "application/octet-stream",
	}

	committed := false
	defer func() {
		if !committed {
			h.files.Remove(fileID)
		}
	}()

	// Disk writes can be slow; keep Hub.mu released during file I/O.
	if err := h.files.Save(fileID, content); err != nil {
		return 0, err
	}

	h.mu.Lock()
	defer h.mu.Unlock()

	uid, err = h.db.LookupSession(sid, h.now())
	if err != nil {
		return 0, err
	}
	if uid == 0 {
		return 0, domain.NewUserError("Сессия истекла.")
	}
	item, err := h.db.Post(uid, ch, body, nonce, reply, &info)
	if err != nil {
		return 0, err
	}
	committed = item.File != nil && *item.File == info
	h.message(item)
	return item.ID, nil
}
