#include <gtest/gtest.h>
#include "infrastructure/sqlite_store.hpp"
#include "domain/rules.hpp"

#include <sqlite3.h>
#include <filesystem>
#include <iostream>
#include <random>

TEST(Store, AccountsRolesSessionRevocationAndLimits) {
    SqliteStore db(":memory:");
    ASSERT_TRUE(db.users().empty());
    const int first = db.addUser("ЁЖик-Ya", "hash");
    ASSERT_TRUE(db.credentials("ёжиК-YA") == std::make_pair(first, std::string("hash")));
    ASSERT_TRUE(db.credentials("Нет такого").first == 0);
    ASSERT_TRUE(db.users().front().size() == 4);
    ASSERT_TRUE(db.users().front().at("role") == "owner");
    ASSERT_TRUE(db.users().front().at("banned") == false);
    EXPECT_THROW(db.addUser("ёжиК-ya", "x"), UserError);
    EXPECT_THROW(db.addUser(" с пробелом", "x"), UserError);
    EXPECT_THROW(db.addUser("Иван\n", "x"), UserError);
    EXPECT_THROW(db.addUser(std::string("X\0Y", 3), "x"), UserError);
    EXPECT_THROW(db.addUser(std::string(25, 'a'), "x"), UserError);
    EXPECT_THROW(db.addUser("\xf0\x80\x80\x80", "x"), UserError);
    const int next = db.addUser("二 🦊", "x");
    ASSERT_TRUE(db.users().back().at("role") == "member");
    EXPECT_THROW(db.setRole(first, "member"), UserError);
    EXPECT_THROW(db.setRole(next, "owner"), UserError);
    db.setRole(next, "admin");
    ASSERT_TRUE(db.users().back().at("role") == "admin");

    db.saveSession(next, "second", 9000000000LL);
    for (int i = 0; i < 10; ++i)
        db.saveSession(first, std::to_string(i), 100);
    ASSERT_TRUE(db.lookupSession("1", 99) == 0);
    ASSERT_TRUE(db.lookupSession("2", 99) == first);
    ASSERT_TRUE(db.lookupSession("9", 100) == 0);
    ASSERT_TRUE(db.lookupSession("second", 8000000000LL) == next);
    db.revokeSession("second");
    ASSERT_TRUE(db.lookupSession("second", 99) == 0);

    EXPECT_THROW(db.setBanned(first, true), UserError);
    EXPECT_THROW(db.setBanned(11111, true), UserError);
    ASSERT_TRUE(!db.isBanned(first) && !db.isBanned(next));
    db.saveSession(next, "mobile", 100);
    db.saveSession(next, "desktop", 100);
    db.setBanned(next, true);
    ASSERT_TRUE(db.isBanned(next) && db.users().back().at("banned") == true);
    ASSERT_TRUE(db.lookupSession("mobile", 99) == 0 && db.lookupSession("desktop", 99) == 0);
    ASSERT_TRUE(db.lookupSession("9", 99) == first);
    EXPECT_THROW(db.saveSession(next, "replacement", 100), UserError);
    EXPECT_THROW(db.setRole(next, "member"), UserError);
    db.setBanned(next, false);
    ASSERT_TRUE(!db.isBanned(next) && db.users().back().at("role") == "admin");
    ASSERT_TRUE(db.lookupSession("desktop", 99) == 0 && db.lookupSession("replacement", 99) == 0);
    db.saveSession(next, "new", 100);
    ASSERT_TRUE(db.lookupSession("new", 99) == next);

    for (int i = 2; i < 16; ++i)
        db.addUser(std::to_string(i), "x");
    EXPECT_THROW(db.addUser("too many", "x"), UserError);
    ASSERT_TRUE(db.channels().size() == 3);
    EXPECT_THROW(db.addChannel("ОбЩиЙ"), UserError);
    db.openDM(first, next);
    for (int i = 3; i < 24; ++i)
        db.addChannel(std::to_string(i));
    EXPECT_THROW(db.addChannel("too many"), UserError);
    ASSERT_TRUE(db.channelsFor(first).size() == 25);
}

TEST(Store, HistoryRepliesReactionsAndSearch) {
    SqliteStore db(":memory:");
    const int a = db.addUser("Аня", "x");
    const int b = db.addUser("Боря", "x");
    const int c = db.addUser("Саша", "x");
    const int room = db.addChannel("Лето ☀️").at("id");
    ASSERT_TRUE(!db.isDM(room));
    ASSERT_TRUE(!db.canRead(0, room) && db.canRead(a, room));
    ASSERT_TRUE(db.history(room).empty());
    EXPECT_THROW(db.post(a, room, " \n　", "id", 0), UserError);
    EXPECT_THROW(db.post(a, room, std::string(2001, 'a'), "id", 0), UserError);
    EXPECT_THROW(db.post(a, room, "text", "", 0), UserError);
    EXPECT_THROW(db.post(a, 12345, "text", "id", 0), UserError);
    const auto body = "100%_Ёж, Игра\nTea's on me!";
    const auto original = db.post(a, room, body, "id", 0);
    const int id = original.at("id");
    ASSERT_TRUE(original.at("time") > 1000000000000LL);
    ASSERT_TRUE(original.at("file").is_null());
    ASSERT_TRUE(db.post(a, room, body, "id", 0) == original);
    ASSERT_TRUE(db.history(room).size() == 1);
    ASSERT_TRUE(db.channels().back().at("last") == id);
    ASSERT_TRUE(db.search(b, room, "ёЖ, игра\nTEA").at(0) == original);
    ASSERT_TRUE(db.search(b, room, "%_").size() == 1);
    ASSERT_TRUE(db.search(b, room, "%ж").empty());
    EXPECT_THROW(db.post(b, 1, "reply", "id", id), UserError);
    const int response = db.post(b, room, "reply", "id", id).at("id");
    ASSERT_TRUE(db.history(room).back().at("reply") == id);
    ASSERT_TRUE(db.react(b, id, "🦊").at("reactions").at("🦊") == Json::array({b}));
    ASSERT_TRUE(db.react(a, id, "🦊").at("reactions").at("🦊") == Json::array({a, b}));
    ASSERT_TRUE(db.react(b, id, "🦊").at("reactions").at("🦊") == Json::array({a}));
    ASSERT_TRUE(db.react(a, id, "🦊").at("reactions").empty());
    EXPECT_THROW(db.edit(b, id, "edit"), UserError);
    EXPECT_THROW(db.erase(b, id), UserError);
    EXPECT_THROW(db.edit(a, id, ""), UserError);
    ASSERT_TRUE(db.edit(a, id, "edit").at("edited") == true);
    ASSERT_TRUE(db.search(a, room, "Ёж").empty());
    ASSERT_TRUE(db.pin(id).at("pinned") == true);
    ASSERT_TRUE(db.pins(room).at(0).at("body") == "edit");
    ASSERT_TRUE(db.pin(id).at("pinned") == false);
    ASSERT_TRUE(db.pins(room).empty());
    db.pin(id);
    db.setRole(c, "admin");
    ASSERT_TRUE(db.erase(c, id).at("channel") == room);
    ASSERT_TRUE(db.pins(room).empty());
    EXPECT_THROW(db.pin(id), UserError);
    EXPECT_THROW(db.react(b, id, "👍"), UserError);
    EXPECT_THROW(db.post(a, room, body, "id", 0), UserError);
    EXPECT_THROW(db.post(a, room, body, "new", id), UserError);
    ASSERT_TRUE(db.history(room).size() == 1);
    ASSERT_TRUE(db.history(room).at(0).at("reply") == id);
    db.erase(a, response);
    ASSERT_TRUE(db.channels().back().at("last") == 0);

    for (int i = 0; i < 55; ++i) {
        auto m = db.post(a, room, "Сообщение " + std::to_string(i), "n" + std::to_string(i), 0);
        if (i == 5) {
            db.react(a, m.at("id"), "👍");
            db.react(b, m.at("id"), "👍");
        }
    }
    const auto page = db.history(room);
    ASSERT_TRUE(page.size() == 50);
    ASSERT_TRUE(page.front().at("body") == "Сообщение 5");
    ASSERT_TRUE(page.back().at("body") == "Сообщение 54");
    ASSERT_TRUE(page.front().at("reactions").at("👍").size() == 2);
    ASSERT_TRUE(db.search(b, room, "ОБЩЕН") == page);
    const auto older = db.history(room, page.front().at("id"));
    ASSERT_TRUE(older.size() == 5);
    ASSERT_TRUE(older.front().at("body") == "Сообщение 0");
    ASSERT_TRUE(older.back().at("body") == "Сообщение 4");
}

TEST(Store, PrivateChannelsAndFiles) {
    SqliteStore db(":memory:");
    const int owner = db.addUser("Owner", "x");
    const int b = db.addUser("Боря", "x");
    const int c = db.addUser("Саша", "x");
    db.setRole(c, "admin");
    EXPECT_THROW(db.openDM(b, b), UserError);
    EXPECT_THROW(db.openDM(b, 12345), UserError);
    const auto dm = db.openDM(b, c);
    const int channel = dm.at("id");
    ASSERT_TRUE(dm.at("peer") == c && dm.at("name") == "Саша");
    ASSERT_TRUE(db.openDM(c, b).at("id") == channel);
    ASSERT_TRUE(db.channelsFor(c).back().at("peer") == b);
    ASSERT_TRUE(db.channelsFor(owner) == db.channels());
    ASSERT_TRUE(db.isDM(channel) && !db.canRead(owner, channel));
    ASSERT_TRUE(db.canRead(b, channel) && db.canRead(c, channel));
    EXPECT_THROW(db.renameChannel(channel, "Публичный"), UserError);
    EXPECT_THROW(db.deleteChannel(channel), UserError);
    ASSERT_TRUE(db.openDM(c, b).at("id") == channel);

    const Json file = {{"name", "фото.png"}, {"type", "image/png"}, {"size", 123}, {"id", "abc"}};
    const int id = db.post(b, channel, "", "n", 0, file).at("id");
    ASSERT_TRUE(db.post(b, channel, "", "n", 0, file).at("id") == id);
    EXPECT_THROW(db.post(b, channel, "", "other", 0, file), UserError);
    ASSERT_TRUE(db.channelOf(id) == channel);
    ASSERT_TRUE(db.history(channel).at(0).at("file") == file);
    ASSERT_TRUE(db.hasFile(b, "abc") && db.hasFile(c, "abc") && !db.hasFile(owner, "abc"));
    EXPECT_THROW(db.post(owner, channel, "test", "n", 0), UserError);
    EXPECT_THROW(db.search(owner, channel, "test"), UserError);
    EXPECT_THROW(db.react(owner, id, "👍"), UserError);
    EXPECT_THROW(db.erase(owner, id), UserError);
    EXPECT_THROW(db.erase(c, id), UserError);
    db.edit(b, id, "caption");
    ASSERT_TRUE(db.edit(b, id, "").at("file") == file);
    ASSERT_TRUE(db.erase(b, id).at("file") == file);
    ASSERT_TRUE(!db.hasFile(b, "abc"));
}

TEST(Store, ChannelLifecycle) {
    SqliteStore db(":memory:");
    ASSERT_TRUE(db.voiceRooms() ==
                Json::array({{{"id", -1}, {"name", "Гостиная"}}, {{"id", -2}, {"name", "В игре"}}}));
    EXPECT_THROW(db.addVoiceRoom("ГОСТИНАЯ"), UserError);
    EXPECT_THROW(db.addVoiceRoom("  "), UserError);
    EXPECT_THROW(db.renameChannel(-1, "в иГРе"), UserError);
    EXPECT_THROW(db.renameChannel(1, "ИГРЫ"), UserError);
    for (int id : {0, 123, -123}) {
        EXPECT_THROW(db.renameChannel(id, "Тест"), UserError);
        EXPECT_THROW(db.deleteChannel(id), UserError);
    }
    db.renameChannel(1, "Общий");
    db.renameChannel(-1, "Чайная");
    ASSERT_TRUE(db.channels().at(0).at("name") == "Общий");
    ASSERT_TRUE(db.voiceRooms().at(0).at("name") == "Чайная");
    for (int i = 3; i <= 24; ++i)
        ASSERT_TRUE(db.addVoiceRoom("Комната " + std::to_string(i)).at("id") == -i);
    EXPECT_THROW(db.addVoiceRoom("Лишняя"), UserError);
    ASSERT_TRUE(db.deleteChannel(-24) == Json::array());
    ASSERT_TRUE(db.addVoiceRoom("Ещё одна").at("id") == -25);
}

void sql(const std::string& path, const char* script) {
    sqlite3* db = nullptr;
    ASSERT_TRUE(sqlite3_open(path.c_str(), &db) == SQLITE_OK);
    const int status = sqlite3_exec(db, script, nullptr, nullptr, nullptr);
    sqlite3_close(db);
    ASSERT_TRUE(status == SQLITE_OK);
}

TEST(Store, MigrationRollbackAndRestart) {
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() / ("krug-store-" + std::to_string(std::random_device{}()));
    ASSERT_TRUE(fs::create_directory(dir));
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
        ASSERT_TRUE(db.users().size() == 2 && !db.isBanned(1));
        ASSERT_TRUE(db.voiceRooms().size() == 2 && db.channels().size() == 3);
        db.saveSession(1, "test", 100);
        db.saveSession(2, "blocked", 100);
        db.deleteChannel(-1);
        db.renameChannel(-2, "Кино");
        db.renameChannel(1, "Лобби");
        db.deleteChannel(2);
        db.deleteChannel(3);
        EXPECT_THROW(db.deleteChannel(1), UserError); // A DM is not a public channel.
        channel = db.addChannel("Временный").at("id");
        ASSERT_TRUE(channel > 6);
        const int first = db.post(1, channel, "", "a", 0, {{"id", "photo"}}).at("id");
        ASSERT_TRUE(first > 43);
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
        ASSERT_TRUE(rolledBack && db.history(channel) == history);
        sql(path, "DROP TRIGGER fail_delete;");
        ASSERT_TRUE(db.deleteChannel(channel) == Json::array({"photo", "sound"}));
        ASSERT_TRUE(!db.hasFile(1, "photo") && !db.hasFile(2, "sound"));
        EXPECT_THROW(db.history(channel), UserError);
        EXPECT_THROW(db.channelOf(latest), UserError);
        db.setBanned(2, true);
    }
    {
        SqliteStore db(path);
        ASSERT_TRUE(db.lookupSession("test", 99) == 1);
        ASSERT_TRUE(db.credentials("антон").second == "hash");
        ASSERT_TRUE(db.channels().size() == 1 && db.channels().at(0).at("name") == "Лобби");
        ASSERT_TRUE(db.history(1).at(0).at("body") == "Привет");
        ASSERT_TRUE(db.history(6).at(0).at("body") == "Личное");
        ASSERT_TRUE(db.isBanned(2) && db.lookupSession("blocked", 99) == 0);
        db.setBanned(2, false);
        ASSERT_TRUE(db.lookupSession("blocked", 99) == 0);
        ASSERT_TRUE(db.voiceRooms() == Json::array({{{"id", -2}, {"name", "Кино"}}}));
        db.deleteChannel(-2);
        int c = db.addUser("Маша", "m");
        int dm = db.openDM(1, c).at("id");
        ASSERT_TRUE(dm > channel);
        ASSERT_TRUE(db.addChannel("игры").at("id") > dm);
        ASSERT_TRUE(db.post(1, 1, "Новый", "second", 0).at("id") > latest);
    }
    {
        SqliteStore db(path);
        ASSERT_TRUE(db.voiceRooms().empty());
        ASSERT_TRUE(db.addVoiceRoom("В игре").at("id") == -3);
    }
    fs::remove_all(dir);
}
