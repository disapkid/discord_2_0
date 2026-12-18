#include "infrastructure/sqlite_store.hpp"
#include "domain/rules.hpp"

#include <sqlite3.h>
#include <filesystem>
#include <iostream>
#include <random>

// Keep checks active in release builds too.
#define CHECK(condition)                                                                                     \
    do {                                                                                                     \
        if (!(condition))                                                                                    \
            throw std::runtime_error("check failed on line " + std::to_string(__LINE__) + ": " #condition);  \
    } while (false)

template <class F> void rejected(F operation) {
    try {
        operation();
    } catch (const UserError& e) {
        CHECK(*e.what());
        return;
    }
    throw std::runtime_error("Expected the operation to be rejected");
}

void accounts() {
    SqliteStore db(":memory:");
    CHECK(db.users().empty());
    const int first = db.addUser("ЁЖик-Ya", "hash");
    CHECK(db.credentials("ёжиК-YA") == std::make_pair(first, std::string("hash")));
    CHECK(db.credentials("Нет такого").first == 0);
    CHECK(db.users().front().size() == 4);
    CHECK(db.users().front().at("role") == "owner");
    CHECK(db.users().front().at("banned") == false);
    rejected([&] { db.addUser("ёжиК-ya", "x"); });
    rejected([&] { db.addUser(" с пробелом", "x"); });
    rejected([&] { db.addUser("Иван\n", "x"); });
    rejected([&] { db.addUser(std::string("X\0Y", 3), "x"); });
    rejected([&] { db.addUser(std::string(25, 'a'), "x"); });
    rejected([&] { db.addUser("\xf0\x80\x80\x80", "x"); });
    const int next = db.addUser("二 🦊", "x");
    CHECK(db.users().back().at("role") == "member");
    rejected([&] { db.setRole(first, "member"); });
    rejected([&] { db.setRole(next, "owner"); });
    db.setRole(next, "admin");
    CHECK(db.users().back().at("role") == "admin");

    db.saveSession(next, "second", 9000000000LL);
    for (int i = 0; i < 10; ++i)
        db.saveSession(first, std::to_string(i), 100);
    CHECK(db.lookupSession("1", 99) == 0);
    CHECK(db.lookupSession("2", 99) == first);
    CHECK(db.lookupSession("9", 100) == 0);
    CHECK(db.lookupSession("second", 8000000000LL) == next);
    db.revokeSession("second");
    CHECK(db.lookupSession("second", 99) == 0);

    rejected([&] { db.setBanned(first, true); });
    rejected([&] { db.setBanned(11111, true); });
    CHECK(!db.isBanned(first) && !db.isBanned(next));
    db.saveSession(next, "mobile", 100);
    db.saveSession(next, "desktop", 100);
    db.setBanned(next, true);
    CHECK(db.isBanned(next) && db.users().back().at("banned") == true);
    CHECK(db.lookupSession("mobile", 99) == 0 && db.lookupSession("desktop", 99) == 0);
    CHECK(db.lookupSession("9", 99) == first);
    rejected([&] { db.saveSession(next, "replacement", 100); });
    rejected([&] { db.setRole(next, "member"); });
    db.setBanned(next, false);
    CHECK(!db.isBanned(next) && db.users().back().at("role") == "admin");
    CHECK(db.lookupSession("desktop", 99) == 0 && db.lookupSession("replacement", 99) == 0);
    db.saveSession(next, "new", 100);
    CHECK(db.lookupSession("new", 99) == next);

    for (int i = 2; i < 16; ++i)
        db.addUser(std::to_string(i), "x");
    rejected([&] { db.addUser("too many", "x"); });
    CHECK(db.channels().size() == 3);
    rejected([&] { db.addChannel("ОбЩиЙ"); });
    db.openDM(first, next);
    for (int i = 3; i < 24; ++i)
        db.addChannel(std::to_string(i));
    rejected([&] { db.addChannel("too many"); });
    CHECK(db.channelsFor(first).size() == 25);
}

void chat() {
    SqliteStore db(":memory:");
    const int a = db.addUser("Аня", "x");
    const int b = db.addUser("Боря", "x");
    const int c = db.addUser("Саша", "x");
    const int room = db.addChannel("Лето ☀️").at("id");
    CHECK(!db.isDM(room));
    CHECK(!db.canRead(0, room) && db.canRead(a, room));
    CHECK(db.history(room).empty());
    rejected([&] { db.post(a, room, " \n　", "id", 0); });
    rejected([&] { db.post(a, room, std::string(2001, 'a'), "id", 0); });
    rejected([&] { db.post(a, room, "text", "", 0); });
    rejected([&] { db.post(a, 12345, "text", "id", 0); });
    const auto body = "100%_Ёж, Игра\nTea's on me!";
    const auto original = db.post(a, room, body, "id", 0);
    const int id = original.at("id");
    CHECK(original.at("time") > 1000000000000LL);
    CHECK(original.at("file").is_null());
    CHECK(db.post(a, room, body, "id", 0) == original);
    CHECK(db.history(room).size() == 1);
    CHECK(db.channels().back().at("last") == id);
    CHECK(db.search(b, room, "ёЖ, игра\nTEA").at(0) == original);
    CHECK(db.search(b, room, "%_").size() == 1);
    CHECK(db.search(b, room, "%ж").empty());
    rejected([&] { db.post(b, 1, "reply", "id", id); });
    const int response = db.post(b, room, "reply", "id", id).at("id");
    CHECK(db.history(room).back().at("reply") == id);
    CHECK(db.react(b, id, "🦊").at("reactions").at("🦊") == Json::array({b}));
    CHECK(db.react(a, id, "🦊").at("reactions").at("🦊") == Json::array({a, b}));
    CHECK(db.react(b, id, "🦊").at("reactions").at("🦊") == Json::array({a}));
    CHECK(db.react(a, id, "🦊").at("reactions").empty());
    rejected([&] { db.edit(b, id, "edit"); });
    rejected([&] { db.erase(b, id); });
    rejected([&] { db.edit(a, id, ""); });
    CHECK(db.edit(a, id, "edit").at("edited") == true);
    CHECK(db.search(a, room, "Ёж").empty());
    CHECK(db.pin(id).at("pinned") == true);
    CHECK(db.pins(room).at(0).at("body") == "edit");
    CHECK(db.pin(id).at("pinned") == false);
    CHECK(db.pins(room).empty());
    db.pin(id);
    db.setRole(c, "admin");
    CHECK(db.erase(c, id).at("channel") == room);
    CHECK(db.pins(room).empty());
    rejected([&] { db.pin(id); });
    rejected([&] { db.react(b, id, "👍"); });
    rejected([&] { db.post(a, room, body, "id", 0); });
    rejected([&] { db.post(a, room, body, "new", id); });
    CHECK(db.history(room).size() == 1);
    CHECK(db.history(room).at(0).at("reply") == id);
    db.erase(a, response);
    CHECK(db.channels().back().at("last") == 0);

    for (int i = 0; i < 55; ++i) {
        auto m = db.post(a, room, "Сообщение " + std::to_string(i), "n" + std::to_string(i), 0);
        if (i == 5) {
            db.react(a, m.at("id"), "👍");
            db.react(b, m.at("id"), "👍");
        }
    }
    const auto page = db.history(room);
    CHECK(page.size() == 50);
    CHECK(page.front().at("body") == "Сообщение 5");
    CHECK(page.back().at("body") == "Сообщение 54");
    CHECK(page.front().at("reactions").at("👍").size() == 2);
    CHECK(db.search(b, room, "ОБЩЕН") == page);
    const auto older = db.history(room, page.front().at("id"));
    CHECK(older.size() == 5);
    CHECK(older.front().at("body") == "Сообщение 0");
    CHECK(older.back().at("body") == "Сообщение 4");
}

void directMessages() {
    SqliteStore db(":memory:");
    const int owner = db.addUser("Owner", "x");
    const int b = db.addUser("Боря", "x");
    const int c = db.addUser("Саша", "x");
    db.setRole(c, "admin");
    rejected([&] { db.openDM(b, b); });
    rejected([&] { db.openDM(b, 12345); });
    const auto dm = db.openDM(b, c);
    const int channel = dm.at("id");
    CHECK(dm.at("peer") == c && dm.at("name") == "Саша");
    CHECK(db.openDM(c, b).at("id") == channel);
    CHECK(db.channelsFor(c).back().at("peer") == b);
    CHECK(db.channelsFor(owner) == db.channels());
    CHECK(db.isDM(channel) && !db.canRead(owner, channel));
    CHECK(db.canRead(b, channel) && db.canRead(c, channel));
    rejected([&] { db.renameChannel(channel, "Публичный"); });
    rejected([&] { db.deleteChannel(channel); });
    CHECK(db.openDM(c, b).at("id") == channel);

    const Json file = {{"name", "фото.png"}, {"type", "image/png"}, {"size", 123}, {"id", "abc"}};
    const int id = db.post(b, channel, "", "n", 0, file).at("id");
    CHECK(db.post(b, channel, "", "n", 0, file).at("id") == id);
    rejected([&] { db.post(b, channel, "", "other", 0, file); });
    CHECK(db.channelOf(id) == channel);
    CHECK(db.history(channel).at(0).at("file") == file);
    CHECK(db.hasFile(b, "abc") && db.hasFile(c, "abc") && !db.hasFile(owner, "abc"));
    rejected([&] { db.post(owner, channel, "test", "n", 0); });
    rejected([&] { db.search(owner, channel, "test"); });
    rejected([&] { db.react(owner, id, "👍"); });
    rejected([&] { db.erase(owner, id); });
    rejected([&] { db.erase(c, id); });
    db.edit(b, id, "caption");
    CHECK(db.edit(b, id, "").at("file") == file);
    CHECK(db.erase(b, id).at("file") == file);
    CHECK(!db.hasFile(b, "abc"));
}

void channels() {
    SqliteStore db(":memory:");
    CHECK(db.voiceRooms() ==
          Json::array({{{"id", -1}, {"name", "Гостиная"}}, {{"id", -2}, {"name", "В игре"}}}));
    rejected([&] { db.addVoiceRoom("ГОСТИНАЯ"); });
    rejected([&] { db.addVoiceRoom("  "); });
    rejected([&] { db.renameChannel(-1, "в иГРе"); });
    rejected([&] { db.renameChannel(1, "ИГРЫ"); });
    for (int id : {0, 123, -123}) {
        rejected([&] { db.renameChannel(id, "Тест"); });
        rejected([&] { db.deleteChannel(id); });
    }
    db.renameChannel(1, "Общий");
    db.renameChannel(-1, "Чайная");
    CHECK(db.channels().at(0).at("name") == "Общий");
    CHECK(db.voiceRooms().at(0).at("name") == "Чайная");
    for (int i = 3; i <= 24; ++i)
        CHECK(db.addVoiceRoom("Комната " + std::to_string(i)).at("id") == -i);
    rejected([&] { db.addVoiceRoom("Лишняя"); });
    CHECK(db.deleteChannel(-24) == Json::array());
    CHECK(db.addVoiceRoom("Ещё одна").at("id") == -25);
}

void sql(const std::string& path, const char* script) {
    sqlite3* db = nullptr;
    CHECK(sqlite3_open(path.c_str(), &db) == SQLITE_OK);
    const int status = sqlite3_exec(db, script, nullptr, nullptr, nullptr);
    sqlite3_close(db);
    CHECK(status == SQLITE_OK);
}

void restart() {
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() / ("krug-store-" + std::to_string(std::random_device{}()));
    CHECK(fs::create_directory(dir));
    const auto path = (dir / "store.db").string();
    // Relevant 1.1.0 tables, plain primary keys and an existing conversation.
    sql(path, R"(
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
    )");
    int channel = 0, latest = 0;
    {
        SqliteStore db(path);
        CHECK(db.users().size() == 2 && !db.isBanned(1));
        CHECK(db.voiceRooms().size() == 2 && db.channels().size() == 3);
        db.saveSession(1, "test", 100);
        db.saveSession(2, "blocked", 100);
        db.deleteChannel(-1);
        db.renameChannel(-2, "Кино");
        db.renameChannel(1, "Лобби");
        db.deleteChannel(2);
        db.deleteChannel(3);
        rejected([&] { db.deleteChannel(1); }); // A DM is not a public channel.
        channel = db.addChannel("Временный").at("id");
        CHECK(channel > 6);
        const int first = db.post(1, channel, "", "a", 0, {{"id", "photo"}}).at("id");
        CHECK(first > 43);
        db.react(2, first, "👍");
        latest = db.post(2, channel, "ответ", "b", first, {{"id", "sound"}}).at("id");
        db.pin(latest);
        const auto history = db.history(channel);
        sql(path,
            "CREATE TRIGGER fail_delete BEFORE DELETE ON channels BEGIN SELECT RAISE(ABORT,'test'); END;");
        bool rolledBack = false;
        try {
            db.deleteChannel(channel);
        } catch (const std::runtime_error& e) {
            rolledBack = std::string(e.what()).find("SQLite:") == 0;
        }
        CHECK(rolledBack && db.history(channel) == history);
        sql(path, "DROP TRIGGER fail_delete;");
        CHECK(db.deleteChannel(channel) == Json::array({"photo", "sound"}));
        CHECK(!db.hasFile(1, "photo") && !db.hasFile(2, "sound"));
        rejected([&] { db.history(channel); });
        rejected([&] { db.channelOf(latest); });
        db.setBanned(2, true);
    }
    {
        SqliteStore db(path);
        CHECK(db.lookupSession("test", 99) == 1);
        CHECK(db.credentials("антон").second == "hash");
        CHECK(db.channels().size() == 1 && db.channels().at(0).at("name") == "Лобби");
        CHECK(db.history(1).at(0).at("body") == "Привет");
        CHECK(db.history(6).at(0).at("body") == "Личное");
        CHECK(db.isBanned(2) && db.lookupSession("blocked", 99) == 0);
        db.setBanned(2, false);
        CHECK(db.lookupSession("blocked", 99) == 0);
        CHECK(db.voiceRooms() == Json::array({{{"id", -2}, {"name", "Кино"}}}));
        db.deleteChannel(-2);
        int c = db.addUser("Маша", "m");
        int dm = db.openDM(1, c).at("id");
        CHECK(dm > channel);
        CHECK(db.addChannel("игры").at("id") > dm);
        CHECK(db.post(1, 1, "Новый", "second", 0).at("id") > latest);
    }
    {
        SqliteStore db(path);
        CHECK(db.voiceRooms().empty());
        CHECK(db.addVoiceRoom("В игре").at("id") == -3);
    }
    fs::remove_all(dir);
}

int main() {
    try {
        accounts();
        chat();
        directMessages();
        channels();
        restart();
        std::cout << "Store tests passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
