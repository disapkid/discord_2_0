#include "store.hpp"

#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <memory>
#include <string_view>

namespace {

void check(sqlite3* db, int code) {
    if (code != SQLITE_OK)
        throw std::runtime_error(std::string("SQLite: ") + sqlite3_errmsg(db));
}

class Statement {
    sqlite3* db_;
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt_{nullptr, sqlite3_finalize};

    void bind(int index, std::int64_t value) { check(db_, sqlite3_bind_int64(stmt_.get(), index, value)); }
    void bind(int index, const std::string& value) {
        check(db_, sqlite3_bind_text(stmt_.get(), index, value.c_str(), static_cast<int>(value.size()),
                                     SQLITE_TRANSIENT));
    }

  public:
    template <class... Args> Statement(sqlite3* db, const std::string& sql, const Args&... args) : db_(db) {
        sqlite3_stmt* stmt = nullptr;
        check(db, sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr));
        stmt_.reset(stmt);
        if constexpr (sizeof...(args)) {
            int index = 1;
            (bind(index++, args), ...);
        }
    }

    bool next() {
        const int status = sqlite3_step(stmt_.get());
        if (status == SQLITE_ROW)
            return true;
        if (status != SQLITE_DONE)
            check(db_, status);
        return false;
    }

    int number(int column) const { return sqlite3_column_int(stmt_.get(), column); }
    std::int64_t time(int column) const { return sqlite3_column_int64(stmt_.get(), column); }
    std::string text(int column) const {
        const auto* p = sqlite3_column_text(stmt_.get(), column);
        return p ? reinterpret_cast<const char*>(p) : "";
    }
};

unsigned readCodePoint(std::string_view s, size_t& pos) {
    const auto first = static_cast<unsigned char>(s[pos++]);
    if (first < 0x80)
        return first;
    const auto invalid = "Некорректный текст UTF-8";
    if (first < 0xc2 || first > 0xf4)
        throw UserError(invalid);
    const int extra = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
    unsigned cp = first & (0x3f >> extra);
    for (int i = 0; i < extra; ++i) {
        if (pos == s.size())
            throw UserError(invalid);
        const auto c = static_cast<unsigned char>(s[pos++]);
        if ((c & 0xc0) != 0x80)
            throw UserError(invalid);
        cp = (cp << 6) | (c & 63);
    }
    if ((extra == 2 && cp < 0x800) || (extra == 3 && cp < 0x10000) || (cp >= 0xd800 && cp <= 0xdfff) ||
        cp > 0x10ffff)
        throw UserError(invalid);
    return cp;
}

bool space(unsigned c) {
    return c <= 0x20 || c == 0xa0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200d) || c == 0x2028 ||
           c == 0x2029 || c == 0x202f || c == 0x205f || c == 0x2060 || c == 0x3000 || c == 0xfeff;
}

void validate(const std::string& s, bool name) {
    size_t count = 0;
    bool visible = false;
    for (size_t pos = 0; pos < s.size();) {
        const auto c = readCodePoint(s, pos);
        if (++count > (name ? 24u : 2000u))
            throw UserError(name ? "В имени может быть до 24 символов"
                                 : "В сообщении может быть до 2000 символов");
        const bool lineBreak = c == '\n' || c == '\r' || c == '\t';
        if ((c < 32 && (name || !lineBreak)) || (c >= 0x7f && c <= 0x9f) || (c >= 0x202a && c <= 0x202e) ||
            (c >= 0x2066 && c <= 0x2069) ||
            (name && (c == 0x061c || c == 0x200b || c == 0x200e || c == 0x200f || c == 0x2028 ||
                      c == 0x2029 || c == 0x2060 || c == 0xfeff)))
            throw UserError("В тексте есть недопустимые символы");
        if (!space(c))
            visible = true;
        else if (name && (count == 1 || pos == s.size()))
            throw UserError("Уберите пробелы по краям имени");
    }
    if (!visible)
        throw UserError(name ? "Введите имя" : "Введите сообщение");
}

// SQLite NOCASE handles ASCII only. Apply the same mapping for Russian
// letters to name comparisons and case-insensitive message search.
std::string folded(std::string name) {
    for (size_t pos = 0; pos < name.size();) {
        unsigned c = readCodePoint(name, pos);
        if (c >= 'A' && c <= 'Z') {
            name[pos - 1] = static_cast<char>(c + 32);
        } else if ((c >= 0x410 && c <= 0x42f) || c == 0x401) {
            c = c == 0x401 ? 0x451 : c + 32;
            name[pos - 2] = static_cast<char>(0xc0 | (c >> 6));
            name[pos - 1] = static_cast<char>(0x80 | (c & 63));
        }
    }
    return name;
}

std::string nameKey(const std::string& name) {
    validate(name, true);
    return folded(name);
}

void lowerText(sqlite3_context* context, int, sqlite3_value** args) noexcept {
    try {
        const auto* text = sqlite3_value_text(args[0]);
        if (!text)
            return sqlite3_result_null(context);
        const auto lower = folded(reinterpret_cast<const char*>(text));
        sqlite3_result_text(context, lower.c_str(), -1, SQLITE_TRANSIENT);
    } catch (const std::exception& e) {
        sqlite3_result_error(context, e.what(), -1);
    }
}

void requireChannel(sqlite3* db, int channel) {
    if (!Statement(db, "SELECT 1 FROM channels WHERE id=?", channel).next())
        throw UserError("Канал не найден");
}

// Apply the page size before joining reactions so a popular message can
// never push other messages out of the page or lose some of its reactions.
template <class... Args> Json messages(sqlite3* db, const std::string& filter, const Args&... args) {
    Statement query(db,
                    R"(
        SELECT m.id, m.user_id, m.channel_id, m.body, m.created_ms, m.edited,
               m.nonce, m.reply, r.emoji, r.user_id, m.pinned, m.file_json
        FROM (SELECT * FROM messages WHERE body IS NOT NULL AND )" +
                        filter + R"(
              ORDER BY id DESC LIMIT 50) m
        LEFT JOIN reactions r ON r.message_id=m.id
        ORDER BY m.id, r.emoji, r.user_id
    )",
                    args...);
    Json list = Json::array();
    while (query.next()) {
        const int id = query.number(0);
        if (list.empty() || list.back()["id"] != id) {
            const auto file = query.text(11);
            list.push_back({{"id", id},
                            {"user", query.number(1)},
                            {"channel", query.number(2)},
                            {"body", query.text(3)},
                            {"time", query.time(4)},
                            {"edited", query.number(5) != 0},
                            {"nonce", query.text(6)},
                            {"reply", query.number(7)},
                            {"reactions", Json::object()},
                            {"pinned", query.number(10) != 0},
                            {"file", file.empty() ? Json(nullptr) : Json::parse(file)}});
        }
        if (query.number(9))
            list.back()["reactions"][query.text(8)].push_back(query.number(9));
    }
    return list;
}

} // namespace

Store::Store(const std::string& path) {
    try {
        const int status = sqlite3_open(path.c_str(), &db_);
        check(db_, status);
        check(db_, sqlite3_busy_timeout(db_, 3000));
        check(db_, sqlite3_create_function(db_, "krug_lower", 1, SQLITE_UTF8 | SQLITE_DETERMINISTIC, nullptr,
                                           lowerText, nullptr, nullptr));
        check(db_, sqlite3_exec(db_, R"(
            PRAGMA foreign_keys = ON;
            PRAGMA journal_mode = WAL;
            PRAGMA synchronous = FULL;
            BEGIN IMMEDIATE;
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
        )",
                                nullptr, nullptr, nullptr));
        if (!Statement(db_, "SELECT 1 FROM pragma_table_info('users') WHERE name='banned'").next())
            Statement(db_,
                      "ALTER TABLE users ADD COLUMN banned INTEGER NOT NULL DEFAULT 0 CHECK(banned IN (0,1))")
                .next();
        // Versions through 1.1.0 used plain INTEGER PRIMARY KEYs. Persist the
        // high-water marks without rebuilding the chat history or its foreign keys.
        check(db_, sqlite3_exec(db_, R"(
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
            INSERT OR IGNORE INTO sequences VALUES (
                1, COALESCE((SELECT MAX(id) FROM channels),0), COALESCE((SELECT MAX(id) FROM messages),0)
            );
        )",
                                nullptr, nullptr, nullptr));
        // Seed both kinds of channels only on the first migration, including an
        // upgrade from 1.1.0 where the three text channels are already present.
        if (sqlite3_changes(db_))
            check(db_, sqlite3_exec(db_, R"(
                INSERT OR IGNORE INTO channels(name, name_key)
                    VALUES ('общий','общий'), ('игры','игры'), ('музыка','музыка');
                INSERT INTO voice_rooms(name, name_key)
                    VALUES ('Гостиная','гостиная'), ('В игре','в игре');
            )",
                                    nullptr, nullptr, nullptr));
        Statement(db_, "COMMIT").next();
    } catch (...) {
        sqlite3_close(db_);
        throw;
    }
}

Store::~Store() {
    sqlite3_close(db_);
}

Json Store::users() {
    Json result = Json::array();
    Statement query(db_, "SELECT id, name, role, banned FROM users ORDER BY id");
    while (query.next())
        result.push_back({{"id", query.number(0)},
                          {"name", query.text(1)},
                          {"role", query.text(2)},
                          {"banned", query.number(3) != 0}});
    return result;
}

int Store::addUser(const std::string& name, const std::string& hash) {
    const auto key = nameKey(name);
    if (Statement(db_, "SELECT 1 FROM users WHERE name_key=?", key).next())
        throw UserError("Это имя уже занято");
    if (Statement(db_, "SELECT 1 FROM users LIMIT 1 OFFSET 15").next())
        throw UserError("На сервере уже 16 участников");
    Statement(db_, R"(
        INSERT INTO users(name, name_key, password_hash, role)
        VALUES(?,?,?,CASE WHEN EXISTS (SELECT 1 FROM users) THEN 'member' ELSE 'owner' END)
    )",
              name, key, hash)
        .next();
    return static_cast<int>(sqlite3_last_insert_rowid(db_));
}

void Store::setRole(int user, const std::string& role) {
    if (role != "admin" && role != "member")
        throw UserError("Недопустимая роль");
    Statement(db_, "UPDATE users SET role=? WHERE id=? AND role<>'owner' AND banned=0", role, user).next();
    if (!sqlite3_changes(db_))
        throw UserError("Изменить роль этого участника нельзя");
}

void Store::setBanned(int user, bool banned) {
    Statement(db_, "UPDATE users SET banned=? WHERE id=? AND role<>'owner'", banned, user).next();
    if (!sqlite3_changes(db_))
        throw UserError("Изменить блокировку этого участника нельзя");
}

bool Store::isBanned(int user) {
    return Statement(db_, "SELECT 1 FROM users WHERE id=? AND banned=1", user).next();
}

std::pair<int, std::string> Store::credentials(const std::string& name) {
    Statement query(db_, "SELECT id, password_hash FROM users WHERE name_key=?", nameKey(name));
    if (!query.next())
        return {0, ""};
    return {query.number(0), query.text(1)};
}

void Store::saveSession(int user, const std::string& digest, std::int64_t expires) {
    Statement(
        db_,
        "INSERT INTO sessions(user_id, digest, expires) SELECT id,?,? FROM users WHERE id=? AND banned=0",
        digest, expires, user)
        .next();
    if (!sqlite3_changes(db_))
        throw UserError("Доступ к серверу заблокирован");
}

int Store::lookupSession(const std::string& digest, std::int64_t now) {
    Statement query(db_,
                    "SELECT user_id FROM sessions JOIN users ON users.id=user_id WHERE digest=? AND "
                    "expires>? AND banned=0",
                    digest, now);
    return query.next() ? query.number(0) : 0;
}

void Store::revokeSession(const std::string& digest) {
    Statement(db_, "DELETE FROM sessions WHERE digest=?", digest).next();
}

Json Store::channels() {
    return channelsFor(0);
}

Json Store::channelsFor(int user) {
    Json result = Json::array();
    Statement query(db_, R"(
        SELECT c.id, COALESCE(c.name, peer.name),
               (SELECT MAX(id) FROM messages WHERE channel_id=c.id AND body IS NOT NULL),
               peer.id
        FROM channels c
        LEFT JOIN users peer ON peer.id = CASE WHEN c.first_user=?1 THEN c.second_user
                                               ELSE c.first_user END
        WHERE c.first_user IS NULL OR ?1 IN (c.first_user, c.second_user)
        ORDER BY c.id
    )",
                    user);
    while (query.next()) {
        Json c = {{"id", query.number(0)}, {"name", query.text(1)}, {"last", query.number(2)}};
        if (query.number(3))
            c["peer"] = query.number(3);
        result.push_back(std::move(c));
    }
    return result;
}

Json Store::addChannel(const std::string& name) {
    const auto key = nameKey(name);
    if (Statement(db_, "SELECT 1 FROM channels WHERE name_key=?", key).next())
        throw UserError("Такой канал уже есть");
    if (Statement(db_, "SELECT 1 FROM channels WHERE first_user IS NULL LIMIT 1 OFFSET 23").next())
        throw UserError("На сервере уже 24 канала");
    Statement(db_, "INSERT INTO channels(id,name,name_key) SELECT channel+1,?,? FROM sequences", name, key)
        .next();
    return {{"id", sqlite3_last_insert_rowid(db_)}, {"name", name}, {"last", 0}};
}

Json Store::voiceRooms() {
    Json rooms = Json::array();
    Statement query(db_, "SELECT -id,name FROM voice_rooms ORDER BY voice_rooms.id");
    while (query.next())
        rooms.push_back({{"id", query.number(0)}, {"name", query.text(1)}});
    return rooms;
}

Json Store::addVoiceRoom(const std::string& name) {
    const auto key = nameKey(name);
    if (Statement(db_, "SELECT 1 FROM voice_rooms WHERE name_key=?", key).next())
        throw UserError("Такой голосовой канал уже есть");
    if (Statement(db_, "SELECT 1 FROM voice_rooms LIMIT 1 OFFSET 23").next())
        throw UserError("На сервере уже 24 голосовых канала");
    Statement(db_, "INSERT INTO voice_rooms(name,name_key) VALUES(?,?)", name, key).next();
    return {{"id", -sqlite3_last_insert_rowid(db_)}, {"name", name}};
}

void Store::renameChannel(int id, const std::string& name) {
    const auto key = nameKey(name);
    const auto duplicate = id < 0 ? "SELECT 1 FROM voice_rooms WHERE name_key=? AND id<>-?"
                                  : "SELECT 1 FROM channels WHERE name_key=? AND id<>?";
    if (Statement(db_, duplicate, key, id).next())
        throw UserError("Такой канал уже есть");
    const auto update = id < 0 ? "UPDATE voice_rooms SET name=?,name_key=? WHERE id=-?"
                               : "UPDATE channels SET name=?,name_key=? WHERE id=? AND first_user IS NULL";
    Statement(db_, update, name, key, id).next();
    if (!sqlite3_changes(db_))
        throw UserError("Канал не найден");
}

Json Store::deleteChannel(int id) {
    Json files = Json::array();
    if (id < 0) {
        Statement(db_, "DELETE FROM voice_rooms WHERE id=-?", id).next();
        if (!sqlite3_changes(db_))
            throw UserError("Канал не найден");
        return files;
    }

    Statement(db_, "BEGIN IMMEDIATE").next();
    try {
        if (isDM(id))
            throw UserError("Личную переписку нельзя удалить как канал");
        if (!Statement(db_, "SELECT 1 FROM channels WHERE first_user IS NULL AND id<>?", id).next())
            throw UserError("Нужен хотя бы один текстовый канал");
        Statement query(
            db_, "SELECT file_id FROM messages WHERE channel_id=? AND file_id IS NOT NULL ORDER BY id", id);
        while (query.next())
            files.push_back(query.text(0));
        Statement(
            db_, "DELETE FROM reactions WHERE message_id IN (SELECT id FROM messages WHERE channel_id=?)", id)
            .next();
        Statement(db_, "DELETE FROM messages WHERE channel_id=?", id).next();
        Statement(db_, "DELETE FROM channels WHERE id=?", id).next();
        Statement(db_, "COMMIT").next();
    } catch (...) {
        sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        throw;
    }
    return files;
}

Json Store::openDM(int user, int peer) {
    if (!Statement(db_, "SELECT 1 FROM users WHERE id IN (?,?) LIMIT 1 OFFSET 1", user, peer).next())
        throw UserError("Выберите другого участника");
    const auto [low, high] = std::minmax(user, peer);
    Statement(db_,
              "INSERT OR IGNORE INTO channels(id,first_user,second_user) SELECT channel+1,?,? FROM sequences",
              low, high)
        .next();
    for (const auto& channel : channelsFor(user)) {
        if (channel.value("peer", 0) == peer)
            return channel;
    }
    throw std::runtime_error("Missing direct message channel");
}

bool Store::canRead(int user, int channel) {
    return Statement(db_, R"(
        SELECT 1 FROM channels WHERE id=?1 AND EXISTS(SELECT 1 FROM users WHERE id=?2 AND banned=0)
            AND (first_user IS NULL OR ?2 IN (first_user, second_user))
    )",
                     channel, user)
        .next();
}

bool Store::isDM(int channel) {
    Statement query(db_, "SELECT first_user FROM channels WHERE id=?", channel);
    if (!query.next())
        throw UserError("Канал не найден");
    return query.number(0) != 0;
}

int Store::channelOf(int message) {
    Statement query(db_, "SELECT channel_id FROM messages WHERE id=? AND body IS NOT NULL", message);
    if (!query.next())
        throw UserError("Сообщение не найдено");
    return query.number(0);
}

bool Store::hasFile(int user, const std::string& id) {
    Statement query(db_, "SELECT channel_id FROM messages WHERE file_id=? AND body IS NOT NULL", id);
    return query.next() && canRead(user, query.number(0));
}

Json Store::message(int id) {
    auto list = messages(db_, "id=?", id);
    if (list.empty())
        throw UserError("Сообщение не найдено");
    return std::move(list.front());
}

Json Store::history(int channel, int before) {
    requireChannel(db_, channel);
    return before ? messages(db_, "channel_id=? AND id<?", channel, before)
                  : messages(db_, "channel_id=?", channel);
}

Json Store::search(int user, int channel, const std::string& query) {
    if (!canRead(user, channel))
        throw UserError("Канал недоступен");
    validate(query, false);
    return messages(db_, "channel_id=? AND instr(krug_lower(body),?)>0", channel, folded(query));
}

Json Store::pins(int channel) {
    requireChannel(db_, channel);
    return messages(db_, "channel_id=? AND pinned=1", channel);
}

Json Store::pin(int id) {
    Statement(db_, "UPDATE messages SET pinned=1-pinned WHERE id=? AND body IS NOT NULL", id).next();
    return message(id);
}

Json Store::post(int user, int channel, const std::string& body, const std::string& nonce, int reply,
                 const Json& file) {
    if (!canRead(user, channel))
        throw UserError("Канал недоступен");
    const std::string fileId = file.is_null() ? "" : file.at("id").get<std::string>();
    if (!file.is_null() && fileId.empty())
        throw UserError("Вложение не найдено");
    if (file.is_null() || !body.empty())
        validate(body, false);
    if (nonce.empty() || nonce.size() > 128 || nonce.find('\0') != std::string::npos)
        throw UserError("Некорректный идентификатор сообщения");
    Statement existing(db_, "SELECT id, channel_id FROM messages WHERE user_id=? AND nonce=?", user, nonce);
    if (existing.next()) {
        if (existing.number(1) != channel)
            throw UserError("Идентификатор сообщения уже использован");
        return message(existing.number(0));
    }
    if (!fileId.empty() && Statement(db_, "SELECT 1 FROM messages WHERE file_id=?", fileId).next())
        throw UserError("Это вложение уже отправлено");
    if (reply && !Statement(db_, R"(
        SELECT 1 FROM messages WHERE id=? AND channel_id=? AND body IS NOT NULL
    )",
                            reply, channel)
                      .next())
        throw UserError("Исходное сообщение не найдено в этом канале");
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::system_clock::now().time_since_epoch())
                        .count();
    Statement(db_, R"(
        INSERT INTO messages(id, user_id, channel_id, body, nonce, reply, created_ms, file_id, file_json)
        SELECT message+1,?,?,?,?,NULLIF(?,0),?,NULLIF(?,''),NULLIF(?,'') FROM sequences
    )",
              user, channel, body, nonce, reply, ms, fileId, file.is_null() ? "" : file.dump())
        .next();
    return message(static_cast<int>(sqlite3_last_insert_rowid(db_)));
}

Json Store::edit(int user, int id, const std::string& body) {
    if (!body.empty() ||
        !Statement(db_, "SELECT 1 FROM messages WHERE id=? AND file_id IS NOT NULL", id).next())
        validate(body, false);
    Statement(db_, R"(
        UPDATE messages SET body=?, edited=1 WHERE id=? AND user_id=? AND body IS NOT NULL
    )",
              body, id, user)
        .next();
    if (!sqlite3_changes(db_))
        throw UserError("Можно менять только свои сообщения");
    return message(id);
}

Json Store::erase(int user, int id) {
    // Preserve the ID and nonce so a retry cannot resurrect a deleted post.
    const auto item = message(id);
    const int channel = item.at("channel");
    if (item.at("user") != user &&
        (isDM(channel) ||
         !Statement(db_, "SELECT 1 FROM users WHERE id=? AND role IN ('admin','owner')", user).next()))
        throw UserError("Нет прав на удаление сообщения");
    Statement(db_, R"(
        UPDATE messages SET body=NULL, reply=NULL, pinned=0, file_id=NULL, file_json=NULL WHERE id=?
    )",
              id)
        .next();
    return {{"id", id}, {"channel", channel}, {"file", item.at("file")}};
}

Json Store::react(int user, int id, const std::string& emoji) {
    if (!canRead(user, channelOf(id)))
        throw UserError("Канал недоступен");
    Statement(db_, "DELETE FROM reactions WHERE message_id=? AND emoji=? AND user_id=?", id, emoji, user)
        .next();
    if (!sqlite3_changes(db_)) {
        Statement(db_, "INSERT INTO reactions(message_id, emoji, user_id) VALUES(?,?,?)", id, emoji, user)
            .next();
    }
    return message(id);
}
