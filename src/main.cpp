#include "identity.hpp"
#include "outbox.hpp"
#include "store.hpp"
#include <algorithm>
#include <csignal>
#include <chrono>
#include <set>
#include <sys/stat.h>

namespace fs = std::filesystem;
using namespace std::chrono;
using namespace std::chrono_literals;
using Request = httplib::Request;
using Response = httplib::Response;
using Guard = std::lock_guard<std::mutex>;
using identity::env;
using std::string;

static int64_t now() {
    return std::time(nullptr);
}
static void answer(Response& res, Json json, int code = 200) {
    res.status = code;
    res.set_content(json.dump(), "application/json; charset=utf-8");
}
static void fail(Response& res, int code, const string& error) {
    answer(res, {{"error", error}}, code);
}
static string session(const Request& req) {
    std::istringstream input(req.get_header_value("Cookie"));
    string field;
    while (std::getline(input, field, ';')) {
        auto i = field.find_first_not_of(" \t");
        if (i != string::npos && field.compare(i, 13, "krug_session=") == 0 && field.size() == i + 77)
            return identity::digest(field.substr(i + 13));
    }
    return {};
}
static Json parse(const string& raw) {
    if (raw.size() > 16384)
        throw UserError("Слишком большой запрос.");
    return Json::parse(raw, [](int depth, Json::parse_event_t, Json&) {
        if (depth > 4)
            throw UserError("Неверная структура запроса.");
        return true;
    });
}
static int number(const Json& o, const char* key, int fallback = 0) {
    if (!o.contains(key))
        return fallback;
    const auto& n = o.at(key);
    if (!n.is_number_integer() || n < -100 || n > 2147483647)
        throw UserError("Неверный номер.");
    return n.get<int>();
}
static string text(const Json& o, const char* key) {
    return o.value(key, string{});
}

struct Rate {
    steady_clock::time_point start = steady_clock::now();
    int count = 0;
    bool allow(int maximum, seconds period = 1s) {
        auto t = steady_clock::now();
        if (t - start >= period) {
            start = t;
            count = 0;
        }
        return ++count <= maximum;
    }
};

struct Peer {
    Outbox& out;
    string sessionId;
    int id;
    string videoKey = identity::token();
    Outbox* video = nullptr;
    int room = 0;
    bool muted = false, deaf = false, camera = false, screen = false;
    bool screenHD = false, screenVP8 = false;
    Rate chat{}, audio{}, cameraFrames{}, screenFrames{};
    void send(const Json& json) { out.push(json.dump()); }
};

class Krug {
    std::mutex mutex;
    Store db;
    const string directory, invite, origin, name;
    const string registration = env("KRUG_REGISTRATION", "open");
    std::set<Peer*> peers;
    Rate auth{}, uploads{};
    static constexpr int expiry = 30 * 24 * 3600;

    string role(int user) {
        for (const auto& u : db.users())
            if (u["id"] == user)
                return u["role"];
        throw UserError("Нет такого участника.");
    }

    void check(int user, int channel) {
        if (!db.canRead(user, channel))
            throw UserError("Нет доступа к каналу.");
    }

    Json presence(int viewer) {
        auto users = db.users();
        for (auto& u : users) {
            Peer* active = nullptr;
            bool online = false;
            for (auto p : peers)
                if (p->id == u["id"] && !p->out.done()) {
                    online = true;
                    if (p->room < 0 || (p->room > 0 && db.canRead(viewer, p->room)))
                        active = p;
                }
            u["online"] = online;
            u["voice"] = active != nullptr;
            u["room"] = active ? active->room : 0;
            u["muted"] = active && active->muted;
            u["deaf"] = active && active->deaf;
            u["camera"] = active && active->camera;
            u["screen"] = active && active->screen;
            u["screenHD"] = active && active->screenHD;
            u["screenVP8"] = active && active->screenVP8;
        }
        return users;
    }

    void usersChanged() {
        for (auto* p : peers)
            p->send({{"type", "users"}, {"users", presence(p->id)}});
    }
    void channelsChanged(int channel, Peer* initiator = nullptr) {
        for (auto* p : peers)
            if (db.canRead(p->id, channel))
                p->send({{"type", "channels"},
                         {"channels", db.channelsFor(p->id)},
                         {"open", p == initiator ? channel : 0}});
    }
    void broadcast(int channel, const Json& event, Peer* skip = nullptr) {
        auto data = event.dump();
        for (auto* p : peers)
            if (p != skip && db.canRead(p->id, channel))
                p->out.push(data);
    }
    void message(const Json& m) { broadcast(m.at("channel"), {{"type", "message"}, {"message", m}}); }

    void discardSentVideo(const Peer& sender, int kind = 0) {
        if (!sender.room)
            return;
        for (auto* target : peers)
            if (target != &sender && target->room == sender.room && target->video)
                target->video->discardVideo(sender.id, kind);
    }

    void changeVoice(Peer& p, const Json& cmd) {
        int room = cmd.at("active").get<bool>() ? number(cmd, "room", -1) : 0;
        if (room < -2 || (room > 0 && !db.isDM(room)))
            throw UserError("Нет такой комнаты.");
        if (room > 0)
            check(p.id, room);
        for (auto* other : peers)
            if (room && other != &p && other->id == p.id && other->room && !other->out.done())
                throw UserError("Вы уже в звонке на другом устройстве.");
        bool muted = cmd.value("muted", false), deaf = cmd.value("deaf", false);
        bool camera = cmd.value("camera", false), screen = cmd.value("screen", false);
        bool screenHD = cmd.value("screenHD", false), screenVP8 = cmd.value("screenVP8", false);
        const bool ring = room > 0 && p.room != room;
        if (p.room != room) {
            discardSentVideo(p);
            if (p.video)
                p.video->discardVideo();
        } else {
            if (p.camera && !camera)
                discardSentVideo(p, 1);
            if (p.screen && (!screen || (p.screenVP8 && !screenVP8)))
                discardSentVideo(p, 2);
            if (p.video && p.screenVP8 && !screenVP8)
                p.video->discardVideo(0, 2);
        }
        p.room = room;
        p.deaf = room && deaf;
        p.muted = room && (muted || deaf);
        p.camera = room && p.video && camera;
        p.screen = room && p.video && screen;
        p.screenHD = room && screenHD;
        p.screenVP8 = room && screenVP8;
        usersChanged();
        if (ring)
            for (auto* other : peers) {
                if (other->id != p.id && other->room != room && db.canRead(other->id, room))
                    other->send({{"type", "ring"}, {"channel", room}, {"user", p.id}});
            }
    }

    void dispatch(Peer& p, const Json& cmd) {
        const auto type = text(cmd, "type");
        int ch = number(cmd, "channel"), id = number(cmd, "id");
        if (type == "voice")
            return changeVoice(p, cmd);
        if (type == "role") {
            if (role(p.id) != "owner")
                throw UserError("Только владелец назначает роли.");
            db.setRole(id, text(cmd, "role"));
            usersChanged();
        } else if (type == "create") {
            if (role(p.id) == "member")
                throw UserError("Только администраторы создают каналы.");
            channelsChanged(db.addChannel(text(cmd, "name")).at("id"), &p);
        } else if (type == "dm") {
            channelsChanged(db.openDM(p.id, id).at("id"), &p);
        } else if (type == "history" || type == "search" || type == "pins") {
            check(p.id, ch);
            int before = number(cmd, "before");
            auto query = text(cmd, "query");
            Json list = type == "history"  ? db.history(ch, before)
                        : type == "search" ? db.search(p.id, ch, query)
                                           : db.pins(ch);
            p.send(
                {{"type", type}, {"channel", ch}, {"before", before}, {"query", query}, {"messages", list}});
        } else if (type == "typing") {
            check(p.id, ch);
            broadcast(ch, {{"type", "typing"}, {"channel", ch}, {"user", p.id}}, &p);
        } else if (type == "post") {
            check(p.id, ch);
            message(db.post(p.id, ch, text(cmd, "body"), text(cmd, "nonce"), number(cmd, "reply")));
        } else {
            ch = db.channelOf(id);
            check(p.id, ch);
            if (type == "edit")
                message(db.edit(p.id, id, text(cmd, "body")));
            else if (type == "delete") {
                auto result = db.erase(p.id, id);
                if (result["file"].is_object()) {
                    std::error_code ec;
                    fs::remove(directory + "/" + text(result["file"], "id"), ec);
                    if (ec)
                        std::cerr << "Attachment removal failed: " << ec.message() << '\n';
                }
                broadcast(ch, {{"type", "deleted"}, {"channel", ch}, {"id", id}});
            } else if (type == "react") {
                static const std::set<string> emoji = {"👍", "❤️",  "😂", "🔥", "🎉",
                                                       "👀", "😢", "👎", "🚀", "✅"};
                auto reaction = text(cmd, "emoji");
                if (!emoji.count(reaction))
                    throw UserError("Неизвестная реакция.");
                message(db.react(p.id, id, reaction));
            } else if (type == "pin") {
                if (!db.isDM(ch) && role(p.id) == "member")
                    throw UserError("Закреплять могут только администраторы.");
                message(db.pin(id));
            } else
                throw UserError("Неизвестная команда.");
        }
    }

    void command(Peer& p, const string& raw) {
        string nonce, type;
        auto error = [&](string what) {
            p.send({{"type", "error"}, {"error", what}, {"nonce", nonce}, {"op", type}});
        };
        try {
            auto cmd = parse(raw);
            type = text(cmd, "type");
            nonce = text(cmd, "nonce");
            if (!p.chat.allow(35))
                throw UserError("Слишком много запросов. Подождите секунду.");
            dispatch(p, cmd);
        } catch (const UserError& e) {
            error(e.what());
        } catch (const Json::exception&) {
            error("Некорректная команда.");
        }
    }

    void relay(Peer& sender, string frame, bool video) {
        if (!sender.room)
            return;
        using Frame = VideoQueue::Frame;
        Frame encoding = Frame::Jpeg;
        int kind = 0;
        if (video) {
            if (frame.size() < 4 || frame.size() > 1024 * 1024)
                return;
            kind = frame[0];
            // Separate budgets leave headroom for jitter at 60 fps plus camera.
            if (kind == 1 && sender.camera) {
                if (!sender.cameraFrames.allow(30))
                    return;
            } else if (kind == 2 && sender.screen) {
                if (!sender.screenFrames.allow(80))
                    return;
                if (frame.compare(1, 4, "KVP8") == 0) {
                    // kind | KVP8 | key flag | uint32 LE sequence | encoded frame
                    if (!sender.screenVP8 || frame.size() <= 10 || (frame[5] != 0 && frame[5] != 1))
                        return;
                    encoding = frame[5] ? Frame::VP8Key : Frame::VP8Delta;
                }
            } else {
                return;
            }
        } else if (sender.muted || frame.size() != 960 || !sender.audio.allow(85))
            return;
        frame.insert(0, 4, '\0');
        for (int i = 0; i < 4; i++)
            frame[i] = char((unsigned(sender.id) >> (8 * i)) & 255U);
        // All recipients share a single immutable copy of the encoded image.
        const auto packet = video ? std::make_shared<const string>(std::move(frame)) : nullptr;
        for (auto* target : peers)
            if (target->room == sender.room && target != &sender) {
                if (video) {
                    if (target->video && (encoding == Frame::Jpeg || target->screenVP8))
                        target->video->pushVideo(sender.id, kind, packet, encoding);
                } else if (!target->deaf)
                    target->out.push(frame, true);
            }
    }

    void chatSocket(const Request& req, Socket& ws) {
        ws.set_read_timeout(1);
        Outbox out(ws);
        Peer p{out, session(req), 0};
        try {
            {
                Guard lock(mutex);
                p.id = db.lookupSession(p.sessionId, now());
                if (!p.id || peers.size() >= 24)
                    return;
                peers.insert(&p);
                p.send({{"type", "hello"},
                        {"me", p.id},
                        {"users", presence(p.id)},
                        {"name", name},
                        {"channels", db.channelsFor(p.id)},
                        {"videoKey", p.videoKey}});
                usersChanged();
            }
            int64_t recheck = now() + 5;
            string data;
            while (!out.done()) {
                auto r = ws.read(data);
                if (r == httplib::ws::Fail)
                    break;
                Guard lock(mutex);
                if (out.done())
                    break;
                if (now() >= recheck) {
                    if (!db.lookupSession(p.sessionId, now()))
                        break;
                    recheck = now() + 5;
                }
                if (r == httplib::ws::Binary)
                    relay(p, std::move(data), false);
                if (r == httplib::ws::Text)
                    command(p, data);
            }
        } catch (const std::exception& e) {
            std::cerr << "Chat: " << e.what() << '\n';
        }
        Guard lock(mutex);
        discardSentVideo(p);
        peers.erase(&p);
        if (p.video)
            p.video->stop();
        usersChanged();
    }

    void videoSocket(const Request& req, Socket& ws) {
        auto sid = session(req);
        ws.set_read_timeout(3);
        string key;
        if (ws.read(key) != httplib::ws::Text || key.size() != 64)
            return;
        ws.set_read_timeout(1);
        Outbox out(ws);
        // Look up by opaque key on each frame: the main socket may disappear at any time.
        auto lookup = [&]() -> Peer* {
            for (auto* p : peers)
                if (p->videoKey == key && p->sessionId == sid)
                    return p;
            return nullptr;
        };
        {
            Guard lock(mutex);
            auto* p = lookup();
            if (!p || p->out.done())
                return;
            if (p->video)
                p->video->stop();
            out.push("ready");
            p->video = &out;
        }
        try {
            string frame;
            while (!out.done()) {
                auto r = ws.read(frame);
                if (r == httplib::ws::Fail)
                    break;
                if (r != httplib::ws::Binary)
                    continue;
                Guard lock(mutex);
                auto* p = lookup();
                if (!p || p->video != &out || p->out.done())
                    break;
                relay(*p, std::move(frame), true);
            }
        } catch (const std::exception& e) {
            std::cerr << "Video: " << e.what() << '\n';
        }
        Guard lock(mutex);
        auto* p = lookup();
        if (p && p->video == &out) {
            p->video = nullptr;
            if (p->camera || p->screen) {
                discardSentVideo(*p);
                p->camera = p->screen = false;
                usersChanged();
            }
        }
    }

    // Called with the hub mutex. A fresh closed installation can still create
    // its first account (the owner) with the regular invitation.
    bool registrationClosed() { return registration == "closed" && !db.users().empty(); }

    void authenticate(const Request& req, Response& res, bool create) {
        const auto cmd = parse(req.body);
        const auto user = text(cmd, "name"), password = text(cmd, "password");
        std::pair<int, string> credentials;
        if (user.empty() || user.size() > 96 || password.size() > 256 ||
            std::count_if(password.begin(), password.end(),
                          [](unsigned char c) { return (c & 0xc0) != 0x80; }) < 8)
            throw UserError("Введите имя и пароль от 8 символов (до 256 байт).");
        {
            Guard lock(mutex);
            if (create && registrationClosed())
                return fail(res, 403, "Регистрация на сервере закрыта.");
            if (!auth.allow(40, 60s))
                return fail(res, 429, "Лимит входов. Повторите через минуту.");
            if (create && !identity::equal(invite, text(cmd, "invite")))
                return fail(res, 403, "Неверный код приглашения.");
            if (!create)
                credentials = db.credentials(user);
        }
        // Password derivation is intentionally outside the hub lock.
        auto hash = identity::passwordHash(password, credentials.first ? credentials.second.substr(0, 64)
                                                                       : identity::token());
        if (!create && (!credentials.first || !identity::equal(hash, credentials.second)))
            return fail(res, 401, "Неверное имя или пароль.");
        auto token = identity::token();
        Guard lock(mutex);
        // Another registration could have created the owner during PBKDF2.
        if (create && registrationClosed())
            return fail(res, 403, "Регистрация на сервере закрыта.");
        int uid = create ? db.addUser(user, hash) : credentials.first;
        db.saveSession(uid, identity::digest(token), now() + expiry);
        if (create)
            usersChanged();
        res.set_header("Set-Cookie", "krug_session=" + token + "; Path=/; Max-Age=" + std::to_string(expiry) +
                                         "; HttpOnly; SameSite=Strict" + (origin.empty() ? "" : "; Secure"));
        answer(res, {{"me", uid}});
    }

    void upload(const Request& req, Response& res) {
        if (!req.is_multipart_form_data() || !req.form.has_file("file"))
            throw UserError("Не удалось прочитать файл.");
        const auto& file = req.form.files.find("file")->second;
        if (file.content.empty() || file.content.size() > 25 * 1024 * 1024 || file.filename.empty() ||
            file.filename.size() > 512 || !httplib::ws::impl::is_valid_utf8(file.filename))
            throw UserError("Выберите непустой файл размером до 25 МБ.");
        int ch = 0, reply = 0;
        try {
            ch = std::stoi(req.form.get_field("channel"));
            if (req.form.has_field("reply"))
                reply = std::stoi(req.form.get_field("reply"));
        } catch (...) {
            throw UserError("Неверный номер канала.");
        }
        string body = req.form.get_field("body"), nonce = req.form.get_field("nonce");
        if (!httplib::ws::impl::is_valid_utf8(body) || !httplib::ws::impl::is_valid_utf8(nonce))
            throw UserError("Некорректный текст.");
        string id = identity::token(), path = directory + "/" + id;
        {
            Guard lock(mutex);
            check(db.lookupSession(session(req), now()), ch);
            if (!uploads.allow(40, 60s))
                return fail(res, 429, "Подождите минуту и попробуйте снова.");
        }
        Json fileInfo = {{"id", id},
                         {"name", file.filename},
                         {"size", file.content.size()},
                         {"type", "application/octet-stream"}};
        bool saved = false;
        try {
            std::ofstream out(path, std::ios::binary);
            out.write(file.content.data(), file.content.size());
            out.close();
            if (!out)
                throw UserError("Не удалось сохранить файл.");
            Guard lock(mutex);
            int uid = db.lookupSession(session(req), now());
            if (!uid)
                throw UserError("Сессия истекла.");
            auto item = db.post(uid, ch, body, nonce, reply, fileInfo);
            saved = item["file"] == fileInfo;
            message(item);
            answer(res, {{"id", item.at("id")}});
        } catch (...) {
            if (!saved) {
                std::error_code ec;
                fs::remove(path, ec);
            }
            throw;
        }
        if (!saved) {
            std::error_code ec;
            fs::remove(path, ec);
        }
    }

    bool validOrigin(const Request& req) {
        const string value = req.get_header_value("Origin");
        if (req.get_header_value_count("Origin") != 1)
            return false;
        if (!origin.empty())
            return value == origin;
        auto host = req.get_header_value("Host");
        auto prefix = host.substr(0, host.find(':'));
        return (prefix == "127.0.0.1" || prefix == "localhost" || host.rfind("[::1]", 0) == 0) &&
               value == "http://" + host;
    }

  public:
    explicit Krug(const string& path)
        : db(path), directory(path + ".files"), invite(identity::invitation(path)),
          origin(env("KRUG_ORIGIN")), name(env("KRUG_NAME", "Свой круг")) {
        if (!origin.empty() && (origin.rfind("https://", 0) != 0 || origin.find('/', 8) != string::npos))
            throw std::runtime_error("KRUG_ORIGIN must be https://host[:port] without a trailing slash");
        if (!httplib::ws::impl::is_valid_utf8(name) || name.size() > 128)
            throw std::runtime_error("Invalid KRUG_NAME");
        if (registration != "open" && registration != "closed")
            throw std::runtime_error("KRUG_REGISTRATION must be open or closed");
        fs::create_directories(directory);
    }

    void setup(httplib::Server& server) {
        server.new_task_queue = []() { return new httplib::ThreadPool(12, 64, 80); };
        server.set_payload_max_length(26 * 1024 * 1024);
        server.set_websocket_max_message_length(1024 * 1024);
        server.set_websocket_ping_interval(10);
        server.set_websocket_max_missed_pongs(3);
        server.set_write_timeout(5);
        server.set_read_timeout(10);
        server.set_default_headers({{"Cache-Control", "no-store"}, {"X-Content-Type-Options", "nosniff"}});
        server.set_exception_handler([](const Request&, Response& res, std::exception_ptr error) {
            try {
                std::rethrow_exception(error);
            } catch (const UserError& e) {
                fail(res, 400, e.what());
            } catch (const Json::exception&) {
                fail(res, 400, "Некорректный запрос.");
            } catch (const std::exception& e) {
                std::cerr << "HTTP: " << e.what() << '\n';
                fail(res, 500, "Произошла ошибка сервера.");
            }
        });
        server.set_pre_routing_handler([this](const Request& req, Response& res) {
            using Result = httplib::Server::HandlerResponse;
            bool ws = req.path == "/ws" || req.path == "/video";
            if ((ws || req.method == "POST") && !validOrigin(req)) {
                fail(res, 403, "Проверьте адрес сервера.");
                return Result::Handled;
            }
            if (ws || req.path.rfind("/api/files", 0) == 0) {
                Guard lock(mutex);
                if (!db.lookupSession(session(req), now())) {
                    fail(res, 401, "Войдите снова.");
                    return Result::Handled;
                }
            }
            return Result::Unhandled;
        });
        server.Get("/health", [](const Request&, Response& res) {
            res.set_header("X-Krug", "1");
            answer(res, {{"ok", true}});
        });
        server.Post("/api/register",
                    [this](const Request& req, Response& res) { authenticate(req, res, true); });
        server.Post("/api/login",
                    [this](const Request& req, Response& res) { authenticate(req, res, false); });
        server.Get("/api/me", [this](const Request& req, Response& res) {
            Guard lock(mutex);
            int uid = db.lookupSession(session(req), now());
            if (uid)
                answer(res, {{"me", uid}});
            else
                fail(res, 401, "Войдите снова.");
        });
        server.Get("/api/invite", [this](const Request& req, Response& res) {
            Guard lock(mutex);
            int uid = db.lookupSession(session(req), now());
            if (!uid || role(uid) == "member")
                return fail(res, 403, "Приглашения доступны только администраторам.");
            if (registrationClosed())
                return fail(res, 403, "Регистрация на сервере закрыта.");
            answer(res, {{"invite", invite}});
        });
        server.Post("/api/logout", [this](const Request& req, Response& res) {
            Guard lock(mutex);
            auto sid = session(req);
            db.revokeSession(sid);
            for (auto* p : peers)
                if (p->sessionId == sid) {
                    p->out.stop();
                    if (p->video)
                        p->video->stop();
                }
            res.set_header("Set-Cookie", "krug_session=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict");
            answer(res, {{"ok", true}});
        });
        server.Post("/api/files", [this](const Request& req, Response& res) { upload(req, res); });
        server.Get(R"(/api/files/([0-9a-f]{64}))", [this](const Request& req, Response& res) {
            Guard lock(mutex);
            string id = req.matches[1].str();
            auto user = db.lookupSession(session(req), now());
            if (!user || !db.hasFile(user, id) || !fs::exists(directory + "/" + id))
                return fail(res, 404, "Файл недоступен.");
            res.set_header("Content-Disposition", "attachment");
            res.set_file_content(directory + "/" + id, "application/octet-stream");
        });
        auto protect = [](auto handler) {
            return [handler](const Request& req, Socket& ws) {
                try {
                    handler(req, ws);
                } catch (const std::exception& e) {
                    std::cerr << "Socket: " << e.what() << '\n';
                }
            };
        };
        server.WebSocket("/ws", protect([this](const Request& req, Socket& ws) { chatSocket(req, ws); }));
        server.WebSocket("/video", protect([this](const Request& req, Socket& ws) { videoSocket(req, ws); }));
    }
};

int main() {
    try {
        ::umask(0077);
        std::signal(SIGPIPE, SIG_IGN);
        auto host = env("KRUG_BIND", "127.0.0.1");
        if (host != "127.0.0.1" && host != "::1" && env("KRUG_ORIGIN").empty())
            throw std::runtime_error("Set KRUG_ORIGIN for non-loopback HTTP behind HTTPS");
        int port = std::stoi(env("KRUG_PORT", "8787"));
        if (port < 1 || port > 65535)
            throw std::runtime_error("Invalid KRUG_PORT");
        Krug app(env("KRUG_DB", "krug.sqlite"));
        httplib::Server server;
        app.setup(server);
        if (!server.bind_to_port(host, port))
            throw std::runtime_error("Cannot bind to " + host + ":" + std::to_string(port));
        std::cout << "Круг · " << host << ":" << port << std::endl;
        return server.listen_after_bind() ? 0 : 1;
    } catch (const std::exception& e) {
        std::cerr << "Krug: " << e.what() << '\n';
        return 1;
    }
}
