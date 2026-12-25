package sqlite

import (
	"context"
	"database/sql"
	"database/sql/driver"
	"encoding/json"
	"errors"
	"fmt"
	"time"

	"doscord/server/internal/application"
	"doscord/server/internal/domain"
	"modernc.org/sqlite"
)

func init() {
	sqlite.MustRegisterDeterministicScalarFunction("krug_lower", 1,
		func(_ *sqlite.FunctionContext, args []driver.Value) (driver.Value, error) {
			if args[0] == nil {
				return nil, nil
			}
			var text string
			switch v := args[0].(type) {
			case string:
				text = v
			case []byte:
				text = string(v)
			default:
				text = fmt.Sprint(v)
			}
			return domain.Folded(text)
		},
	)
}

// Store implements application.Store backed by SQLite with cached prepared statements.
type Store struct {
	db   *sql.DB
	conn *sql.Conn

	// Cached prepared statements on the dedicated serialized connection.
	stmtUsers           *sql.Stmt
	stmtUserByNameKey   *sql.Stmt
	stmtUsersLimit      *sql.Stmt
	stmtInsertUser      *sql.Stmt
	stmtSetRole         *sql.Stmt
	stmtSetBanned       *sql.Stmt
	stmtIsBanned        *sql.Stmt
	stmtCredentials     *sql.Stmt
	stmtSaveSession     *sql.Stmt
	stmtLookupSession   *sql.Stmt
	stmtRevokeSession   *sql.Stmt
	stmtChannelsFor     *sql.Stmt
	stmtChannelByKey    *sql.Stmt
	stmtChannelsLimit   *sql.Stmt
	stmtInsertChannel   *sql.Stmt
	stmtVoiceRooms      *sql.Stmt
	stmtVoiceByKey      *sql.Stmt
	stmtVoiceLimit      *sql.Stmt
	stmtInsertVoice     *sql.Stmt
	stmtRequireChannel  *sql.Stmt
	stmtCanRead         *sql.Stmt
	stmtIsDM            *sql.Stmt
	stmtChannelOf       *sql.Stmt
	stmtHasFile         *sql.Stmt
	stmtMsgByID         *sql.Stmt
	stmtHistory         *sql.Stmt
	stmtHistoryBefore   *sql.Stmt
	stmtSearch          *sql.Stmt
	stmtPins            *sql.Stmt
	stmtPinToggle       *sql.Stmt
	stmtExistingNonce   *sql.Stmt
	stmtFileExists      *sql.Stmt
	stmtReplyExists     *sql.Stmt
	stmtInsertMessage   *sql.Stmt
	stmtMsgHasFile      *sql.Stmt
	stmtEditMessage     *sql.Stmt
	stmtIsAdminOrOwner  *sql.Stmt
	stmtEraseMessage    *sql.Stmt
	stmtDeleteReaction  *sql.Stmt
	stmtInsertReaction  *sql.Stmt
	stmtOpenDMCheck     *sql.Stmt
	stmtInsertDM        *sql.Stmt
	stmtDeleteVoiceRoom *sql.Stmt
}

func wrapSQLiteErr(err error) error {
	if err == nil {
		return nil
	}
	return fmt.Errorf("SQLite: %w", err)
}

// Open initializes the SQLite database, applies migrations and seeds defaults.
func Open(path string) (*Store, error) {
	ctx := context.Background()
	db, err := sql.Open("sqlite", path)
	if err != nil {
		return nil, wrapSQLiteErr(err)
	}
	db.SetMaxOpenConns(1)
	db.SetMaxIdleConns(1)
	db.SetConnMaxLifetime(0)

	conn, err := db.Conn(ctx)
	if err != nil {
		_ = db.Close()
		return nil, wrapSQLiteErr(err)
	}

	s := &Store{db: db, conn: conn}
	if err := s.migrate(ctx); err != nil {
		_ = s.Close()
		return nil, err
	}
	if err := s.prepareAll(ctx); err != nil {
		_ = s.Close()
		return nil, err
	}
	return s, nil
}

func (s *Store) migrate(ctx context.Context) error {
	pragmas := []string{
		"PRAGMA busy_timeout = 3000",
		"PRAGMA foreign_keys = ON",
		"PRAGMA journal_mode = WAL",
		"PRAGMA synchronous = FULL",
		"PRAGMA temp_store = MEMORY",
		"PRAGMA cache_size = -8000",
	}
	for _, p := range pragmas {
		if _, err := s.conn.ExecContext(ctx, p); err != nil {
			return wrapSQLiteErr(err)
		}
	}

	if _, err := s.conn.ExecContext(ctx, "BEGIN IMMEDIATE"); err != nil {
		return wrapSQLiteErr(err)
	}
	rollback := true
	defer func() {
		if rollback {
			_, _ = s.conn.ExecContext(ctx, "ROLLBACK")
		}
	}()

	const schemaPart1 = `
		CREATE TABLE IF NOT EXISTS users (
			id INTEGER PRIMARY KEY,
			name TEXT NOT NULL, name_key TEXT NOT NULL UNIQUE,
			password_hash TEXT NOT NULL,
			role TEXT NOT NULL CHECK(role IN ('owner','admin','member'))
		);
		CREATE TABLE IF NOT EXISTS sessions (
			digest TEXT PRIMARY KEY NOT NULL,
			user_id INTEGER NOT NULL REFERENCES users(id),
			expires INTEGER NOT NULL
		);
		CREATE TRIGGER IF NOT EXISTS limit_sessions AFTER INSERT ON sessions BEGIN
			DELETE FROM sessions WHERE rowid IN (
				SELECT rowid FROM sessions WHERE user_id = NEW.user_id
				ORDER BY rowid DESC LIMIT -1 OFFSET 8
			);
		END;
		CREATE TABLE IF NOT EXISTS channels (
			id INTEGER PRIMARY KEY,
			name TEXT, name_key TEXT UNIQUE,
			first_user INTEGER REFERENCES users(id),
			second_user INTEGER REFERENCES users(id),
			UNIQUE(first_user, second_user),
			CHECK ((first_user IS NULL AND second_user IS NULL AND
					name IS NOT NULL AND name_key IS NOT NULL)
				OR (first_user IS NOT NULL AND second_user IS NOT NULL AND
					first_user < second_user AND name IS NULL AND name_key IS NULL))
		);
		CREATE TABLE IF NOT EXISTS voice_rooms (
			id INTEGER PRIMARY KEY AUTOINCREMENT CHECK(id BETWEEN 1 AND 2147483647),
			name TEXT NOT NULL, name_key TEXT NOT NULL UNIQUE
		);
		CREATE TABLE IF NOT EXISTS messages (
			id INTEGER PRIMARY KEY,
			user_id INTEGER NOT NULL REFERENCES users(id),
			channel_id INTEGER NOT NULL REFERENCES channels(id),
			body TEXT,
			created_ms INTEGER NOT NULL,
			edited INTEGER NOT NULL DEFAULT 0,
			nonce TEXT NOT NULL,
			reply INTEGER REFERENCES messages(id),
			pinned INTEGER NOT NULL DEFAULT 0,
			file_id TEXT UNIQUE,
			file_json TEXT,
			UNIQUE(user_id, nonce)
		);
		CREATE INDEX IF NOT EXISTS channel_history ON messages(channel_id, id)
			WHERE body IS NOT NULL;
		CREATE INDEX IF NOT EXISTS message_replies ON messages(reply)
			WHERE reply IS NOT NULL;
		CREATE TABLE IF NOT EXISTS reactions (
			message_id INTEGER NOT NULL REFERENCES messages(id),
			emoji TEXT NOT NULL,
			user_id INTEGER NOT NULL REFERENCES users(id),
			PRIMARY KEY(message_id, emoji, user_id)
		) WITHOUT ROWID;
		CREATE TRIGGER IF NOT EXISTS clear_reactions AFTER UPDATE OF body ON messages
		  WHEN NEW.body IS NULL BEGIN
			DELETE FROM reactions WHERE message_id=NEW.id;
		END;
	`
	if _, err := s.conn.ExecContext(ctx, schemaPart1); err != nil {
		return wrapSQLiteErr(err)
	}

	var dummy int
	err := s.conn.QueryRowContext(ctx, "SELECT 1 FROM pragma_table_info('users') WHERE name='banned'").Scan(&dummy)
	if errors.Is(err, sql.ErrNoRows) {
		if _, err := s.conn.ExecContext(ctx, "ALTER TABLE users ADD COLUMN banned INTEGER NOT NULL DEFAULT 0 CHECK(banned IN (0,1))"); err != nil {
			return wrapSQLiteErr(err)
		}
	} else if err != nil {
		return wrapSQLiteErr(err)
	}

	const schemaPart2 = `
		CREATE TABLE IF NOT EXISTS sequences (
			singleton INTEGER PRIMARY KEY CHECK(singleton=1),
			channel INTEGER NOT NULL CHECK(channel BETWEEN 0 AND 2147483647),
			message INTEGER NOT NULL CHECK(message BETWEEN 0 AND 2147483647)
		);
		CREATE TRIGGER IF NOT EXISTS advance_channel AFTER INSERT ON channels BEGIN
			UPDATE sequences SET channel=MAX(channel,NEW.id);
		END;
		CREATE TRIGGER IF NOT EXISTS advance_message AFTER INSERT ON messages BEGIN
			UPDATE sequences SET message=MAX(message,NEW.id);
		END;
		CREATE TRIGGER IF NOT EXISTS revoke_on_ban AFTER UPDATE OF banned ON users
		  WHEN NEW.banned=1 BEGIN
			DELETE FROM sessions WHERE user_id=NEW.id;
		END;
	`
	if _, err := s.conn.ExecContext(ctx, schemaPart2); err != nil {
		return wrapSQLiteErr(err)
	}

	res, err := s.conn.ExecContext(ctx, `
		INSERT OR IGNORE INTO sequences VALUES (
			1, COALESCE((SELECT MAX(id) FROM channels),0), COALESCE((SELECT MAX(id) FROM messages),0)
		)
	`)
	if err != nil {
		return wrapSQLiteErr(err)
	}
	affected, err := res.RowsAffected()
	if err != nil {
		return wrapSQLiteErr(err)
	}
	if affected > 0 {
		const seed = `
			INSERT OR IGNORE INTO channels(name, name_key)
				VALUES ('общий','общий'), ('игры','игры'), ('музыка','музыка');
			INSERT INTO voice_rooms(name, name_key)
				VALUES ('Гостиная','гостиная'), ('В игре','в игре');
		`
		if _, err := s.conn.ExecContext(ctx, seed); err != nil {
			return wrapSQLiteErr(err)
		}
	}

	if _, err := s.conn.ExecContext(ctx, "COMMIT"); err != nil {
		return wrapSQLiteErr(err)
	}
	rollback = false
	return nil
}

const messagesSelectPrefix = `
	SELECT m.id, m.user_id, m.channel_id, m.body, m.created_ms, m.edited,
	       m.nonce, m.reply, r.emoji, r.user_id, m.pinned, m.file_json
	FROM (SELECT * FROM messages WHERE body IS NOT NULL AND `

const messagesSelectSuffix = `
	      ORDER BY id DESC LIMIT 50) m
	LEFT JOIN reactions r ON r.message_id=m.id
	ORDER BY m.id, r.emoji, r.user_id
`

func (s *Store) prepareAll(ctx context.Context) error {
	stmts := []struct {
		target **sql.Stmt
		query  string
	}{
		{&s.stmtUsers, "SELECT id, name, role, banned FROM users ORDER BY id"},
		{&s.stmtUserByNameKey, "SELECT 1 FROM users WHERE name_key=?"},
		{&s.stmtUsersLimit, "SELECT 1 FROM users LIMIT 1 OFFSET 15"},
		{&s.stmtInsertUser, `
			INSERT INTO users(name, name_key, password_hash, role)
			VALUES(?,?,?,CASE WHEN EXISTS (SELECT 1 FROM users) THEN 'member' ELSE 'owner' END)`},
		{&s.stmtSetRole, "UPDATE users SET role=? WHERE id=? AND role<>'owner' AND banned=0"},
		{&s.stmtSetBanned, "UPDATE users SET banned=? WHERE id=? AND role<>'owner'"},
		{&s.stmtIsBanned, "SELECT 1 FROM users WHERE id=? AND banned=1"},
		{&s.stmtCredentials, "SELECT id, password_hash FROM users WHERE name_key=?"},
		{&s.stmtSaveSession, "INSERT INTO sessions(user_id, digest, expires) SELECT id,?,? FROM users WHERE id=? AND banned=0"},
		{&s.stmtLookupSession, "SELECT user_id FROM sessions JOIN users ON users.id=user_id WHERE digest=? AND expires>? AND banned=0"},
		{&s.stmtRevokeSession, "DELETE FROM sessions WHERE digest=?"},
		{&s.stmtChannelsFor, `
			SELECT c.id, COALESCE(c.name, peer.name),
			       (SELECT MAX(id) FROM messages WHERE channel_id=c.id AND body IS NOT NULL),
			       peer.id
			FROM channels c
			LEFT JOIN users peer ON peer.id = CASE WHEN c.first_user=?1 THEN c.second_user
			                                       ELSE c.first_user END
			WHERE c.first_user IS NULL OR ?1 IN (c.first_user, c.second_user)
			ORDER BY c.id`},
		{&s.stmtChannelByKey, "SELECT 1 FROM channels WHERE name_key=?"},
		{&s.stmtChannelsLimit, "SELECT 1 FROM channels WHERE first_user IS NULL LIMIT 1 OFFSET 23"},
		{&s.stmtInsertChannel, "INSERT INTO channels(id,name,name_key) SELECT channel+1,?,? FROM sequences"},
		{&s.stmtVoiceRooms, "SELECT -id,name FROM voice_rooms ORDER BY voice_rooms.id"},
		{&s.stmtVoiceByKey, "SELECT 1 FROM voice_rooms WHERE name_key=?"},
		{&s.stmtVoiceLimit, "SELECT 1 FROM voice_rooms LIMIT 1 OFFSET 23"},
		{&s.stmtInsertVoice, "INSERT INTO voice_rooms(name,name_key) VALUES(?,?)"},
		{&s.stmtRequireChannel, "SELECT 1 FROM channels WHERE id=?"},
		{&s.stmtCanRead, `
			SELECT 1 FROM channels WHERE id=?1 AND EXISTS(SELECT 1 FROM users WHERE id=?2 AND banned=0)
				AND (first_user IS NULL OR ?2 IN (first_user, second_user))`},
		{&s.stmtIsDM, "SELECT first_user FROM channels WHERE id=?"},
		{&s.stmtChannelOf, "SELECT channel_id FROM messages WHERE id=? AND body IS NOT NULL"},
		{&s.stmtHasFile, "SELECT channel_id FROM messages WHERE file_id=? AND body IS NOT NULL"},
		{&s.stmtMsgByID, messagesSelectPrefix + "id=?" + messagesSelectSuffix},
		{&s.stmtHistory, messagesSelectPrefix + "channel_id=?" + messagesSelectSuffix},
		{&s.stmtHistoryBefore, messagesSelectPrefix + "channel_id=? AND id<?" + messagesSelectSuffix},
		{&s.stmtSearch, messagesSelectPrefix + "channel_id=? AND instr(krug_lower(body),?)>0" + messagesSelectSuffix},
		{&s.stmtPins, messagesSelectPrefix + "channel_id=? AND pinned=1" + messagesSelectSuffix},
		{&s.stmtPinToggle, "UPDATE messages SET pinned=1-pinned WHERE id=? AND body IS NOT NULL"},
		{&s.stmtExistingNonce, "SELECT id, channel_id FROM messages WHERE user_id=? AND nonce=?"},
		{&s.stmtFileExists, "SELECT 1 FROM messages WHERE file_id=?"},
		{&s.stmtReplyExists, "SELECT 1 FROM messages WHERE id=? AND channel_id=? AND body IS NOT NULL"},
		{&s.stmtInsertMessage, `
			INSERT INTO messages(id, user_id, channel_id, body, nonce, reply, created_ms, file_id, file_json)
			SELECT message+1,?,?,?,?,NULLIF(?,0),?,NULLIF(?,''),NULLIF(?,'') FROM sequences`},
		{&s.stmtMsgHasFile, "SELECT 1 FROM messages WHERE id=? AND file_id IS NOT NULL"},
		{&s.stmtEditMessage, "UPDATE messages SET body=?, edited=1 WHERE id=? AND user_id=? AND body IS NOT NULL"},
		{&s.stmtIsAdminOrOwner, "SELECT 1 FROM users WHERE id=? AND role IN ('admin','owner')"},
		{&s.stmtEraseMessage, "UPDATE messages SET body=NULL, reply=NULL, pinned=0, file_id=NULL, file_json=NULL WHERE id=?"},
		{&s.stmtDeleteReaction, "DELETE FROM reactions WHERE message_id=? AND emoji=? AND user_id=?"},
		{&s.stmtInsertReaction, "INSERT INTO reactions(message_id, emoji, user_id) VALUES(?,?,?)"},
		{&s.stmtOpenDMCheck, "SELECT 1 FROM users WHERE id IN (?,?) LIMIT 1 OFFSET 1"},
		{&s.stmtInsertDM, "INSERT OR IGNORE INTO channels(id,first_user,second_user) SELECT channel+1,?,? FROM sequences"},
		{&s.stmtDeleteVoiceRoom, "DELETE FROM voice_rooms WHERE id=-?"},
	}
	for _, item := range stmts {
		stmt, err := s.conn.PrepareContext(ctx, item.query)
		if err != nil {
			return wrapSQLiteErr(err)
		}
		*item.target = stmt
	}
	return nil
}

// Close releases all prepared statements, the dedicated connection, and the database handle.
func (s *Store) Close() error {
	stmts := []*sql.Stmt{
		s.stmtUsers, s.stmtUserByNameKey, s.stmtUsersLimit, s.stmtInsertUser,
		s.stmtSetRole, s.stmtSetBanned, s.stmtIsBanned, s.stmtCredentials,
		s.stmtSaveSession, s.stmtLookupSession, s.stmtRevokeSession,
		s.stmtChannelsFor, s.stmtChannelByKey, s.stmtChannelsLimit, s.stmtInsertChannel,
		s.stmtVoiceRooms, s.stmtVoiceByKey, s.stmtVoiceLimit, s.stmtInsertVoice,
		s.stmtRequireChannel, s.stmtCanRead, s.stmtIsDM, s.stmtChannelOf, s.stmtHasFile,
		s.stmtMsgByID, s.stmtHistory, s.stmtHistoryBefore, s.stmtSearch, s.stmtPins,
		s.stmtPinToggle, s.stmtExistingNonce, s.stmtFileExists, s.stmtReplyExists,
		s.stmtInsertMessage, s.stmtMsgHasFile, s.stmtEditMessage, s.stmtIsAdminOrOwner,
		s.stmtEraseMessage, s.stmtDeleteReaction, s.stmtInsertReaction,
		s.stmtOpenDMCheck, s.stmtInsertDM, s.stmtDeleteVoiceRoom,
	}
	for _, st := range stmts {
		if st != nil {
			_ = st.Close()
		}
	}
	if s.conn != nil {
		_ = s.conn.Close()
	}
	if s.db != nil {
		return s.db.Close()
	}
	return nil
}

func existsRow(stmt *sql.Stmt, args ...any) (bool, error) {
	var dummy int
	err := stmt.QueryRow(args...).Scan(&dummy)
	if errors.Is(err, sql.ErrNoRows) {
		return false, nil
	}
	if err != nil {
		return false, wrapSQLiteErr(err)
	}
	return true, nil
}

func (s *Store) requireChannel(channel int) error {
	ok, err := existsRow(s.stmtRequireChannel, channel)
	if err != nil {
		return err
	}
	if !ok {
		return domain.NewUserError("Канал не найден")
	}
	return nil
}

func scanMessages(stmt *sql.Stmt, args ...any) ([]application.Message, error) {
	rows, err := stmt.Query(args...)
	if err != nil {
		return nil, wrapSQLiteErr(err)
	}
	defer rows.Close()

	list := make([]application.Message, 0)
	for rows.Next() {
		var (
			id, userID, channelID, edited, pinned int
			createdMS                             int64
			body, nonce                           string
			reply, reactUser                      sql.NullInt64
			reactEmoji, fileJSON                  sql.NullString
		)
		if err := rows.Scan(
			&id, &userID, &channelID, &body, &createdMS, &edited,
			&nonce, &reply, &reactEmoji, &reactUser, &pinned, &fileJSON,
		); err != nil {
			return nil, wrapSQLiteErr(err)
		}
		if len(list) == 0 || list[len(list)-1].ID != id {
			var fileInfo *application.FileInfo
			if fileJSON.Valid && fileJSON.String != "" {
				var fi application.FileInfo
				if err := json.Unmarshal([]byte(fileJSON.String), &fi); err != nil {
					return nil, err
				}
				fileInfo = &fi
			}
			replyID := 0
			if reply.Valid {
				replyID = int(reply.Int64)
			}
			list = append(list, application.Message{
				ID:        id,
				User:      userID,
				Channel:   channelID,
				Body:      body,
				Time:      createdMS,
				Edited:    edited != 0,
				Nonce:     nonce,
				Reply:     replyID,
				Reactions: make(map[string][]int),
				Pinned:    pinned != 0,
				File:      fileInfo,
			})
		}
		if reactUser.Valid && reactUser.Int64 != 0 {
			last := &list[len(list)-1]
			last.Reactions[reactEmoji.String] = append(last.Reactions[reactEmoji.String], int(reactUser.Int64))
		}
	}
	if err := rows.Err(); err != nil {
		return nil, wrapSQLiteErr(err)
	}
	return list, nil
}

func (s *Store) Users() ([]application.UserRecord, error) {
	rows, err := s.stmtUsers.Query()
	if err != nil {
		return nil, wrapSQLiteErr(err)
	}
	defer rows.Close()
	result := make([]application.UserRecord, 0)
	for rows.Next() {
		var u application.UserRecord
		var banned int
		if err := rows.Scan(&u.ID, &u.Name, &u.Role, &banned); err != nil {
			return nil, wrapSQLiteErr(err)
		}
		u.Banned = banned != 0
		result = append(result, u)
	}
	if err := rows.Err(); err != nil {
		return nil, wrapSQLiteErr(err)
	}
	return result, nil
}

func (s *Store) AddUser(name, hash string) (int, error) {
	key, err := domain.NameKey(name)
	if err != nil {
		return 0, err
	}
	dup, err := existsRow(s.stmtUserByNameKey, key)
	if err != nil {
		return 0, err
	}
	if dup {
		return 0, domain.NewUserError("Это имя уже занято")
	}
	full, err := existsRow(s.stmtUsersLimit)
	if err != nil {
		return 0, err
	}
	if full {
		return 0, domain.NewUserError("На сервере уже 16 участников")
	}
	res, err := s.stmtInsertUser.Exec(name, key, hash)
	if err != nil {
		return 0, wrapSQLiteErr(err)
	}
	id, err := res.LastInsertId()
	if err != nil {
		return 0, wrapSQLiteErr(err)
	}
	return int(id), nil
}

func (s *Store) SetRole(user int, role string) error {
	if err := domain.ValidateRole(role); err != nil {
		return err
	}
	res, err := s.stmtSetRole.Exec(role, user)
	if err != nil {
		return wrapSQLiteErr(err)
	}
	changed, err := res.RowsAffected()
	if err != nil {
		return wrapSQLiteErr(err)
	}
	if changed == 0 {
		return domain.NewUserError("Изменить роль этого участника нельзя")
	}
	return nil
}

func (s *Store) SetBanned(user int, banned bool) error {
	flag := 0
	if banned {
		flag = 1
	}
	res, err := s.stmtSetBanned.Exec(flag, user)
	if err != nil {
		return wrapSQLiteErr(err)
	}
	changed, err := res.RowsAffected()
	if err != nil {
		return wrapSQLiteErr(err)
	}
	if changed == 0 {
		return domain.NewUserError("Изменить блокировку этого участника нельзя")
	}
	return nil
}

func (s *Store) IsBanned(user int) (bool, error) {
	return existsRow(s.stmtIsBanned, user)
}

func (s *Store) Credentials(name string) (int, string, error) {
	key, err := domain.NameKey(name)
	if err != nil {
		return 0, "", err
	}
	var id int
	var hash string
	err = s.stmtCredentials.QueryRow(key).Scan(&id, &hash)
	if errors.Is(err, sql.ErrNoRows) {
		return 0, "", nil
	}
	if err != nil {
		return 0, "", wrapSQLiteErr(err)
	}
	return id, hash, nil
}

func (s *Store) SaveSession(user int, digest string, expires int64) error {
	res, err := s.stmtSaveSession.Exec(digest, expires, user)
	if err != nil {
		return wrapSQLiteErr(err)
	}
	changed, err := res.RowsAffected()
	if err != nil {
		return wrapSQLiteErr(err)
	}
	if changed == 0 {
		return domain.NewUserError("Доступ к серверу заблокирован")
	}
	return nil
}

func (s *Store) LookupSession(digest string, now int64) (int, error) {
	var uid int
	err := s.stmtLookupSession.QueryRow(digest, now).Scan(&uid)
	if errors.Is(err, sql.ErrNoRows) {
		return 0, nil
	}
	if err != nil {
		return 0, wrapSQLiteErr(err)
	}
	return uid, nil
}

func (s *Store) RevokeSession(digest string) error {
	_, err := s.stmtRevokeSession.Exec(digest)
	return wrapSQLiteErr(err)
}

func (s *Store) Channels() ([]application.Channel, error) {
	return s.ChannelsFor(0)
}

func (s *Store) ChannelsFor(user int) ([]application.Channel, error) {
	rows, err := s.stmtChannelsFor.Query(user)
	if err != nil {
		return nil, wrapSQLiteErr(err)
	}
	defer rows.Close()
	result := make([]application.Channel, 0)
	for rows.Next() {
		var (
			id         int
			name       sql.NullString
			last, peer sql.NullInt64
		)
		if err := rows.Scan(&id, &name, &last, &peer); err != nil {
			return nil, wrapSQLiteErr(err)
		}
		ch := application.Channel{
			ID:   id,
			Name: name.String,
		}
		if last.Valid {
			ch.Last = int(last.Int64)
		}
		if peer.Valid {
			ch.Peer = int(peer.Int64)
		}
		result = append(result, ch)
	}
	if err := rows.Err(); err != nil {
		return nil, wrapSQLiteErr(err)
	}
	return result, nil
}

func (s *Store) AddChannel(name string) (application.Channel, error) {
	key, err := domain.NameKey(name)
	if err != nil {
		return application.Channel{}, err
	}
	dup, err := existsRow(s.stmtChannelByKey, key)
	if err != nil {
		return application.Channel{}, err
	}
	if dup {
		return application.Channel{}, domain.NewUserError("Такой канал уже есть")
	}
	full, err := existsRow(s.stmtChannelsLimit)
	if err != nil {
		return application.Channel{}, err
	}
	if full {
		return application.Channel{}, domain.NewUserError("На сервере уже 24 канала")
	}
	res, err := s.stmtInsertChannel.Exec(name, key)
	if err != nil {
		return application.Channel{}, wrapSQLiteErr(err)
	}
	id, err := res.LastInsertId()
	if err != nil {
		return application.Channel{}, wrapSQLiteErr(err)
	}
	return application.Channel{ID: int(id), Name: name, Last: 0}, nil
}

func (s *Store) VoiceRooms() ([]application.VoiceRoom, error) {
	rows, err := s.stmtVoiceRooms.Query()
	if err != nil {
		return nil, wrapSQLiteErr(err)
	}
	defer rows.Close()
	rooms := make([]application.VoiceRoom, 0)
	for rows.Next() {
		var r application.VoiceRoom
		if err := rows.Scan(&r.ID, &r.Name); err != nil {
			return nil, wrapSQLiteErr(err)
		}
		rooms = append(rooms, r)
	}
	if err := rows.Err(); err != nil {
		return nil, wrapSQLiteErr(err)
	}
	return rooms, nil
}

func (s *Store) AddVoiceRoom(name string) (application.VoiceRoom, error) {
	key, err := domain.NameKey(name)
	if err != nil {
		return application.VoiceRoom{}, err
	}
	dup, err := existsRow(s.stmtVoiceByKey, key)
	if err != nil {
		return application.VoiceRoom{}, err
	}
	if dup {
		return application.VoiceRoom{}, domain.NewUserError("Такой голосовой канал уже есть")
	}
	full, err := existsRow(s.stmtVoiceLimit)
	if err != nil {
		return application.VoiceRoom{}, err
	}
	if full {
		return application.VoiceRoom{}, domain.NewUserError("На сервере уже 24 голосовых канала")
	}
	res, err := s.stmtInsertVoice.Exec(name, key)
	if err != nil {
		return application.VoiceRoom{}, wrapSQLiteErr(err)
	}
	id, err := res.LastInsertId()
	if err != nil {
		return application.VoiceRoom{}, wrapSQLiteErr(err)
	}
	return application.VoiceRoom{ID: -int(id), Name: name}, nil
}

func (s *Store) RenameChannel(id int, name string) error {
	ctx := context.Background()
	key, err := domain.NameKey(name)
	if err != nil {
		return err
	}
	dupSQL := "SELECT 1 FROM channels WHERE name_key=? AND id<>?"
	updSQL := "UPDATE channels SET name=?,name_key=? WHERE id=? AND first_user IS NULL"
	if id < 0 {
		dupSQL = "SELECT 1 FROM voice_rooms WHERE name_key=? AND id<>-?"
		updSQL = "UPDATE voice_rooms SET name=?,name_key=? WHERE id=-?"
	}
	var dummy int
	err = s.conn.QueryRowContext(ctx, dupSQL, key, id).Scan(&dummy)
	if err == nil {
		return domain.NewUserError("Такой канал уже есть")
	}
	if !errors.Is(err, sql.ErrNoRows) {
		return wrapSQLiteErr(err)
	}
	res, err := s.conn.ExecContext(ctx, updSQL, name, key, id)
	if err != nil {
		return wrapSQLiteErr(err)
	}
	changed, err := res.RowsAffected()
	if err != nil {
		return wrapSQLiteErr(err)
	}
	if changed == 0 {
		return domain.NewUserError("Канал не найден")
	}
	return nil
}

func (s *Store) DeleteChannel(id int) ([]string, error) {
	ctx := context.Background()
	files := make([]string, 0)
	if id < 0 {
		res, err := s.stmtDeleteVoiceRoom.Exec(id)
		if err != nil {
			return nil, wrapSQLiteErr(err)
		}
		changed, err := res.RowsAffected()
		if err != nil {
			return nil, wrapSQLiteErr(err)
		}
		if changed == 0 {
			return nil, domain.NewUserError("Канал не найден")
		}
		return files, nil
	}

	if _, err := s.conn.ExecContext(ctx, "BEGIN IMMEDIATE"); err != nil {
		return nil, wrapSQLiteErr(err)
	}
	rollback := true
	defer func() {
		if rollback {
			_, _ = s.conn.ExecContext(ctx, "ROLLBACK")
		}
	}()

	dm, err := s.IsDM(id)
	if err != nil {
		return nil, err
	}
	if dm {
		return nil, domain.NewUserError("Личную переписку нельзя удалить как канал")
	}
	var dummy int
	err = s.conn.QueryRowContext(ctx, "SELECT 1 FROM channels WHERE first_user IS NULL AND id<>?", id).Scan(&dummy)
	if errors.Is(err, sql.ErrNoRows) {
		return nil, domain.NewUserError("Нужен хотя бы один текстовый канал")
	}
	if err != nil {
		return nil, wrapSQLiteErr(err)
	}

	rows, err := s.conn.QueryContext(ctx, "SELECT file_id FROM messages WHERE channel_id=? AND file_id IS NOT NULL ORDER BY id", id)
	if err != nil {
		return nil, wrapSQLiteErr(err)
	}
	for rows.Next() {
		var fid string
		if err := rows.Scan(&fid); err != nil {
			_ = rows.Close()
			return nil, wrapSQLiteErr(err)
		}
		files = append(files, fid)
	}
	if err := rows.Err(); err != nil {
		_ = rows.Close()
		return nil, wrapSQLiteErr(err)
	}
	_ = rows.Close()

	if _, err := s.conn.ExecContext(ctx, "DELETE FROM reactions WHERE message_id IN (SELECT id FROM messages WHERE channel_id=?)", id); err != nil {
		return nil, wrapSQLiteErr(err)
	}
	if _, err := s.conn.ExecContext(ctx, "DELETE FROM messages WHERE channel_id=?", id); err != nil {
		return nil, wrapSQLiteErr(err)
	}
	if _, err := s.conn.ExecContext(ctx, "DELETE FROM channels WHERE id=?", id); err != nil {
		return nil, wrapSQLiteErr(err)
	}
	if _, err := s.conn.ExecContext(ctx, "COMMIT"); err != nil {
		return nil, wrapSQLiteErr(err)
	}
	rollback = false
	return files, nil
}

func (s *Store) OpenDM(user, peer int) (application.Channel, error) {
	ok, err := existsRow(s.stmtOpenDMCheck, user, peer)
	if err != nil {
		return application.Channel{}, err
	}
	if !ok {
		return application.Channel{}, domain.NewUserError("Выберите другого участника")
	}
	low, high := user, peer
	if low > high {
		low, high = high, low
	}
	if _, err := s.stmtInsertDM.Exec(low, high); err != nil {
		return application.Channel{}, wrapSQLiteErr(err)
	}
	channels, err := s.ChannelsFor(user)
	if err != nil {
		return application.Channel{}, err
	}
	for _, ch := range channels {
		if ch.Peer == peer {
			return ch, nil
		}
	}
	return application.Channel{}, errors.New("missing direct message channel")
}

func (s *Store) CanRead(user, channel int) (bool, error) {
	return existsRow(s.stmtCanRead, channel, user)
}

func (s *Store) IsDM(channel int) (bool, error) {
	var firstUser sql.NullInt64
	err := s.stmtIsDM.QueryRow(channel).Scan(&firstUser)
	if errors.Is(err, sql.ErrNoRows) {
		return false, domain.NewUserError("Канал не найден")
	}
	if err != nil {
		return false, wrapSQLiteErr(err)
	}
	return firstUser.Valid && firstUser.Int64 != 0, nil
}

func (s *Store) ChannelOf(message int) (int, error) {
	var ch int
	err := s.stmtChannelOf.QueryRow(message).Scan(&ch)
	if errors.Is(err, sql.ErrNoRows) {
		return 0, domain.NewUserError("Сообщение не найдено")
	}
	if err != nil {
		return 0, wrapSQLiteErr(err)
	}
	return ch, nil
}

func (s *Store) HasFile(user int, id string) (bool, error) {
	var ch int
	err := s.stmtHasFile.QueryRow(id).Scan(&ch)
	if errors.Is(err, sql.ErrNoRows) {
		return false, nil
	}
	if err != nil {
		return false, wrapSQLiteErr(err)
	}
	return s.CanRead(user, ch)
}

func (s *Store) messageByID(id int) (application.Message, error) {
	list, err := scanMessages(s.stmtMsgByID, id)
	if err != nil {
		return application.Message{}, err
	}
	if len(list) == 0 {
		return application.Message{}, domain.NewUserError("Сообщение не найдено")
	}
	return list[0], nil
}

func (s *Store) History(channel, before int) ([]application.Message, error) {
	if err := s.requireChannel(channel); err != nil {
		return nil, err
	}
	if before != 0 {
		return scanMessages(s.stmtHistoryBefore, channel, before)
	}
	return scanMessages(s.stmtHistory, channel)
}

func (s *Store) Search(user, channel int, query string) ([]application.Message, error) {
	ok, err := s.CanRead(user, channel)
	if err != nil {
		return nil, err
	}
	if !ok {
		return nil, domain.NewUserError("Канал недоступен")
	}
	if err := domain.ValidateText(query); err != nil {
		return nil, err
	}
	folded, err := domain.Folded(query)
	if err != nil {
		return nil, err
	}
	return scanMessages(s.stmtSearch, channel, folded)
}

func (s *Store) Pins(channel int) ([]application.Message, error) {
	if err := s.requireChannel(channel); err != nil {
		return nil, err
	}
	return scanMessages(s.stmtPins, channel)
}

func (s *Store) Pin(id int) (application.Message, error) {
	if _, err := s.stmtPinToggle.Exec(id); err != nil {
		return application.Message{}, wrapSQLiteErr(err)
	}
	return s.messageByID(id)
}

func (s *Store) Post(user, channel int, body, nonce string, reply int, file *application.FileInfo) (application.Message, error) {
	ok, err := s.CanRead(user, channel)
	if err != nil {
		return application.Message{}, err
	}
	if !ok {
		return application.Message{}, domain.NewUserError("Канал недоступен")
	}
	fileID := ""
	fileJSON := ""
	if file != nil {
		fileID = file.ID
		if fileID == "" {
			return application.Message{}, domain.NewUserError("Вложение не найдено")
		}
		raw, err := application.MarshalJSON(file)
		if err != nil {
			return application.Message{}, err
		}
		fileJSON = string(raw)
	}
	if file == nil || body != "" {
		if err := domain.ValidateText(body); err != nil {
			return application.Message{}, err
		}
	}
	if err := domain.ValidateNonce(nonce); err != nil {
		return application.Message{}, err
	}

	var existingID, existingChannel int
	err = s.stmtExistingNonce.QueryRow(user, nonce).Scan(&existingID, &existingChannel)
	if err == nil {
		if existingChannel != channel {
			return application.Message{}, domain.NewUserError("Идентификатор сообщения уже использован")
		}
		return s.messageByID(existingID)
	}
	if !errors.Is(err, sql.ErrNoRows) {
		return application.Message{}, wrapSQLiteErr(err)
	}

	if fileID != "" {
		exists, err := existsRow(s.stmtFileExists, fileID)
		if err != nil {
			return application.Message{}, err
		}
		if exists {
			return application.Message{}, domain.NewUserError("Это вложение уже отправлено")
		}
	}

	if reply != 0 {
		exists, err := existsRow(s.stmtReplyExists, reply, channel)
		if err != nil {
			return application.Message{}, err
		}
		if !exists {
			return application.Message{}, domain.NewUserError("Исходное сообщение не найдено в этом канале")
		}
	}

	ms := time.Now().UnixMilli()
	res, err := s.stmtInsertMessage.Exec(user, channel, body, nonce, reply, ms, fileID, fileJSON)
	if err != nil {
		return application.Message{}, wrapSQLiteErr(err)
	}
	newID, err := res.LastInsertId()
	if err != nil {
		return application.Message{}, wrapSQLiteErr(err)
	}
	return s.messageByID(int(newID))
}

func (s *Store) Edit(user, id int, body string) (application.Message, error) {
	if body != "" {
		if err := domain.ValidateText(body); err != nil {
			return application.Message{}, err
		}
	} else {
		hasFile, err := existsRow(s.stmtMsgHasFile, id)
		if err != nil {
			return application.Message{}, err
		}
		if !hasFile {
			if err := domain.ValidateText(body); err != nil {
				return application.Message{}, err
			}
		}
	}
	res, err := s.stmtEditMessage.Exec(body, id, user)
	if err != nil {
		return application.Message{}, wrapSQLiteErr(err)
	}
	changed, err := res.RowsAffected()
	if err != nil {
		return application.Message{}, wrapSQLiteErr(err)
	}
	if changed == 0 {
		return application.Message{}, domain.NewUserError("Можно менять только свои сообщения")
	}
	return s.messageByID(id)
}

func (s *Store) Erase(user, id int) (application.EraseResult, error) {
	item, err := s.messageByID(id)
	if err != nil {
		return application.EraseResult{}, err
	}
	if item.User != user {
		dm, err := s.IsDM(item.Channel)
		if err != nil {
			return application.EraseResult{}, err
		}
		if dm {
			return application.EraseResult{}, domain.NewUserError("Нет прав на удаление сообщения")
		}
		privileged, err := existsRow(s.stmtIsAdminOrOwner, user)
		if err != nil {
			return application.EraseResult{}, err
		}
		if !privileged {
			return application.EraseResult{}, domain.NewUserError("Нет прав на удаление сообщения")
		}
	}
	if _, err := s.stmtEraseMessage.Exec(id); err != nil {
		return application.EraseResult{}, wrapSQLiteErr(err)
	}
	return application.EraseResult{
		ID:      id,
		Channel: item.Channel,
		File:    item.File,
	}, nil
}

func (s *Store) React(user, id int, emoji string) (application.Message, error) {
	ch, err := s.ChannelOf(id)
	if err != nil {
		return application.Message{}, err
	}
	ok, err := s.CanRead(user, ch)
	if err != nil {
		return application.Message{}, err
	}
	if !ok {
		return application.Message{}, domain.NewUserError("Канал недоступен")
	}
	res, err := s.stmtDeleteReaction.Exec(id, emoji, user)
	if err != nil {
		return application.Message{}, wrapSQLiteErr(err)
	}
	changed, err := res.RowsAffected()
	if err != nil {
		return application.Message{}, wrapSQLiteErr(err)
	}
	if changed == 0 {
		if _, err := s.stmtInsertReaction.Exec(id, emoji, user); err != nil {
			return application.Message{}, wrapSQLiteErr(err)
		}
	}
	return s.messageByID(id)
}
