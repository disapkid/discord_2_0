#include "support/process.hpp"
#include "application/ports.hpp"
#include "application/protocol.hpp"
#include <gtest/gtest.h>
#include <httplib.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <future>
#include <map>
#include <mutex>
#include <thread>

namespace {
using namespace test;
using namespace std::chrono_literals;
using std::string;
using Socket = httplib::ws::WebSocketClient;
using Client = httplib::Client;

int freePort() {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof(addr);
    const bool ok = bind(fd, reinterpret_cast<sockaddr*>(&addr), size) == 0 &&
                    getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &size) == 0;
    close(fd);
    if (!ok)
        throw std::runtime_error("Cannot allocate a loopback port");
    return ntohs(addr.sin_port);
}

string prefix(int id) {
    string result;
    for (int i = 0; i < 4; ++i)
        result.push_back(char((unsigned(id) >> (8 * i)) & 255));
    return result;
}

Json findItem(const Json& list, const Json& match) {
    for (const auto& entry : list) {
        bool ok = true;
        for (auto it = match.begin(); it != match.end(); ++it)
            if (!entry.contains(it.key()) || entry.at(it.key()) != it.value())
                ok = false;
        if (ok)
            return entry;
    }
    return {};
}

struct Server {
    TempDir tmp;
    const string invite = identity::token(), password = identity::token();
    const fs::path db = tmp.path / "test.sqlite";
    string origin;
    std::unique_ptr<Process> process;

    void start(string mode = "open", const Args& extra = {}) {
        process.reset();
        const string port = std::to_string(freePort());
        origin = "http://127.0.0.1:" + port;
        Args args{"/usr/bin/env", "-i", "KRUG_PORT=" + port, "KRUG_DB=" + db.string(),
                  "KRUG_INVITE=" + invite, "KRUG_REGISTRATION=" + mode};
        args.insert(args.end(), extra.begin(), extra.end());
        args.emplace_back(KRUG_TEST_SERVER);
        process = std::make_unique<Process>(tmp.path, args);
        auto deadline = std::chrono::steady_clock::now() + 10s;
        while (std::chrono::steady_clock::now() < deadline) {
            const auto health = Client(origin).Get("/health");
            if (health && health->status == 200) {
                EXPECT_EQ(health->get_header_value("X-Krug"), "1");
                return;
            }
            std::this_thread::sleep_for(30ms);
        }
        throw std::runtime_error("Loopback server startup timed out: " + read(tmp.path / "process.log"));
    }
    httplib::Headers headers(const string& cookie) const { return {{"Origin", origin}, {"Cookie", cookie}}; }
    string get(const string& path, const string& cookie = "", int status = 200) const {
        auto response = Client(origin).Get(path, headers(cookie));
        if (!response)
            throw std::runtime_error("GET failed: " + path);
        EXPECT_EQ(response->status, status) << path;
        return response->body;
    }
    string auth(const string& name, bool create = true, int expected = 200, string pass = "") const {
        Json request = {{"name", name}, {"password", pass.empty() ? password : pass}};
        if (create)
            request["invite"] = invite;
        auto reply = Client(origin).Post(create ? "/api/register" : "/api/login", headers(""), request.dump(),
                                         "application/json");
        if (!reply)
            throw std::runtime_error("Authentication did not return an HTTP response");
        if (expected)
            EXPECT_EQ(reply->status, expected);
        else
            EXPECT_TRUE(reply->status == 200 || reply->status == 403);
        if (reply->status != 200)
            return {};
        auto cookie = reply->get_header_value("Set-Cookie");
        EXPECT_NE(cookie.find("HttpOnly"), string::npos);
        return cookie.substr(0, cookie.find(';'));
    }
    void rejectWrongInvite() const {
        const Json wrong = {{"name", "Ира"}, {"password", password}, {"invite", "wrong"}};
        auto bad = Client(origin).Post("/api/register", headers(""), wrong.dump(), "application/json");
        ASSERT_TRUE(bad);
        EXPECT_EQ(bad->status, 403);
    }
    string url(bool video = false) const { return "ws" + origin.substr(4) + (video ? "/video" : "/ws"); }
};

struct Peer {
    const Server& server;
    string cookie;
    std::unique_ptr<Socket> chat, video;
    Json hello;
    int id;

    Peer(const Server& server, string cookie) : server(server), cookie(cookie), chat(connect(false)) {
        hello = wait("hello");
        id = hello.at("me");
        for (auto field : {"screenWatch", "screenRepair", "screenAudio"})
            EXPECT_EQ(hello.at(field), true);
        EXPECT_TRUE(hello.at("voiceRooms").is_array());
        for (const auto& user : hello.at("users"))
            EXPECT_TRUE(user.at("banned").is_boolean());
    }
    std::unique_ptr<Socket> connect(bool media) {
        auto socket = std::make_unique<Socket>(server.url(media), server.headers(cookie));
        socket->set_read_timeout(6);
        socket->set_write_timeout(6);
        if (!socket->connect())
            throw std::runtime_error("WebSocket upgrade failed");
        return socket;
    }
    void attach() {
        auto next = connect(true);
        ASSERT_TRUE(next->send(hello.at("videoKey").get<string>()));
        string data;
        ASSERT_EQ(next->read(data), httplib::ws::Text);
        ASSERT_EQ(data, "ready");
        video = std::move(next);
    }
    void send(const string& op, Json fields = Json::object()) {
        fields["type"] = op;
        if (!chat->send(fields.dump()))
            throw std::runtime_error("Cannot send " + op);
    }
    // Ordered replies are barriers: unexpected media or feedback cannot be silently consumed.
    Json wait(const string& op, const Json& match = {}) {
        for (int i = 0; i < 256; ++i) {
            string data;
            if (chat->read(data) != httplib::ws::Text)
                throw std::runtime_error("Expected text event " + op);
            auto event = Json::parse(data);
            const auto type = event.at("type").get<string>();
            if (type == op && (match.empty() || !findItem(event.at("users"), match).is_null()))
                return event;
            if (type != "users" && type != "channels" && type != "message" && type != "deleted")
                throw std::runtime_error("Expected " + op + " received " + type + " " +
                                         event.value("error", ""));
        }
        throw std::runtime_error("No matching " + op);
    }
    Json state(int user, Json fields) {
        fields["id"] = user;
        return wait("users", fields).at("users");
    }
    void voice(int room = -1, Json options = Json::object()) {
        options["active"] = room != 0;
        options["room"] = room;
        send("voice", options);
        options.erase("active");
        state(id, options);
    }
    void watch(Peer& host, Json viewers) {
        send("watch", {{"id", host.id}});
        host.state(host.id, {{"screenViewers", viewers}});
    }
    void reject(const string& op, Json fields = Json::object()) {
        send(op, fields);
        auto error = wait("error");
        EXPECT_EQ(error.at("op"), op);
        EXPECT_FALSE(error.at("error").empty());
    }
    Json history(int channel = 1, int before = 0) {
        send("history", {{"channel", channel}, {"before", before}});
        auto reply = wait("history");
        EXPECT_EQ(reply.at("channel"), channel);
        EXPECT_EQ(reply.at("before"), before);
        return reply.at("messages");
    }
    void binary(const string& data, bool stream = false) {
        auto& socket = stream ? video : chat;
        ASSERT_TRUE(socket);
        ASSERT_TRUE(socket->send(data.data(), data.size()));
    }
    void receive(const Peer& sender, const string& expected, bool stream = false) {
        string data;
        auto& socket = stream ? video : chat;
        ASSERT_TRUE(socket);
        auto result = socket->read(data);
        while (!stream && result == httplib::ws::Text && Json::parse(data).at("type") == "users")
            result = socket->read(data);
        ASSERT_EQ(result, httplib::ws::Binary);
        EXPECT_TRUE(data == prefix(sender.id) + expected) << "Unexpected sender or media payload";
    }
    void relay(Peer& viewer, const string& data) {
        binary(data, true);
        viewer.receive(*this, data, true);
    }
};

class Network : public testing::Test {
  protected:
    Server server;
    void SetUp() override { server.start(); }
    Json upload(Peer& sender, Peer& receiver, int channel) {
        const string content(8192, '\0');
        httplib::UploadFormDataItems fields = {{"channel", std::to_string(channel), "", ""},
                                               {"body", "Вложение", "", ""},
                                               {"reply", "0", "", ""},
                                               {"nonce", identity::token(), "", ""},
                                               {"file", content, "Тест.bin", "application/octet-stream"}};
        auto reply = Client(server.origin).Post("/api/files", server.headers(sender.cookie), fields);
        if (!reply || reply->status != 200)
            throw std::runtime_error("Attachment upload failed");
        auto msg = receiver.wait("message").at("message");
        EXPECT_EQ(msg.at("channel"), channel);
        EXPECT_EQ(msg.at("id"), Json::parse(reply->body).at("id"));
        EXPECT_EQ(msg.at("file").at("name"), "Тест.bin");
        const auto id = msg.at("file").at("id").get<string>();
        EXPECT_EQ(read(fs::path(server.db.string() + ".files") / id), content);
        EXPECT_EQ(server.get("/api/files/" + id, receiver.cookie), content);
        return msg;
    }
};

TEST_F(Network, OriginInvitationAndRevokedSession) {
    server.get("/api/me", "", 401);
    server.rejectWrongInvite();
    auto alice = server.auth("Ира");
    const auto bob = server.auth("Олег");
    server.auth("Ира", false, 401, "wrong-password");
    EXPECT_EQ(Json::parse(server.get("/api/invite", alice)).at("invite"), server.invite);
    server.get("/api/invite", bob, 403);
    EXPECT_EQ(Socket(server.url(), server.headers("invalid=1")).connect().status(), 401);
    EXPECT_EQ(
        Socket(server.url(), {{"Origin", "https://other.invalid"}, {"Cookie", alice}}).connect().status(),
        403);
    auto reply = Client(server.origin).Post("/api/logout", server.headers(alice), "{}", "application/json");
    ASSERT_TRUE(reply);
    EXPECT_EQ(reply->status, 200);
    server.get("/api/me", alice, 401);
    EXPECT_EQ(Socket(server.url(), server.headers(alice)).connect().status(), 401);
}

TEST_F(Network, DuplicateOriginAndUnknownUpgradesCannotBypassAccessChecks) {
    const auto cookie = server.auth("Ира");
    auto duplicate = server.headers(cookie);
    duplicate.emplace("oRiGin", server.origin);
    auto reply = Client(server.origin).Post("/api/logout", duplicate, "{}", "application/json");
    ASSERT_TRUE(reply);
    EXPECT_EQ(reply->status, 403);
    EXPECT_EQ(Socket(server.url(), duplicate).connect().status(), 403);
    EXPECT_EQ(Socket(server.url(true), duplicate).connect().status(), 403);
    EXPECT_EQ(Socket("ws" + server.origin.substr(4) + "/WS", server.headers(cookie)).connect().status(), 404);
    server.get("/api/me", cookie);
}

TEST_F(Network, HeaderLimitsCountRepeatedFieldsAndIncludeLineEndings) {
    auto check = [&](int count, int lineLength, int expected, bool conflictingLengths = false) {
        Client client(server.origin);
        client.set_header_writer([&](httplib::Stream& stream, httplib::Headers&) {
            httplib::Headers fields{{"Host", server.origin.substr(7)}};
            for (int i = 1; i < count; ++i)
                fields.emplace("X", string(lineLength - 5, 'a')); // "X: " plus CRLF
            if (conflictingLengths) {
                fields.emplace("Content-Length", "0");
                fields.emplace("content-length", "1");
            }
            return httplib::detail::write_headers(stream, fields);
        });
        auto response = client.Get("/health");
        ASSERT_TRUE(response);
        EXPECT_EQ(response->status, expected);
    };
    check(100, 6, 200);
    check(101, 6, 400);
    check(2, 8192, 200);
    check(2, 8193, 400);
    check(1, 0, 400, true);
    server.get("/health");
}

TEST_F(Network, PrivateResponsesAreNeverCachedAndWorkingDirectoryIsNotServed) {
    const auto cookie = server.auth("Ира");
    write(server.tmp.path / "index.html", server.invite);
    write(server.tmp.path / "private.txt", server.password);
    for (const auto* path : {"/", "/index.html", "/private.txt", "/test.sqlite"}) {
        auto body = server.get(path, cookie, 404);
        EXPECT_EQ(body.find(server.invite), string::npos);
        EXPECT_EQ(body.find(server.password), string::npos);
    }
    for (const auto* path : {"/health", "/api/me", "/api/invite", "/private.txt"}) {
        auto result = Client(server.origin).Get(path, server.headers(cookie));
        ASSERT_TRUE(result);
        EXPECT_EQ(result->get_header_value("Cache-Control"), "no-store");
        EXPECT_EQ(result->get_header_value("X-Content-Type-Options"), "nosniff");
    }
}

TEST_F(Network, ExternalOriginRequiresExactMatchAndSecureCookie) {
    const string origin = "https://chat.example.org:8443";
    server.start("open", {"KRUG_ORIGIN=" + origin});
    const auto body = Json{{"name", "Ира"}, {"password", server.password}, {"invite", server.invite}}.dump();
    auto rejected = Client(server.origin).Post("/api/register", server.headers(""), body, "application/json");
    ASSERT_TRUE(rejected);
    EXPECT_EQ(rejected->status, 403);
    auto ok = Client(server.origin).Post("/api/register", {{"Origin", origin}}, body, "application/json");
    ASSERT_TRUE(ok);
    ASSERT_EQ(ok->status, 200);
    const auto cookie = ok->get_header_value("Set-Cookie");
    EXPECT_NE(cookie.find("; Secure"), string::npos);
    EXPECT_NE(cookie.find("; HttpOnly"), string::npos);
    EXPECT_NE(cookie.find("; SameSite=Strict"), string::npos);
    const auto session = cookie.substr(0, cookie.find(';'));
    EXPECT_EQ(Socket(server.url(), server.headers(session)).connect().status(), 403);
    EXPECT_TRUE(Socket(server.url(), {{"Origin", origin}, {"Cookie", session}}).connect());
}

TEST_F(Network, MultipartPreservesLargeBinaryFilesAndRejectsInvalidText) {
    Peer peer(server, server.auth("Ира"));
    string data(768 * 1024, '\0');
    for (size_t i = 0; i < data.size(); ++i)
        data[i] = char(i % 256);
    httplib::UploadFormDataItems fields = {{"channel", "1", "", ""},
                                           {"nonce", identity::token(), "", ""},
                                           {"body", "\xff", "", ""},
                                           {"file", data, "Кадр.bin", "application/octet-stream"}};
    auto rejected = Client(server.origin).Post("/api/files", server.headers(peer.cookie), fields);
    ASSERT_TRUE(rejected);
    EXPECT_EQ(rejected->status, 400);
    EXPECT_TRUE(peer.history().empty());
    fields[2].content = "файл";
    auto saved = Client(server.origin).Post("/api/files", server.headers(peer.cookie), fields);
    ASSERT_TRUE(saved);
    ASSERT_EQ(saved->status, 200);
    const auto file = peer.wait("message").at("message").at("file");
    EXPECT_EQ(file.at("name"), "Кадр.bin");
    const auto path = "/api/files/" + file.at("id").get<string>();
    const auto download = Client(server.origin).Get(path, server.headers(peer.cookie));
    ASSERT_TRUE(download);
    EXPECT_EQ(download->status, 200);
    EXPECT_EQ(download->get_header_value("Content-Disposition"), "attachment");
    EXPECT_EQ(download->get_header_value("Cache-Control"), "no-store");
    EXPECT_TRUE(download->body == data);
}

TEST_F(Network, VideoRequiresKeyBeforeDeadlineAndLogoutClosesBothSockets) {
    Peer peer(server, server.auth("Ира"));
    auto pending = peer.connect(true);
    string data;
    EXPECT_EQ(pending->read(data), httplib::ws::Fail);
    ASSERT_NO_FATAL_FAILURE(peer.attach());
    auto reply =
        Client(server.origin).Post("/api/logout", server.headers(peer.cookie), "{}", "application/json");
    ASSERT_TRUE(reply);
    EXPECT_EQ(reply->status, 200);
    EXPECT_EQ(peer.video->read(data), httplib::ws::Fail);
    auto result = peer.chat->read(data);
    while (result == httplib::ws::Text)
        result = peer.chat->read(data);
    EXPECT_EQ(result, httplib::ws::Fail);
}

TEST(Registration, ClosedBootstrapAdmitsOnlyOneOwnerAndSurvivesRestart) {
    Server server;
    server.start("closed");
    server.rejectWrongInvite();
    auto first = std::async(std::launch::async, [&] { return server.auth("Анна", true, 0); });
    auto second = server.auth("Борис", true, 0);
    auto one = first.get();
    ASSERT_NE(one.empty(), second.empty());
    auto owner = one.empty() ? "Борис" : "Анна";
    auto member = one.empty() ? "Анна" : "Борис";
    {
        Peer peer(server, one.empty() ? second : one);
        server.get("/api/invite", peer.cookie, 403);
        ASSERT_EQ(peer.hello["users"].size(), 1u);
        EXPECT_EQ(peer.hello["users"][0]["role"], "owner");
    }
    server.start("closed");
    server.auth(owner, false);
    server.auth(member, true, 403);
    server.start();
    EXPECT_FALSE(server.auth(member).empty());
}

TEST_F(Network, ChatBroadcastPermissionsSearchAndPersistence) {
    string session;
    Json pinned;
    int channel = 0;
    {
        Peer a(server, server.auth("Ира")), b(server, server.auth("Олег")), c(server, server.auth("Сева")),
            d(server, server.auth("Лера"));
        session = a.cookie;
        const auto users = a.state(d.id, {{"online", true}});
        EXPECT_EQ(std::count_if(users.begin(), users.end(),
                                [](const Json& user) { return user.at("online").get<bool>(); }),
                  4);
        a.send("create", {{"name", "Новинки"}});
        for (auto peer : {&a, &b, &c, &d}) {
            auto list = peer->wait("channels").at("channels");
            const int id = findItem(list, {{"name", "Новинки"}}).at("id");
            if (channel)
                EXPECT_EQ(channel, id);
            channel = id;
        }
        const Json post = {{"channel", channel}, {"body", "Привет! 🚀"}, {"nonce", identity::token()}};
        a.send("post", post);
        auto message = a.wait("message").at("message");
        EXPECT_EQ(message["user"], a.id);
        EXPECT_EQ(message["body"], post.at("body"));
        for (auto peer : {&b, &c, &d})
            EXPECT_EQ(peer->wait("message").at("message"), message);
        a.send("post", post);
        EXPECT_EQ(a.history(channel), Json::array({message}));
        EXPECT_EQ(d.history(channel), Json::array({message}));
        EXPECT_TRUE(c.history().empty());
        const int mid = message["id"];
        b.reject("edit", {{"id", mid}, {"body", "Подмена"}});
        c.reject("delete", {{"id", mid}});
        EXPECT_EQ(b.history(channel), Json::array({message}));
        a.send("edit", {{"id", mid}, {"body", "Всем привет!"}});
        auto edited = d.wait("message").at("message");
        EXPECT_EQ(edited["id"], mid);
        EXPECT_EQ(edited["body"], "Всем привет!");
        c.send("react", {{"id", mid}, {"emoji", "👍"}});
        auto final = d.wait("message").at("message");
        EXPECT_EQ(final["reactions"]["👍"], Json::array({c.id}));
        b.send("post",
               {{"channel", channel}, {"reply", mid}, {"nonce", identity::token()}, {"body", "Привет!"}});
        auto reply = d.wait("message").at("message");
        EXPECT_EQ(reply["reply"], mid);
        EXPECT_EQ(d.history(channel, reply["id"]), Json::array({final}));
        b.send("delete", {{"id", reply["id"]}});
        EXPECT_EQ(d.wait("deleted").at("id"), reply["id"]);
        EXPECT_EQ(d.history(channel), Json::array({final}));
        b.reject("create", {{"name", "Без прав"}});
        c.reject("role", {{"id", c.id}, {"role", "admin"}});
        c.reject("pin", {{"id", mid}});
        a.send("role", {{"id", c.id}, {"role", "admin"}});
        c.state(c.id, {{"role", "admin"}});
        c.send("pin", {{"id", mid}});
        pinned = d.wait("message").at("message");
        EXPECT_TRUE(pinned.at("pinned"));
        c.send("pins", {{"channel", channel}});
        EXPECT_EQ(c.wait("pins").at("messages"), Json::array({pinned}));
        d.send("search", {{"channel", channel}, {"query", "ПРИВЕТ"}});
        EXPECT_EQ(d.wait("search").at("messages"), Json::array({pinned}));
        a.voice();
    }
    ASSERT_TRUE(fs::is_regular_file(server.db));
    server.start();
    server.get("/api/me", session);
    Peer current(server, server.auth("Ира", false));
    EXPECT_EQ(current.id, pinned["user"]);
    EXPECT_EQ(current.history(channel), Json::array({pinned}));
    for (const auto& user : current.hello["users"])
        EXPECT_FALSE(user.at("voice"));
}

TEST_F(Network, PrivateAttachmentPermissionsAndDelete) {
    Peer a(server, server.auth("Ира")), b(server, server.auth("Олег")), c(server, server.auth("Миша"));
    a.send("dm", {{"id", b.id}});
    const int dm = a.wait("channels").at("open");
    EXPECT_FALSE(findItem(b.wait("channels").at("channels"), {{"id", dm}, {"peer", a.id}}).is_null());
    c.reject("history", {{"channel", dm}});
    c.reject("voice", {{"room", dm}, {"active", true}});
    auto msg = upload(a, b, dm);
    auto url = "/api/files/" + msg.at("file").at("id").get<string>();
    server.get(url, "", 401);
    server.get(url, c.cookie, 404);
    a.send("delete", {{"id", msg["id"]}});
    EXPECT_EQ(b.wait("deleted").at("id"), msg["id"]);
    server.get(url, a.cookie, 404);
}

class CallTest : public Network {
  protected:
    std::unique_ptr<Peer> first, second, third, fourth;
    void SetUp() override {
        Network::SetUp();
        first = std::make_unique<Peer>(server, server.auth("Иван"));
        second = std::make_unique<Peer>(server, server.auth("Анна"));
        third = std::make_unique<Peer>(server, server.auth("Катя"));
        fourth = std::make_unique<Peer>(server, server.auth("Пётр"));
    }
    void attachAll() {
        for (auto* peer : {first.get(), second.get(), third.get(), fourth.get()})
            ASSERT_NO_FATAL_FAILURE(peer->attach());
    }
    void silent() {
        for (auto* peer : {first.get(), second.get(), third.get(), fourth.get()})
            peer->history();
    }
    const string sound = "KSA1" + string(3840, 's'), mic = string(960, 'm'), camera = "\1camera";
    const Json sharing = {{"screen", true}, {"camera", true}};
};

TEST_F(CallTest, BackloggedCameraDoesNotBlockOtherSocketsOrTheChat) {
    ASSERT_NO_FATAL_FAILURE(attachAll());
    first->voice(-1, sharing);
    second->voice();
    third->voice();
    // The third peer intentionally never drains its camera socket.
    for (int n = 0; n < 20; ++n) {
        const auto image = camera + string(512 * 1024, char(n));
        ASSERT_NO_FATAL_FAILURE(first->relay(*second, image));
    }
    third->history();
    second->history();
}

TEST_F(CallTest, VoiceMembershipMuteAndDeafen) {
    auto& a = *first;
    auto& b = *second;
    auto& c = *third;
    auto& d = *fourth;
    a.voice();
    b.voice();
    a.binary(mic);
    b.receive(a, mic);
    silent();
    c.voice();
    d.voice();
    b.binary(mic);
    for (auto peer : {&a, &c, &d})
        peer->receive(b, mic);
    a.voice(-1, {{"muted", true}});
    c.voice(-1, {{"muted", true}, {"deaf", true}});
    a.binary(mic);
    a.history();
    d.binary(mic);
    for (auto peer : {&a, &b})
        peer->receive(d, mic);
    c.history();
    d.voice(0);
    b.binary(mic);
    a.receive(b, mic);
    silent();
}

TEST_F(CallTest, SeparateRoomsAndCodecCapabilities) {
    auto& a = *first;
    auto& b = *second;
    auto& c = *third;
    auto& d = *fourth;
    ASSERT_NO_FATAL_FAILURE(attachAll());
    a.voice(-1, sharing);
    b.voice(-1, sharing);
    c.voice(-2, sharing);
    d.voice(-2, sharing);
    b.watch(a, {b.id});
    d.watch(c, {d.id});
    for (char kind : {1, 2}) {
        a.relay(b, kind + string(70000, 'a'));
        c.relay(d, char(3 - kind) + string(70000, 'c'));
    }
    const Json vp8 = {{"screenHD", true}, {"screenVP8", true}, {"screen", false}};
    b.voice(-1, vp8);
    auto packet = [](string codec, int key, int seq = 0) {
        return "\2" + codec + char(key) + prefix(seq) + "encoded";
    };
    // Camera packets provide an ordered barrier on the same video socket.
    a.binary(packet("KVP8", 1), true);
    a.relay(b, camera);
    Json sender = vp8;
    sender.update(sharing);
    a.voice(-1, sender);
    a.binary(packet("KVP8", 1).substr(0, 10), true);
    a.binary(packet("KVP8", 2), true);
    a.binary(packet("KH26", 1), true);
    a.relay(b, camera);
    sender["screenH264"] = true;
    a.voice(-1, sender);
    a.binary(packet("KH26", 1), true);
    a.relay(b, camera);
    Json receiver = vp8;
    receiver["screenH264"] = true;
    b.voice(-1, receiver);
    a.binary(packet("KH26", 1).substr(0, 10), true);
    a.binary(packet("KH26", 3), true);
    a.relay(b, camera);
    a.relay(b, packet("KH26", 1));
    a.relay(b, packet("KH26", 0, 1));
    b.voice(-1, vp8);
    a.state(b.id, {{"screenH264", false}});
    a.binary(packet("KH26", 1), true);
    a.relay(b, camera);
    for (int i = 0; i < 60; ++i) {
        a.relay(b, packet("KVP8", i == 0, 0x1234500 + i));
        if (i % 3 == 0)
            a.relay(b, camera);
    }
    b.voice(-1, {{"screenHD", false}, {"screenVP8", false}});
    a.binary(packet("KVP8", 1), true);
    a.relay(b, camera);
    a.relay(b, "\2jpeg");
    b.voice(-1, receiver);
    b.voice(0);
    const auto users = a.state(b.id, {{"voice", false}, {"screenHD", false}, {"screenVP8", false}});
    EXPECT_EQ(findItem(users, {{"id", a.id}}).at("screenViewers"), Json::array());
}

TEST_F(CallTest, SubscriptionSwitchDisconnectAndPrivateCall) {
    auto& a = *first;
    auto& b = *second;
    auto& c = *third;
    auto& d = *fourth;
    a.send("dm", {{"id", b.id}});
    const int dm = a.wait("channels").at("open");
    a.attach();
    c.attach();
    d.attach();
    a.voice(-1, sharing);
    b.voice();
    c.voice(-2, sharing);
    d.voice(-2);
    b.reject("watch", {{"id", a.id}});
    b.attach();
    a.reject("watch", {{"id", a.id}});
    b.reject("watch", {{"id", c.id}});
    b.reject("watch", {{"id", 9999}});
    b.reject("watch");
    auto cameraOnly = [&] {
        a.binary("\2private", true);
        a.relay(b, camera);
    };
    cameraOnly();
    b.watch(a, {b.id});
    auto audience = b.state(b.id, {{"screenViewers", Json::array()}});
    for (const auto& u : audience)
        if (u["id"] != b.id)
            EXPECT_FALSE(u.contains("screenViewers"));
    {
        Peer device(server, a.cookie);
        for (const auto& u : device.hello["users"])
            EXPECT_FALSE(u.contains("screenViewers"));
    }
    b.reject("watch", {{"id", c.id}});
    a.relay(b, "\2first");
    d.voice();
    d.watch(a, {b.id, d.id});
    c.voice(-1, sharing);
    b.watch(c, {b.id});
    a.state(a.id, {{"screenViewers", Json::array({d.id})}});
    cameraOnly();
    c.relay(b, "\2second");
    b.send("watch", {{"id", 0}});
    c.state(c.id, {{"screenViewers", Json::array()}});
    b.watch(c, {b.id});
    c.voice(-1, {{"screen", false}});
    b.reject("watch", {{"id", c.id}});
    c.voice(-1, sharing);
    d.voice(-2);
    auto empty = Json{{"screenViewers", Json::array()}};
    a.state(a.id, empty);
    d.voice();
    d.watch(a, {d.id});
    d.chat->close();
    a.state(a.id, empty);
    b.watch(a, {b.id});
    b.attach();
    a.state(a.id, empty);
    cameraOnly();
    b.watch(a, {b.id});
    b.video->close();
    a.state(a.id, empty);
    b.reject("watch", {{"id", a.id}});
    b.attach();
    b.watch(a, {b.id});
    a.video->close();
    a.state(a.id, {{"screen", false}, {"screenViewers", Json::array()}});
    a.attach();
    a.voice(-1, sharing);
    cameraOnly();
    b.voice(dm);
    EXPECT_EQ(a.wait("ring").at("channel"), dm);
    a.voice(dm, {{"screen", true}, {"screenAudio", true}});
    c.reject("watch", {{"id", a.id}});
    b.watch(a, {b.id});
    a.relay(b, "\2private-call");
    b.send("screenRepair", {{"id", a.id}});
    EXPECT_EQ(a.wait("screenRepair").size(), 1u);
    a.binary(sound);
    b.receive(a, sound);
    c.history();
    a.chat->close();
    b.state(a.id, {{"voice", false}, {"screen", false}});
    b.reject("watch", {{"id", a.id}});
}

TEST_F(CallTest, RepairTargetsSubscribedHostAndSharesItsBudget) {
    auto& a = *first;
    auto& b = *second;
    auto& c = *third;
    auto& d = *fourth;
    Peer other(server, a.cookie);
    ASSERT_NO_FATAL_FAILURE(attachAll());
    for (auto peer : {&a, &b, &c, &d})
        peer->voice(peer == &d ? -2 : -1,
                    {{"screen", peer == &a || peer == &c}, {"screenVP8", true}, {"screenH264", peer != &c}});
    const Json repair = {{"id", a.id}}, failed = {{"id", a.id}, {"h264Failed", true}};
    b.send("screenRepair", repair);
    d.send("screenRepair", failed);
    b.history();
    d.history();
    a.history();
    other.history();
    b.watch(a, {b.id});
    c.watch(a, {b.id, c.id});
    b.send("screenRepair");
    for (const Json& id : Json::array({0, c.id, std::to_string(a.id), double(a.id)}))
        b.send("screenRepair", {{"id", id}});
    b.send("screenRepair", {{"id", a.id}, {"h264Failed", "true"}});
    b.history();
    c.history();
    a.history();
    b.send("screenRepair", repair);
    b.send("screenRepair", failed);
    EXPECT_EQ(a.wait("screenRepair").size(), 1u);
    EXPECT_EQ(a.wait("screenRepair").at("h264Failed"), true);
    for (int i = 0; i < 40; ++i)
        b.send("screenRepair", repair);
    c.send("screenRepair", repair);
    b.history();
    c.history();
    a.history();
    d.history();
    other.history();
    b.watch(c, {b.id});
    b.send("screenRepair", {{"id", c.id}, {"h264Failed", true}});
    EXPECT_EQ(c.wait("screenRepair").size(), 1u);
    b.send("watch", {{"id", 0}});
    c.state(c.id, {{"screenViewers", Json::array()}});
    b.send("screenRepair", {{"id", c.id}});
    b.history();
    c.history();
    std::this_thread::sleep_for(1050ms);
    c.send("screenRepair", failed);
    EXPECT_EQ(a.wait("screenRepair").size(), 1u);
    other.history();
}

TEST_F(CallTest, StereoAudioRequiresSubscriptionAndIsIndependentFromMicrophone) {
    auto& a = *first;
    auto& b = *second;
    auto& c = *third;
    auto& d = *fourth;
    a.send("voice", {{"active", true}, {"screen", true}, {"screenAudio", true}});
    a.state(a.id, {{"voice", true}, {"screen", false}, {"screenAudio", false}});
    a.reject("voice", {{"active", true}, {"screenAudio", "yes"}});
    ASSERT_NO_FATAL_FAILURE(attachAll());
    b.voice();
    c.voice();
    d.voice(-2);
    const Json share = {{"screen", true}, {"screenAudio", true}, {"deaf", false}, {"muted", false}};
    a.voice(-1, share);
    auto muted = [&] {
        a.binary(sound);
        silent();
    };
    muted();
    b.watch(a, {b.id});
    for (const auto& malformed : {sound.substr(1), sound + "!", "BAD!" + sound.substr(4)})
        a.binary(malformed);
    a.binary(sound);
    b.receive(a, sound);
    silent();
    a.voice(-1, {{"screen", true}, {"screenAudio", true}, {"muted", true}});
    a.binary(mic);
    a.binary(sound);
    b.receive(a, sound);
    silent();
    a.voice(-1, {{"screen", true}, {"deaf", true}, {"screenAudio", false}});
    muted();
    a.voice(-1, {{"screen", true}, {"deaf", false}, {"screenAudio", false}});
    muted();
    a.voice(-1, share);
    b.voice(-1, {{"deaf", true}});
    muted();
    b.voice(-1, {{"deaf", false}});
    for (int i = 0; i < 50; ++i) {
        auto frame = sound;
        frame.back() = char(i);
        a.binary(frame);
        a.binary(mic);
        b.receive(a, frame);
        b.receive(a, mic);
        c.receive(a, mic);
    }
    silent();
    b.send("watch", {{"id", 0}});
    a.state(a.id, {{"screenViewers", Json::array()}});
    muted();
    b.watch(a, {b.id});
    a.voice(-1, {{"screen", false}, {"screenAudio", false}});
    muted();
    a.voice(-1, share);
    muted();
    b.watch(a, {b.id});
    b.video->close();
    a.state(a.id, {{"screenViewers", Json::array()}});
    muted();
    a.video->close();
    a.state(a.id, {{"screen", false}, {"screenAudio", false}});
}

TEST_F(CallTest, ChannelPermissionsBroadcastAndAttachmentCleanup) {
    auto& a = *first;
    auto& b = *second;
    auto& c = *third;
    auto& d = *fourth;
    a.send("role", {{"id", c.id}, {"role", "admin"}});
    c.state(c.id, {{"role", "admin"}});
    a.send("dm", {{"id", b.id}});
    const int dm = a.wait("channels").at("open");
    b.wait("channels");
    for (auto* peer : {&a, &c}) {
        peer->reject("renameChannel", {{"id", dm}, {"name", "Личный"}});
        peer->reject("deleteChannel", {{"id", dm}});
    }
    b.reject("createVoice", {{"name", "Без прав"}});
    for (int channel : {1, -1}) {
        b.reject("renameChannel", {{"id", channel}, {"name", "Без прав"}});
        b.reject("deleteChannel", {{"id", channel}});
    }
    c.send("create", {{"name", "Проект"}});
    const int channel = c.wait("channels").at("open");
    ASSERT_GT(channel, 0);
    for (auto* peer : {&a, &b, &d})
        EXPECT_EQ(peer->wait("channels").at("open"), 0);
    a.send("renameChannel", {{"id", channel}, {"name", "Проект 2"}});
    for (auto* peer : {&a, &b, &c, &d}) {
        auto list = peer->wait("channels").at("channels");
        EXPECT_FALSE(findItem(list, {{"id", channel}, {"name", "Проект 2"}}).is_null());
        EXPECT_EQ(!findItem(list, {{"id", dm}}).is_null(), peer == &a || peer == &b);
    }
    auto file = upload(b, d, channel).at("file").at("id").get<string>();
    c.send("deleteChannel", {{"id", channel}});
    for (auto* peer : {&a, &b, &c, &d})
        EXPECT_TRUE(findItem(peer->wait("channels").at("channels"), {{"id", channel}}).is_null());
    EXPECT_FALSE(fs::exists(fs::path(server.db.string() + ".files") / file));
    server.get("/api/files/" + file, b.cookie, 404);
    b.reject("history", {{"channel", channel}});
    a.reject("deleteChannel", {{"id", channel}});
}

TEST_F(CallTest, RemovingOccupiedRoomEndsCallsAndSubscriptions) {
    auto& a = *first;
    auto& b = *second;
    auto& c = *third;
    auto& d = *fourth;
    auto rooms = [&] {
        auto updated = a.wait("channels").at("voiceRooms");
        for (auto* peer : {&b, &c, &d})
            EXPECT_EQ(peer->wait("channels").at("voiceRooms"), updated);
        return updated;
    };
    a.send("role", {{"id", c.id}, {"role", "admin"}});
    c.state(c.id, {{"role", "admin"}});
    c.send("createVoice", {{"name", "Игровая"}});
    const int room = findItem(rooms(), {{"name", "Игровая"}}).at("id");
    EXPECT_LT(room, -2);
    a.send("renameChannel", {{"id", room}, {"name", "Совещание"}});
    EXPECT_FALSE(findItem(rooms(), {{"id", room}, {"name", "Совещание"}}).is_null());
    for (auto* peer : {&a, &b}) {
        peer->attach();
        peer->voice(room, {{"screen", true}, {"screenAudio", true}});
    }
    b.watch(a, {b.id});
    c.send("deleteChannel", {{"id", room}});
    EXPECT_TRUE(findItem(rooms(), {{"id", room}}).is_null());
    for (auto* peer : {&a, &b}) {
        peer->state(peer->id, {{"voice", false}, {"room", 0}, {"screen", false}, {"screenAudio", false}});
        peer->reject("voice", {{"active", true}, {"room", room}});
    }
    b.reject("watch", {{"id", a.id}});
    a.binary(mic);
    a.history();
    b.history();
    a.voice();
    b.voice();
    a.send("voice", {{"active", true}, {"screen", true}});
    a.state(a.id, {{"screen", true}, {"screenViewers", Json::array()}});
}

TEST_F(Network, DeletedVoiceRoomsStayDeletedOnRestart) {
    const auto session = server.auth("Иван");
    {
        Peer owner(server, session);
        ASSERT_EQ(owner.hello.at("voiceRooms").size(), 2u);
        for (int id : {-1, -2}) {
            owner.send("deleteChannel", {{"id", id}});
            EXPECT_TRUE(findItem(owner.wait("channels").at("voiceRooms"), {{"id", id}}).is_null());
        }
    }
    server.start();
    Peer owner(server, session);
    EXPECT_EQ(owner.hello.at("voiceRooms"), Json::array());
    owner.reject("voice", {{"active", true}, {"room", -1}});
}

TEST_F(Network, BanRevokesAllSessionsAndMediaAndSurvivesRestart) {
    const auto owner = server.auth("Иван");
    string fresh;
    int target = 0;
    {
        Peer a(server, owner), b(server, server.auth("Анна")), c(server, server.auth("Катя")),
            d(server, server.auth("Пётр"));
        Peer extra(server, server.auth("Пётр", false));
        target = d.id;
        a.send("role", {{"id", c.id}, {"role", "admin"}});
        c.state(c.id, {{"role", "admin"}});
        b.reject("ban", {{"id", target}, {"banned", true}});
        a.reject("ban", {{"id", a.id}, {"banned", true}});
        for (int id : {c.id, a.id})
            c.reject("ban", {{"id", id}, {"banned", true}});
        a.send("role", {{"id", b.id}, {"role", "admin"}});
        c.state(b.id, {{"role", "admin"}});
        c.reject("ban", {{"id", b.id}, {"banned", true}});
        c.reject("ban", {{"id", target}, {"banned", "true"}});
        a.attach();
        d.attach();
        a.voice(-1, {{"screen", true}});
        d.voice();
        d.watch(a, {target});
        c.send("ban", {{"id", target}, {"banned", true}});
        auto users = a.state(target, {{"banned", true}, {"online", false}, {"voice", false}});
        EXPECT_EQ(findItem(users, {{"id", a.id}}).at("screenViewers"), Json::array());
        for (auto* socket : {d.chat.get(), extra.chat.get(), d.video.get()}) {
            string data;
            auto result = socket->read(data);
            while (result == httplib::ws::Text)
                result = socket->read(data);
            EXPECT_EQ(result, httplib::ws::Fail);
        }
        for (const auto& cookie : {d.cookie, extra.cookie}) {
            server.get("/api/me", cookie, 401);
            EXPECT_EQ(Socket(server.url(), server.headers(cookie)).connect().status(), 401);
        }
        server.auth("Пётр", false, 403);
        server.auth("Пётр", false, 401, "wrong-password");
        a.reject("role", {{"id", target}, {"role", "admin"}});
        c.send("ban", {{"id", target}, {"banned", false}});
        a.state(target, {{"banned", false}, {"online", false}});
        for (const auto& cookie : {d.cookie, extra.cookie})
            server.get("/api/me", cookie, 401);
        fresh = server.auth("Пётр", false);
        server.get("/api/me", fresh);
        a.send("ban", {{"id", c.id}, {"banned", true}});
        a.state(c.id, {{"banned", true}, {"role", "admin"}, {"online", false}});
        b.reject("ban", {{"id", c.id}, {"banned", false}});
        a.send("ban", {{"id", c.id}, {"banned", false}});
        a.state(c.id, {{"banned", false}, {"role", "admin"}});
        a.send("ban", {{"id", target}, {"banned", true}});
        a.state(target, {{"banned", true}});
    }
    server.start();
    server.auth("Пётр", false, 403);
    server.get("/api/me", fresh, 401);
    Peer a(server, owner);
    a.send("ban", {{"id", target}, {"banned", false}});
    a.state(target, {{"banned", false}});
    server.auth("Пётр", false);
}

class LiveKit : public testing::Test {
  protected:
    Server server;
    const string secret = identity::token();
    const string url = "ws://127.0.0.1:7880";
    httplib::Server sfu;
    std::thread listener;
    std::mutex mutex;
    std::condition_variable changed;
    std::map<string, std::vector<string>> deletions;
    string failOnce;

    void SetUp() override {
        sfu.new_task_queue = [] { return new httplib::ThreadPool(2); };
        sfu.Post("/twirp/livekit.RoomService/DeleteRoom",
                 [this](const httplib::Request& req, httplib::Response& res) {
                     const auto room = Json::parse(req.body).at("room").get<string>();
                     const auto header = req.get_header_value("Authorization");
                     std::lock_guard lock(mutex);
                     auto& calls = deletions[room];
                     calls.push_back(header);
                     res.status = room == failOnce && calls.size() == 1 ? 503 : 200;
                     res.set_content("{}", "application/json");
                     changed.notify_all();
                 });
        const int port = sfu.bind_to_any_port("127.0.0.1");
        ASSERT_GT(port, 0);
        server.start("open",
                     {"KRUG_LIVEKIT_URL=" + url, "KRUG_LIVEKIT_KEY=test", "KRUG_LIVEKIT_SECRET=" + secret,
                      "KRUG_LIVEKIT_API=http://127.0.0.1:" + std::to_string(port)});
        listener = std::thread([this] { sfu.listen_after_bind(); });
        sfu.wait_until_ready();
    }

    void TearDown() override {
        server.process.reset();
        sfu.stop();
        if (listener.joinable())
            listener.join();
    }

    void expectDelete(const string& room, size_t minimum = 1) {
        std::unique_lock lock(mutex);
        ASSERT_TRUE(changed.wait_for(lock, 5s, [&] { return deletions[room].size() >= minimum; }));
        const auto header = deletions[room].back();
        lock.unlock();
        ASSERT_TRUE(header.rfind("Bearer ", 0) == 0);
        auto service = claimsFor(header.substr(7));
        EXPECT_LE(service.at("exp"), std::time(nullptr) + 30);
        EXPECT_EQ(service.at("video"), Json({{"roomCreate", true}}));
    }

    static void voice(Peer& peer, int room, Json options = Json::object()) {
        options["rtc"] = true;
        options["active"] = room != 0;
        options["room"] = room;
        peer.send("voice", options);
        peer.history();
    }

    static Json refresh(Peer& peer) {
        // Drain earlier presence events before checking this connection's reply.
        peer.history();
        peer.send("rtcRefresh");
        return peer.wait("users");
    }

    static string decode(string data) {
        std::replace(data.begin(), data.end(), '-', '+');
        std::replace(data.begin(), data.end(), '_', '/');
        const auto size = data.size() * 6 / 8;
        while (data.size() % 4)
            data += '=';
        string result(data.size(), '\0');
        if (EVP_DecodeBlock(reinterpret_cast<unsigned char*>(result.data()),
                            reinterpret_cast<const unsigned char*>(data.data()), data.size()) < 0)
            throw std::runtime_error("Invalid base64url");
        result.resize(size);
        return result;
    }

    Json claimsFor(const string& token) const {
        const auto first = token.find('.'), last = token.rfind('.');
        if (first >= last)
            throw std::runtime_error("Invalid JWT");
        EXPECT_EQ(Json::parse(decode(token.substr(0, first))).at("alg"), "HS256");
        unsigned char mac[EVP_MAX_MD_SIZE];
        unsigned size = 0;
        if (!HMAC(EVP_sha256(), secret.data(), secret.size(),
                  reinterpret_cast<const unsigned char*>(token.data()), last, mac, &size))
            throw std::runtime_error("HMAC failed");
        EXPECT_TRUE(decode(token.substr(last + 1)) == string(reinterpret_cast<char*>(mac), size));
        const auto claims = Json::parse(decode(token.substr(first + 1, last - first - 1)));
        EXPECT_EQ(claims.at("iss"), "test");
        const auto now = std::time(nullptr);
        EXPECT_LE(claims.at("nbf"), now);
        EXPECT_GT(claims.at("exp"), now);
        EXPECT_LE(claims.at("exp"), now + 120);
        return claims;
    }

    Json grant(const Peer& peer, const Json& entry) const {
        const auto claims = claimsFor(entry.at("token").get<string>());
        EXPECT_EQ(claims.at("sub"), std::to_string(peer.id));
        const auto& video = claims.at("video");
        EXPECT_EQ(video.at("roomJoin"), true);
        EXPECT_EQ(video.at("room"), entry.at("name"));
        EXPECT_FALSE(video.value("roomAdmin", false));
        EXPECT_FALSE(video.value("roomCreate", false));
        EXPECT_FALSE(video.value("roomList", false));
        EXPECT_EQ(video.at("canPublishData"), false);
        return video;
    }
};

TEST_F(LiveKit, DeleteRetiredScreenAndCallOnSfuAndRetryTransientFailure) {
    Peer a(server, server.auth("Ирина")), b(server, server.auth("Олег"));
    ASSERT_NO_FATAL_FAILURE(a.attach());
    ASSERT_NO_FATAL_FAILURE(b.attach());
    voice(a, -1, {{"screen", true}});
    voice(b, -1);
    b.watch(a, {b.id});
    const auto active = refresh(a).at("rtc");
    const auto call = active.at("call").at("name").get<string>();
    const auto screen = active.at("publish").at("name").get<string>();
    {
        std::lock_guard lock(mutex);
        failOnce = screen;
    }
    b.send("watch", {{"id", 0}});
    a.state(a.id, {{"screenViewers", Json::array()}});
    ASSERT_NO_FATAL_FAILURE(expectDelete(screen, 2));
    EXPECT_EQ(refresh(a).at("rtc").at("call").at("name"), call);
    {
        std::lock_guard lock(mutex);
        EXPECT_FALSE(deletions.count(call));
    }
    a.send("ban", {{"id", b.id}, {"banned", true}});
    a.state(b.id, {{"banned", true}});
    ASSERT_NO_FATAL_FAILURE(expectDelete(call));
    EXPECT_NE(refresh(a).at("rtc").at("call").at("name"), call);
}

TEST_F(LiveKit, IncrementalMuteAndCameraOnlyChangeTheRequestingPeerGrant) {
    Peer a(server, server.auth("Ирина")), b(server, server.auth("Олег")), c(server, server.auth("Кирилл"));
    ASSERT_NO_FATAL_FAILURE(c.attach());
    voice(a, -1);
    voice(b, -1);
    voice(c, -1, {{"rtcId", "first"}});
    const auto shared = refresh(a).at("rtc").at("call").at("name");
    voice(c, -1, {{"rtcId", "second"}, {"rtcUpdate", "first"}, {"muted", true}});
    const auto silent = refresh(c).at("rtc").at("call");
    EXPECT_EQ(silent.at("name"), shared);
    EXPECT_EQ(silent.at("sources"), Json::array());
    EXPECT_EQ(grant(c, silent).at("canPublish"), false);
    voice(c, -1, {{"rtcId", "third"}, {"rtcUpdate", "second"}, {"camera", true}});
    const auto publishing = refresh(c).at("rtc").at("call");
    EXPECT_EQ(publishing.at("name"), shared);
    EXPECT_EQ(publishing.at("sources"), Json::array({"microphone", "camera"}));
    EXPECT_EQ(grant(c, publishing).at("canPublishSources"), publishing.at("sources"));
    for (auto* peer : {&a, &b}) {
        const auto stable = refresh(*peer).at("rtc").at("call");
        EXPECT_EQ(stable.at("name"), shared);
        EXPECT_EQ(stable.at("sources"), Json::array({"microphone"}));
    }
    voice(c, -1, {{"rtcId", "fourth"}, {"rtcUpdate", "first"}, {"muted", true}});
    const auto replacement = refresh(a).at("rtc").at("call").at("name");
    EXPECT_NE(replacement, shared);
    voice(c, -2, {{"rtcId", "fifth"}, {"rtcUpdate", "fourth"}});
    EXPECT_NE(refresh(a).at("rtc").at("call").at("name"), replacement);
}

TEST_F(LiveKit, GrantsFollowConnectionRoomMuteAndBan) {
    Peer a(server, server.auth("Ирина")), b(server, server.auth("Олег")), other(server, a.cookie);
    ASSERT_EQ(a.hello.at("rtc"), true);
    ASSERT_NO_FATAL_FAILURE(a.attach());
    voice(a, -1, {{"camera", true}});
    const auto initial = refresh(a).at("rtc");
    EXPECT_EQ(initial.at("url"), url);
    EXPECT_EQ(initial.at("room"), -1);
    const auto av = grant(a, initial.at("call"));
    EXPECT_EQ(av.at("canPublish"), true);
    EXPECT_EQ(av.at("canSubscribe"), true);
    EXPECT_EQ(av.at("canPublishSources"), Json::array({"microphone", "camera"}));
    EXPECT_FALSE(refresh(other).contains("rtc"));
    other.reject("voice", {{"rtc", true}, {"active", true}, {"room", -1}});
    voice(b, -1);
    const auto joined = refresh(b).at("rtc").at("call");
    EXPECT_NE(initial.at("call").at("name"), joined.at("name"));
    EXPECT_EQ(joined.at("name"), refresh(a).at("rtc").at("call").at("name"));
    EXPECT_EQ(grant(b, joined).at("canPublishSources"), Json::array({"microphone"}));
    voice(b, -1, {{"muted", true}});
    const auto muted = refresh(b).at("rtc").at("call");
    EXPECT_NE(muted.at("name"), joined.at("name"));
    EXPECT_EQ(grant(b, muted).at("canPublish"), false);
    voice(b, -2);
    EXPECT_NE(refresh(a).at("rtc").at("call").at("name"), refresh(b).at("rtc").at("call").at("name"));
    voice(b, -1);
    const auto back = refresh(b).at("rtc").at("call");
    EXPECT_NE(back.at("name"), joined.at("name"));
    a.send("ban", {{"id", b.id}, {"banned", true}});
    a.state(b.id, {{"banned", true}});
    EXPECT_NE(refresh(a).at("rtc").at("call").at("name"), back.at("name"));
    voice(a, 0);
    const auto left = refresh(a);
    EXPECT_EQ(left.at("rtcRoom"), 0);
    EXPECT_FALSE(left.contains("rtc"));
}

TEST_F(LiveKit, OnlyCurrentSubscribersReceiveScreenGrants) {
    Peer a(server, server.auth("Ирина")), b(server, server.auth("Олег")), c(server, server.auth("Пётр"));
    for (auto* p : {&a, &b, &c}) {
        ASSERT_NO_FATAL_FAILURE(p->attach());
        voice(*p, -1, {{"screen", p == &a}, {"screenAudio", p == &a}});
    }
    EXPECT_FALSE(refresh(a).at("rtc").contains("publish"));
    b.watch(a, {b.id});
    const auto sender = refresh(a).at("rtc").at("publish");
    const auto viewer = refresh(b).at("rtc").at("watch");
    const auto outsider = refresh(c);
    EXPECT_FALSE(outsider.at("rtc").contains("watch"));
    EXPECT_EQ(outsider.dump().find(sender.at("name").get<string>()), string::npos);
    EXPECT_EQ(viewer.at("name"), sender.at("name"));
    EXPECT_EQ(viewer.at("host"), a.id);
    const auto pub = grant(a, sender);
    EXPECT_EQ(pub.at("canSubscribe"), false);
    EXPECT_EQ(pub.at("canPublish"), true);
    EXPECT_EQ(pub.at("canPublishSources"), Json::array({"screen_share", "screen_share_audio"}));
    const auto sub = grant(b, viewer);
    EXPECT_EQ(sub.at("canSubscribe"), true);
    EXPECT_EQ(sub.at("canPublish"), false);
    c.watch(a, {b.id, c.id});
    const auto shared = refresh(c).at("rtc").at("watch").at("name");
    b.send("watch", {{"id", 0}});
    a.state(a.id, {{"screenViewers", Json::array({c.id})}});
    EXPECT_FALSE(refresh(b).at("rtc").contains("watch"));
    const auto remaining = refresh(c).at("rtc").at("watch").at("name");
    EXPECT_NE(remaining, shared);
    voice(a, -1, {{"screen", true}});
    const auto videoOnly = refresh(a).at("rtc").at("publish");
    EXPECT_NE(videoOnly.at("name"), remaining);
    EXPECT_EQ(grant(a, videoOnly).at("canPublishSources"), Json::array({"screen_share"}));
    c.video->close();
    a.state(a.id, {{"screenViewers", Json::array()}});
    EXPECT_FALSE(refresh(a).at("rtc").contains("publish"));
}

TEST_F(LiveKit, ScreenH264RequiresPublisherAndEveryCurrentSubscriber) {
    Peer a(server, server.auth("Ирина")), b(server, server.auth("Олег")), c(server, server.auth("Пётр"));
    for (auto* p : {&a, &b, &c})
        ASSERT_NO_FATAL_FAILURE(p->attach());
    voice(a, -1, {{"screen", true}, {"screenVP8", true}, {"screenH264", true}, {"rtcH264", true}});
    voice(b, -1, {{"rtcH264", true}});
    voice(c, -1, {{"screenVP8", true}, {"screenH264", true}});
    b.watch(a, {b.id});
    const auto old = refresh(a).at("rtc");
    EXPECT_FALSE(old.at("call").contains("h264"));
    EXPECT_EQ(old.at("publish").at("h264"), false);
    EXPECT_EQ(refresh(b).at("rtc").at("watch").at("h264"), false);

    voice(a, -1, {{"screen", true}, {"rtcH264Send", true}});
    const auto first = refresh(a).at("rtc").at("publish");
    ASSERT_EQ(first.at("h264"), true);
    EXPECT_NE(first.at("name"), old.at("publish").at("name"));
    EXPECT_EQ(refresh(b).at("rtc").at("watch").at("h264"), true);
    c.watch(a, {b.id, c.id});
    const auto mixed = refresh(a).at("rtc").at("publish");
    EXPECT_NE(mixed.at("name"), first.at("name"));
    EXPECT_EQ(mixed.at("h264"), false);
    for (auto* viewer : {&b, &c}) {
        const auto watch = refresh(*viewer).at("rtc").at("watch");
        EXPECT_EQ(watch.at("name"), mixed.at("name"));
        EXPECT_EQ(watch.at("h264"), false);
    }
    b.send("rtcScreenFallback", {{"name", mixed.at("name")}});
    b.history();
    c.send("watch", {{"id", 0}});
    a.state(a.id, {{"screenViewers", Json::array({b.id})}});
    b.send("rtcScreenFallback", {{"name", first.at("name")}});
    const auto current = refresh(b).at("rtc");
    EXPECT_EQ(current.at("watch").at("h264"), true);
    EXPECT_NE(current.at("watch").at("name"), first.at("name"));
    EXPECT_EQ(current.at("call").at("name"), old.at("call").at("name"));
}

TEST_F(LiveKit, ScreenFallbackFromCurrentViewerOnlyRotatesTheAffectedScreen) {
    Peer a(server, server.auth("Ирина")), b(server, server.auth("Олег")), c(server, server.auth("Пётр"));
    for (auto* p : {&a, &b, &c}) {
        ASSERT_NO_FATAL_FAILURE(p->attach());
        voice(*p, -1, {{"screen", true}, {"rtcH264", true}, {"rtcH264Send", true}});
    }
    a.watch(b, {a.id});
    b.watch(a, {b.id});
    const auto before = refresh(a).at("rtc");
    const auto screen = before.at("publish").at("name").get<string>();
    ASSERT_EQ(before.at("publish").at("h264"), true);
    ASSERT_EQ(before.at("watch").at("h264"), true);
    c.send("rtcScreenFallback", {{"name", screen}});
    c.history();
    b.reject("rtcScreenFallback", {{"name", 42}});
    b.send("rtcScreenFallback", {{"name", before.at("call").at("name")}});
    EXPECT_EQ(refresh(b).at("rtc").at("watch").at("name"), screen);
    EXPECT_EQ(refresh(a).at("rtc").at("publish").at("name"), screen);

    b.send("rtcScreenFallback", {{"name", screen}});
    const auto host = a.wait("users").at("rtc");
    const auto viewer = b.wait("users").at("rtc");
    const auto replacement = host.at("publish").at("name");
    EXPECT_NE(replacement, screen);
    EXPECT_EQ(host.at("publish").at("h264"), false);
    EXPECT_EQ(viewer.at("watch").at("name"), replacement);
    EXPECT_EQ(viewer.at("watch").at("h264"), false);
    EXPECT_EQ(grant(a, host.at("publish")).at("canPublish"), true);
    EXPECT_EQ(grant(b, viewer.at("watch")).at("canPublish"), false);
    EXPECT_EQ(host.at("call").at("name"), before.at("call").at("name"));
    EXPECT_EQ(viewer.at("call").at("name"), before.at("call").at("name"));
    EXPECT_EQ(host.at("watch").at("name"), before.at("watch").at("name"));
    EXPECT_EQ(viewer.at("publish").at("name"), before.at("watch").at("name"));
    EXPECT_EQ(viewer.at("publish").at("h264"), true);
    ASSERT_NO_FATAL_FAILURE(expectDelete(screen));
    b.send("rtcScreenFallback", {{"name", screen}});
    EXPECT_EQ(refresh(b).at("rtc").at("watch").at("name"), replacement);
}

TEST_F(LiveKit, PublisherScreenFallbackLastsUntilScreenStops) {
    Peer a(server, server.auth("Ирина")), b(server, server.auth("Олег"));
    ASSERT_NO_FATAL_FAILURE(a.attach());
    ASSERT_NO_FATAL_FAILURE(b.attach());
    const Json publishing{{"screen", true}, {"rtcH264Send", true}};
    voice(a, -1, publishing);
    voice(b, -1, {{"rtcH264", true}});
    b.watch(a, {b.id});
    const auto first = refresh(a).at("rtc").at("publish");
    ASSERT_EQ(first.at("h264"), true);
    a.send("rtcScreenFallback", {{"name", first.at("name")}});
    const auto fallback = a.wait("users").at("rtc").at("publish");
    EXPECT_EQ(fallback.at("h264"), false);
    EXPECT_NE(first.at("name"), fallback.at("name"));
    b.send("watch", {{"id", 0}});
    a.state(a.id, {{"screenViewers", Json::array()}});
    voice(a, -1, publishing);
    b.watch(a, {b.id});
    EXPECT_EQ(refresh(b).at("rtc").at("watch").at("h264"), false);
    voice(a, -1, {{"rtcH264", true}});
    EXPECT_FALSE(refresh(b).at("rtc").contains("watch"));
    voice(a, -1, publishing);
    b.watch(a, {b.id});
    EXPECT_EQ(refresh(b).at("rtc").at("watch").at("h264"), true);
}

TEST_F(LiveKit, LegacyAndDeafUseWebSocketWithoutDuplicateMedia) {
    Peer a(server, server.auth("Ирина")), b(server, server.auth("Олег"));
    const string mic(960, 'a');
    voice(a, -1);
    b.voice();
    const auto mixed = refresh(a);
    EXPECT_FALSE(mixed.contains("rtc"));
    EXPECT_EQ(mixed.at("rtcRoom"), -1);
    a.binary(mic);
    b.receive(a, mic);
    voice(b, -1);
    const auto first = refresh(a).at("rtc").at("call").at("name");
    a.binary(mic);
    a.history();
    b.history();
    voice(b, -1, {{"deaf", true}});
    EXPECT_FALSE(refresh(a).contains("rtc"));
    EXPECT_FALSE(refresh(b).contains("rtc"));
    a.binary(mic);
    a.history();
    b.history();
    voice(b, -1);
    EXPECT_NE(refresh(a).at("rtc").at("call").at("name"), first);
}

TEST_F(LiveKit, OnlyCurrentVoiceRequestCanTriggerFallback) {
    Peer a(server, server.auth("Ирина")), b(server, server.auth("Олег"));
    voice(a, -1, {{"rtcId", "old"}});
    voice(b, -1, {{"rtcId", "other"}});
    voice(a, -2, {{"rtcId", "new"}});
    a.send("rtcFallback", {{"rtcId", "old"}});
    const auto current = refresh(a);
    EXPECT_EQ(current.at("rtcId"), "new");
    EXPECT_EQ(current.at("rtcRoom"), -2);
    EXPECT_EQ(current.at("rtc").at("room"), -2);
    a.reject("voice", {{"active", true}, {"rtc", true}, {"rtcId", string(37, 'x')}});
    EXPECT_EQ(refresh(a).at("rtcId"), "new");
    voice(a, -1, {{"rtcId", "back"}});
    a.send("rtcFallback", {{"rtcId", "back"}});
    const auto reply = a.wait("users");
    EXPECT_EQ(reply.at("rtcId"), "back");
    EXPECT_EQ(reply.at("rtcRoom"), -1);
    EXPECT_FALSE(reply.contains("rtc"));
    a.send("rtcFallback", {{"rtcId", "back"}});
    a.send("history", {{"channel", 1}});
    const auto repeated = a.wait("users");
    EXPECT_EQ(repeated.at("rtcId"), "back");
    EXPECT_FALSE(repeated.contains("rtc"));
    a.wait("history");
    const auto other = refresh(b);
    EXPECT_EQ(other.at("rtcId"), "other");
    EXPECT_FALSE(other.contains("rtc"));
    const string mic(960, 'x');
    b.binary(mic);
    a.receive(b, mic);
}

TEST_F(LiveKit, PrivateCallSecretsRotateOnReconnectAndStayPrivate) {
    Peer a(server, server.auth("Ирина")), b(server, server.auth("Олег")), c(server, server.auth("Пётр"));
    a.send("dm", {{"id", b.id}});
    const int dm = a.wait("channels").at("open");
    ASSERT_GT(dm, 0);
    b.wait("channels");
    voice(a, dm);
    b.wait("ring");
    voice(b, dm);
    const auto shared = refresh(a).at("rtc").at("call").at("name");
    EXPECT_EQ(refresh(b).at("rtc").at("call").at("name"), shared);
    c.reject("voice", {{"active", true}, {"rtc", true}, {"room", dm}});
    const auto denied = refresh(c);
    EXPECT_FALSE(denied.contains("rtc"));
    EXPECT_EQ(denied.dump().find(shared.get<string>()), string::npos);
    EXPECT_EQ(findItem(denied.at("users"), {{"id", a.id}}).at("room"), 0);
    b.chat->close();
    a.state(b.id, {{"voice", false}});
    EXPECT_NE(refresh(a).at("rtc").at("call").at("name"), shared);
    Peer reconnected(server, b.cookie);
    voice(reconnected, dm);
    const auto replacement = refresh(reconnected).at("rtc").at("call").at("name");
    EXPECT_NE(replacement, shared);
    EXPECT_EQ(refresh(a).at("rtc").at("call").at("name"), replacement);
}

} // namespace
