#include "store.hpp"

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
    Store db(":memory:");
    CHECK(db.users().empty());
    const int first = db.addUser("ЁЖик-Ya", "hash");
    CHECK(db.credentials("ёжиК-YA") == std::make_pair(first, std::string("hash")));
    CHECK(db.credentials("Нет такого").first == 0);
    CHECK(db.users().front().size() == 3);
    CHECK(db.users().front().at("role") == "owner");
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
    Store db(":memory:");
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
    Store db(":memory:");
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

void restart() {
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() / ("krug-store-" + std::to_string(std::random_device{}()));
    CHECK(fs::create_directory(dir));
    const auto path = (dir / "store.db").string();
    {
        Store db(path);
        const int user = db.addUser("Антон", "hash");
        db.saveSession(user, "test", 100);
        db.post(user, 1, "Привет", "id", 0);
    }
    {
        Store db(path);
        CHECK(db.lookupSession("test", 99) == 1);
        CHECK(db.credentials("антон").second == "hash");
        CHECK(db.channels().size() == 3);
        CHECK(db.history(1).at(0).at("body") == "Привет");
    }
    fs::remove_all(dir);
}

int main() {
    try {
        accounts();
        chat();
        directMessages();
        restart();
        std::cout << "Store tests passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
