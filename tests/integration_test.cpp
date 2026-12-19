#include "support/process.hpp"
#include "application/ports.hpp"
#include "application/protocol.hpp"
#include "domain/udp_media.hpp"
#include "monocypher/monocypher.h"
#include <gtest/gtest.h>
#include <httplib.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <future>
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

    void start(string mode = "open", string udpPorts = "") {
        process.reset();
        const string port = std::to_string(freePort());
        origin = "http://127.0.0.1:" + port;
        Args cmd{"/usr/bin/env", "-i", "KRUG_PORT=" + port, "KRUG_DB=" + db.string(),
                 "KRUG_INVITE=" + invite, "KRUG_REGISTRATION=" + mode};
        if (!udpPorts.empty())
            cmd.push_back("KRUG_UDP_PORTS=" + udpPorts);
        cmd.push_back(KRUG_TEST_SERVER);
        process = std::make_unique<Process>(tmp.path, std::move(cmd));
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

TEST_F(Network, AdvertisesMultiPortUdpAndDropsUnauthenticatedDatagrams) {
    const auto session = server.auth("Иван");
    {
        Peer owner(server, session);
        ASSERT_TRUE(owner.hello.contains("udpPorts"));
        const auto& ports = owner.hello.at("udpPorts");
        ASSERT_TRUE(ports.is_array() && ports.size() == 2u);
        const int p0 = ports.at(0).get<int>();
        const int p1 = ports.at(1).get<int>();
        EXPECT_NE(p0, p1);
        EXPECT_GE(p0, 1024);
        EXPECT_LE(p0, 65535);
        EXPECT_GE(p1, 1024);
        EXPECT_LE(p1, 65535);
        EXPECT_EQ(owner.hello.at("udpId").get<string>().size(), 16u);
        EXPECT_EQ(owner.hello.at("udpKey").get<string>().size(), 64u);

        int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
        ASSERT_GE(fd, 0);
        timeval tv{};
        tv.tv_usec = 150000;
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        dst.sin_port = htons(static_cast<uint16_t>(p0));
        const string garbage = "KU" + string(60, '\x5a');
        ASSERT_EQ(::sendto(fd, garbage.data(), garbage.size(), 0, reinterpret_cast<const sockaddr*>(&dst),
                           sizeof dst),
                  static_cast<ssize_t>(garbage.size()));
        char reply[128]{};
        EXPECT_LT(::recvfrom(fd, reply, sizeof reply, 0, nullptr, nullptr), 0);
        ::close(fd);
    }
    server.start("open", "off");
    Peer owner(server, session);
    EXPECT_FALSE(owner.hello.contains("udpPorts"));
    EXPECT_FALSE(owner.hello.contains("udpKey"));
}

TEST_F(Network, OneWayUdpProbeKeepsVoiceOnWebSocketUntilConfirmed) {
    Peer a(server, server.auth("Иван")), b(server, server.auth("Анна"));
    a.voice();
    b.voice();
    a.state(b.id, {{"voice", true}});

    ASSERT_TRUE(b.hello.contains("udpPorts"));
    const auto port = static_cast<std::uint16_t>(b.hello.at("udpPorts").at(0).get<int>());
    const auto udpId = domain::udp::parseUdpId(b.hello.at("udpId").get<string>());
    ASSERT_TRUE(udpId.has_value());
    std::array<std::uint8_t, domain::udp::keySize> key{};
    ASSERT_TRUE(domain::udp::decodeHex(b.hello.at("udpKey").get<string>(), key.data(), key.size()));

    auto sealClient = [&](std::uint64_t counter, std::string_view plain) {
        string out(domain::udp::overhead + plain.size(), '\0');
        auto* bytes = reinterpret_cast<std::uint8_t*>(out.data());
        domain::udp::writeEnvelopeHeader(
            bytes, {domain::udp::Channel::Audio, domain::udp::Direction::ClientToServer, *udpId, counter});
        std::uint8_t nonce[domain::udp::nonceSize]{};
        domain::udp::buildNonce(nonce, bytes);
        crypto_aead_lock(bytes + domain::udp::overhead, bytes + domain::udp::headerSize, key.data(), nonce,
                         bytes, domain::udp::headerSize,
                         reinterpret_cast<const std::uint8_t*>(plain.data()), plain.size());
        return out;
    };
    auto openServer = [&](const std::uint8_t* raw, std::size_t size, string& plain) {
        const auto hdr = domain::udp::parseEnvelopeHeader(raw, size);
        if (!hdr || hdr->direction != domain::udp::Direction::ServerToClient ||
            hdr->channel != domain::udp::Channel::Audio || hdr->id != *udpId)
            return false;
        std::uint8_t nonce[domain::udp::nonceSize]{};
        domain::udp::buildNonce(nonce, raw);
        plain.resize(size - domain::udp::overhead);
        return crypto_aead_unlock(reinterpret_cast<std::uint8_t*>(plain.data()),
                                  raw + domain::udp::headerSize, key.data(), nonce, raw,
                                  domain::udp::headerSize, raw + domain::udp::overhead, plain.size()) == 0;
    };

    int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    ASSERT_GE(fd, 0);
    timeval tv{};
    tv.tv_sec = 2;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    dst.sin_port = htons(port);

    // Send authenticated C2S Ping probes without ever echoing serverToken (simulates S2C UDP drop).
    std::uint64_t counter = 1;
    const auto ping1 = sealClient(counter++, domain::udp::buildPing(0x11111111u, 0));
    ASSERT_EQ(::sendto(fd, ping1.data(), ping1.size(), 0, reinterpret_cast<const sockaddr*>(&dst),
                       sizeof dst),
              static_cast<ssize_t>(ping1.size()));
    std::uint8_t pongBuf[domain::udp::maxDatagram]{};
    const ssize_t pongLen = ::recvfrom(fd, pongBuf, sizeof pongBuf, 0, nullptr, nullptr);
    ASSERT_EQ(pongLen, 1191);
    string pongPlain;
    ASSERT_TRUE(openServer(pongBuf, static_cast<std::size_t>(pongLen), pongPlain));
    const auto pong = domain::udp::parseProbe(pongPlain, domain::udp::PacketType::Pong);
    ASSERT_TRUE(pong.has_value());
    EXPECT_EQ(pong->clientToken, 0x11111111u);
    ASSERT_NE(pong->serverToken, 0u);

    // Repeated unconfirmed probes must still keep downlink voice on WebSocket.
    const auto ping2 = sealClient(counter++, domain::udp::buildPing(0x22222222u, 0));
    ASSERT_EQ(::sendto(fd, ping2.data(), ping2.size(), 0, reinterpret_cast<const sockaddr*>(&dst),
                       sizeof dst),
              static_cast<ssize_t>(ping2.size()));
    const ssize_t pongLen2 = ::recvfrom(fd, pongBuf, sizeof pongBuf, 0, nullptr, nullptr);
    ASSERT_GT(pongLen2, 0);
    ASSERT_TRUE(openServer(pongBuf, static_cast<std::size_t>(pongLen2), pongPlain));
    const auto pong2 = domain::udp::parseProbe(pongPlain, domain::udp::PacketType::Pong);
    ASSERT_TRUE(pong2.has_value());
    ASSERT_NE(pong2->serverToken, 0u);

    const string voiceWs(960, 'w');
    a.binary(voiceWs);
    b.receive(a, voiceWs);

    // Once the client echoes serverToken in Ack, server confirms Ack and downlink voice switches to UDP.
    const auto ack = sealClient(counter++, domain::udp::buildAck(pong2->serverToken));
    ASSERT_EQ(::sendto(fd, ack.data(), ack.size(), 0, reinterpret_cast<const sockaddr*>(&dst), sizeof dst),
              static_cast<ssize_t>(ack.size()));
    std::uint8_t rxBuf[domain::udp::maxDatagram]{};
    const ssize_t ackLen = ::recvfrom(fd, rxBuf, sizeof rxBuf, 0, nullptr, nullptr);
    ASSERT_GT(ackLen, 0);
    string rxPlain;
    ASSERT_TRUE(openServer(rxBuf, static_cast<std::size_t>(ackLen), rxPlain));
    const auto serverAck = domain::udp::parseAck(rxPlain);
    ASSERT_TRUE(serverAck.has_value());
    EXPECT_EQ(*serverAck, pong2->serverToken);

    const string voiceUdp(960, 'u');
    a.binary(voiceUdp);
    const ssize_t rxLen = ::recvfrom(fd, rxBuf, sizeof rxBuf, 0, nullptr, nullptr);
    ASSERT_GT(rxLen, 0);
    ASSERT_TRUE(openServer(rxBuf, static_cast<std::size_t>(rxLen), rxPlain));
    const auto rxAudio = domain::udp::parseAudioPacket(rxPlain);
    ASSERT_TRUE(rxAudio.has_value());
    EXPECT_NE(rxAudio->callId, 0u);
    EXPECT_EQ(rxAudio->data, prefix(a.id) + voiceUdp);

    // Sending a fresh Ping(echoedToken=0) on a DIFFERENT server UDP port (simulating failover) must
    // immediately clear the confirmed endpoint and restore WebSocket downlink delivery.
    const auto secondPort = static_cast<std::uint16_t>(b.hello.at("udpPorts").at(1).get<int>());
    ASSERT_NE(secondPort, port);
    sockaddr_in dst2 = dst;
    dst2.sin_port = htons(secondPort);
    const auto resetPing = sealClient(counter++, domain::udp::buildPing(0x33333333u, 0));
    ASSERT_EQ(::sendto(fd, resetPing.data(), resetPing.size(), 0, reinterpret_cast<const sockaddr*>(&dst2),
                       sizeof dst2),
              static_cast<ssize_t>(resetPing.size()));
    const ssize_t pongLen3 = ::recvfrom(fd, pongBuf, sizeof pongBuf, 0, nullptr, nullptr);
    ASSERT_GT(pongLen3, 0);
    ASSERT_TRUE(openServer(pongBuf, static_cast<std::size_t>(pongLen3), pongPlain));
    const auto pong3 = domain::udp::parseProbe(pongPlain, domain::udp::PacketType::Pong);
    ASSERT_TRUE(pong3.has_value());
    EXPECT_EQ(pong3->clientToken, 0x33333333u);

    const string voiceWsAfterReset(960, 'r');
    a.binary(voiceWsAfterReset);
    b.receive(a, voiceWsAfterReset);
    ::close(fd);
}

TEST_F(Network, DelayedUdpVoiceFromPrivateCallIsDroppedInPublicRoom) {
    Peer a(server, server.auth("Иван")), b(server, server.auth("Анна")), c(server, server.auth("Катя"));
    a.send("dm", {{"id", b.id}});
    const int dm = a.wait("channels").at("open");

    a.send("voice", {{"active", true}, {"room", dm}});
    const auto dmUsers = a.state(a.id, {{"room", dm}, {"voice", true}});
    const auto selfDm = findItem(dmUsers, {{"id", a.id}});
    ASSERT_TRUE(selfDm.contains("callId"));
    const auto dmCallId = selfDm.at("callId").get<std::uint32_t>();
    ASSERT_NE(dmCallId, 0u);
    for (const auto& u : dmUsers)
        if (u["id"] != a.id)
            EXPECT_FALSE(u.contains("callId"));
    EXPECT_EQ(b.wait("ring").at("channel"), dm);
    b.voice(dm);
    c.voice(-1);

    // Switch Alice from the private DM call to public room -1 over /ws.
    a.send("voice", {{"active", true}, {"room", -1}});
    const auto pubUsers = a.state(a.id, {{"room", -1}, {"voice", true}});
    const auto pubCallId = findItem(pubUsers, {{"id", a.id}}).at("callId").get<std::uint32_t>();
    ASSERT_NE(pubCallId, 0u);
    ASSERT_NE(pubCallId, dmCallId);
    c.state(a.id, {{"room", -1}, {"voice", true}});

    const auto port = static_cast<std::uint16_t>(a.hello.at("udpPorts").at(0).get<int>());
    const auto udpId = domain::udp::parseUdpId(a.hello.at("udpId").get<string>());
    ASSERT_TRUE(udpId.has_value());
    std::array<std::uint8_t, domain::udp::keySize> key{};
    ASSERT_TRUE(domain::udp::decodeHex(a.hello.at("udpKey").get<string>(), key.data(), key.size()));

    auto sealClient = [&](std::uint64_t counter, std::string_view plain) {
        string out(domain::udp::overhead + plain.size(), '\0');
        auto* bytes = reinterpret_cast<std::uint8_t*>(out.data());
        domain::udp::writeEnvelopeHeader(
            bytes, {domain::udp::Channel::Audio, domain::udp::Direction::ClientToServer, *udpId, counter});
        std::uint8_t nonce[domain::udp::nonceSize]{};
        domain::udp::buildNonce(nonce, bytes);
        crypto_aead_lock(bytes + domain::udp::overhead, bytes + domain::udp::headerSize, key.data(), nonce,
                         bytes, domain::udp::headerSize,
                         reinterpret_cast<const std::uint8_t*>(plain.data()), plain.size());
        return out;
    };

    int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    ASSERT_GE(fd, 0);
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    dst.sin_port = htons(port);

    // Send a delayed UDP voice packet bearing the old DM callId followed by a new packet for public room -1.
    const string privateVoice(960, 'x');
    const string publicVoice(960, 'o');
    const auto oldDgram = sealClient(1, domain::udp::buildAudioPacket(dmCallId, privateVoice));
    const auto newDgram = sealClient(2, domain::udp::buildAudioPacket(pubCallId, publicVoice));
    ASSERT_EQ(::sendto(fd, oldDgram.data(), oldDgram.size(), 0, reinterpret_cast<const sockaddr*>(&dst),
                       sizeof dst),
              static_cast<ssize_t>(oldDgram.size()));
    std::this_thread::sleep_for(30ms);
    ASSERT_EQ(::sendto(fd, newDgram.data(), newDgram.size(), 0, reinterpret_cast<const sockaddr*>(&dst),
                       sizeof dst),
              static_cast<ssize_t>(newDgram.size()));

    // Carol in room -1 must only receive the public-room voice packet, never the delayed private one.
    c.receive(a, publicVoice);
    c.history();
    ::close(fd);
}

TEST_F(Network, VideoMtuBlackholeFallsBackToWebSocketKeepingWatch) {
    Peer a(server, server.auth("Иван")), b(server, server.auth("Анна"));
    a.attach();
    b.attach();
    a.voice(-1, {{"screen", true}, {"screenVP8", true}, {"screenH264", true}});
    b.voice(-1, {{"screenVP8", true}, {"screenH264", true}});
    b.watch(a, {b.id});

    const auto port = static_cast<std::uint16_t>(b.hello.at("udpPorts").at(0).get<int>());
    const auto udpId = domain::udp::parseUdpId(b.hello.at("udpId").get<string>());
    ASSERT_TRUE(udpId.has_value());
    std::array<std::uint8_t, domain::udp::keySize> key{};
    ASSERT_TRUE(domain::udp::decodeHex(b.hello.at("udpKey").get<string>(), key.data(), key.size()));

    auto sealClient = [&](std::uint64_t counter, std::string_view plain) {
        string out(domain::udp::overhead + plain.size(), '\0');
        auto* bytes = reinterpret_cast<std::uint8_t*>(out.data());
        domain::udp::writeEnvelopeHeader(
            bytes, {domain::udp::Channel::Video, domain::udp::Direction::ClientToServer, *udpId, counter});
        std::uint8_t nonce[domain::udp::nonceSize]{};
        domain::udp::buildNonce(nonce, bytes);
        crypto_aead_lock(bytes + domain::udp::overhead, bytes + domain::udp::headerSize, key.data(), nonce,
                         bytes, domain::udp::headerSize,
                         reinterpret_cast<const std::uint8_t*>(plain.data()), plain.size());
        return out;
    };
    auto openServer = [&](const std::uint8_t* raw, std::size_t size, string& plain) {
        const auto hdr = domain::udp::parseEnvelopeHeader(raw, size);
        if (!hdr || hdr->direction != domain::udp::Direction::ServerToClient ||
            hdr->channel != domain::udp::Channel::Video || hdr->id != *udpId)
            return false;
        std::uint8_t nonce[domain::udp::nonceSize]{};
        domain::udp::buildNonce(nonce, raw);
        plain.resize(size - domain::udp::overhead);
        return crypto_aead_unlock(reinterpret_cast<std::uint8_t*>(plain.data()),
                                  raw + domain::udp::headerSize, key.data(), nonce, raw,
                                  domain::udp::headerSize, raw + domain::udp::overhead, plain.size()) == 0;
    };

    int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    ASSERT_GE(fd, 0);
    timeval tv{};
    tv.tv_sec = 2;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    dst.sin_port = htons(port);

    // Confirm UDP video with full-size 1191-byte Ping/Pong probes matching a full video fragment.
    std::uint64_t counter = 1;
    const auto ping1 =
        sealClient(counter++, domain::udp::buildPing(0x10101010u, 0, domain::udp::videoProbePlainSize));
    ASSERT_EQ(ping1.size(), 1191u);
    ASSERT_EQ(::sendto(fd, ping1.data(), ping1.size(), 0, reinterpret_cast<const sockaddr*>(&dst),
                       sizeof dst),
              static_cast<ssize_t>(ping1.size()));
    std::uint8_t rxBuf[domain::udp::maxDatagram]{};
    const ssize_t pongLen = ::recvfrom(fd, rxBuf, sizeof rxBuf, 0, nullptr, nullptr);
    ASSERT_EQ(pongLen, 1191);
    string plain;
    ASSERT_TRUE(openServer(rxBuf, static_cast<std::size_t>(pongLen), plain));
    const auto pong = domain::udp::parseProbe(plain, domain::udp::PacketType::Pong);
    ASSERT_TRUE(pong.has_value());
    ASSERT_NE(pong->serverToken, 0u);

    const auto ack = sealClient(counter++, domain::udp::buildAck(pong->serverToken));
    ASSERT_EQ(::sendto(fd, ack.data(), ack.size(), 0, reinterpret_cast<const sockaddr*>(&dst), sizeof dst),
              static_cast<ssize_t>(ack.size()));
    const ssize_t ackLen = ::recvfrom(fd, rxBuf, sizeof rxBuf, 0, nullptr, nullptr);
    ASSERT_GT(ackLen, 0);
    ASSERT_TRUE(openServer(rxBuf, static_cast<std::size_t>(ackLen), plain));
    ASSERT_EQ(domain::udp::parseAck(plain), pong->serverToken);

    // Before MTU restriction, predicted screen keyframes arrive over UDP and populate RetransmitCache.
    const string keyFrame = string("\2KH26\1\x01\0\0\0", 10) + string(600, 'k');
    a.binary(keyFrame, true);
    const ssize_t fragLen = ::recvfrom(fd, rxBuf, sizeof rxBuf, 0, nullptr, nullptr);
    ASSERT_GT(fragLen, 0);
    ASSERT_TRUE(openServer(rxBuf, static_cast<std::size_t>(fragLen), plain));
    const auto frag = domain::udp::parseFragment(plain);
    ASSERT_TRUE(frag.has_value());
    EXPECT_EQ(frag->data, prefix(a.id) + keyFrame);

    // Unwatching must clear RetransmitCache so NACK for the old screen msgId gets no retransmission.
    b.send("watch", {{"id", 0}});
    a.state(a.id, {{"screenViewers", Json::array()}});
    const auto staleNack = sealClient(counter++, domain::udp::buildNack({frag->header.msgId, {0}}));
    ASSERT_EQ(::sendto(fd, staleNack.data(), staleNack.size(), 0, reinterpret_cast<const sockaddr*>(&dst),
                       sizeof dst),
              static_cast<ssize_t>(staleNack.size()));
    timeval shortTv{};
    shortTv.tv_usec = 150000;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &shortTv, sizeof shortTv);
    EXPECT_LT(::recvfrom(fd, rxBuf, sizeof rxBuf, 0, nullptr, nullptr), 0);
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);

    // Re-subscribe, then simulate MTU <= 1100 blackhole on S2C: full-size 1191-byte Pongs are dropped,
    // client resets with echoedToken=0; server must fall back to /video WS WITHOUT losing watch.
    b.watch(a, {b.id});
    const auto resetPing =
        sealClient(counter++, domain::udp::buildPing(0x20202020u, 0, domain::udp::videoProbePlainSize));
    ASSERT_EQ(::sendto(fd, resetPing.data(), resetPing.size(), 0, reinterpret_cast<const sockaddr*>(&dst),
                       sizeof dst),
              static_cast<ssize_t>(resetPing.size()));
    const ssize_t pongLen2 = ::recvfrom(fd, rxBuf, sizeof rxBuf, 0, nullptr, nullptr);
    ASSERT_EQ(pongLen2, 1191); // Would be dropped by >1100B MTU filter on S2C.

    const string wsFrame = string("\2KH26\1\x02\0\0\0", 10) + string(2400, 'w');
    a.binary(wsFrame, true);
    b.receive(a, wsFrame, true);
    ::close(fd);
}

} // namespace
