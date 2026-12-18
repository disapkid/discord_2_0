#include "infrastructure/runtime.hpp"
#include "application/hub.hpp"
#include <httplib.h>
#include <condition_variable>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <sstream>
#include <thread>

namespace {
using std::string;
using Socket = httplib::ws::WebSocket;
using Request = httplib::Request;
using Response = httplib::Response;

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
// The hub only enqueues messages. A blocked receiver must never stall another call.
class SocketWriter final : public Outbox {
    Socket& socket;
    std::mutex mutex;
    std::condition_variable changed;
    ChatQueue queue;
    VideoQueue videos;
    bool stopped = false;
    std::thread writer;

    void run() {
        for (;;) {
            std::unique_lock lock(mutex);
            changed.wait(lock, [&] { return stopped || !queue.empty() || !videos.empty(); });
            if (stopped)
                return;
            ChatQueue::Frame next{};
            VideoQueue::Packet video;
            if (!queue.empty())
                next = queue.pop();
            else
                video = videos.pop();
            lock.unlock();
            const auto& data = video ? *video : next.data;
            const bool binary = video || next.kind != ChatQueue::Kind::Text;
            if (!(binary ? socket.send(data.data(), data.size()) : socket.send(data))) {
                stop();
                return;
            }
        }
    }

  public:
    explicit SocketWriter(Socket& ws) : socket(ws), writer([this] { run(); }) {}
    ~SocketWriter() override {
        stop();
        writer.join();
    }
    void stop() override {
        std::lock_guard lock(mutex);
        stopped = true;
        changed.notify_one();
    }
    bool done() override {
        std::lock_guard lock(mutex);
        return stopped;
    }
    void pushVideo(int sender, int kind, const VideoQueue::Packet& packet, VideoQueue::Frame frame) override {
        std::lock_guard lock(mutex);
        if (!stopped) {
            videos.push(sender, kind, packet, frame);
            changed.notify_one();
        }
    }
    void discardVideo(int sender, int kind) override {
        std::lock_guard lock(mutex);
        videos.discard(sender, kind);
    }
    void discardScreenAudio() override {
        std::lock_guard lock(mutex);
        queue.discardScreenAudio();
    }
    void push(const std::string& data, ChatQueue::Kind kind) override {
        std::lock_guard lock(mutex);
        if (stopped)
            return;
        if (!queue.push(data, kind))
            stopped = true;
        changed.notify_one();
    }
};

struct Routes {
    Hub& hub;
    const FileStorage& files;
    const string& origin;

    void chatSocket(const Request& req, Socket& ws) {
        ws.set_read_timeout(1);
        SocketWriter out(ws);
        Peer peer(out, session(req));
        try {
            if (!hub.join(peer))
                return;
            string data;
            while (!out.done()) {
                const auto result = ws.read(data);
                if (result == httplib::ws::Fail)
                    break;
                const auto kind = result == httplib::ws::Text     ? Hub::Input::Text
                                  : result == httplib::ws::Binary ? Hub::Input::Audio
                                                                  : Hub::Input::Idle;
                if (!hub.receive(peer, kind, data))
                    break;
            }
        } catch (const std::exception& e) {
            std::cerr << "Chat: " << e.what() << '\n';
        }
        hub.leave(peer);
    }

    void videoSocket(const Request& req, Socket& ws) {
        ws.set_read_timeout(3);
        string key;
        if (ws.read(key) != httplib::ws::Text || key.size() != 64)
            return;
        ws.set_read_timeout(1);
        SocketWriter out(ws);
        VideoConnection video{out, session(req), std::move(key)};
        if (!hub.attach(video))
            return;
        try {
            string frame;
            while (!out.done()) {
                const auto result = ws.read(frame);
                if (result == httplib::ws::Fail ||
                    (result == httplib::ws::Binary && !hub.receive(video, std::move(frame))))
                    break;
            }
        } catch (const std::exception& e) {
            std::cerr << "Video: " << e.what() << '\n';
        }
        hub.detach(video);
    }

    void authenticate(const Request& req, Response& res, bool create) {
        auto login = hub.authenticate(protocol::parse(req.body), create);
        res.set_header("Set-Cookie", "krug_session=" + login.token +
                                         "; Path=/; Max-Age=" + std::to_string(Session::lifetime) +
                                         "; HttpOnly; SameSite=Strict" + (origin.empty() ? "" : "; Secure"));
        answer(res, {{"me", login.user}});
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

        const auto id = hub.upload(session(req), ch, reply, body, nonce, file.filename, file.content);
        answer(res, {{"id", id}});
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
            } catch (const RequestError& e) {
                const int status = e.reason == RequestError::Unauthorized ? 401
                                   : e.reason == RequestError::Forbidden  ? 403
                                                                          : 429;
                fail(res, status, e.what());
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
            if ((ws || req.path.rfind("/api/files", 0) == 0) && !hub.currentUser(session(req))) {
                fail(res, 401, "Войдите снова.");
                return Result::Handled;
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
            int uid = hub.currentUser(session(req));
            if (uid)
                answer(res, {{"me", uid}});
            else
                fail(res, 401, "Войдите снова.");
        });
        server.Get("/api/invite", [this](const Request& req, Response& res) {
            answer(res, {{"invite", hub.invitation(session(req))}});
        });
        server.Post("/api/logout", [this](const Request& req, Response& res) {
            hub.logout(session(req));
            res.set_header("Set-Cookie", "krug_session=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict");
            answer(res, {{"ok", true}});
        });
        server.Post("/api/files", [this](const Request& req, Response& res) { upload(req, res); });
        server.Get(R"(/api/files/([0-9a-f]{64}))", [this](const Request& req, Response& res) {
            auto id = req.matches[1].str();
            auto path = files.pathFor(id);
            if (!hub.canDownload(session(req), id) || !std::filesystem::exists(path))
                return fail(res, 404, "Файл недоступен.");
            res.set_header("Content-Disposition", "attachment");
            res.set_file_content(path, "application/octet-stream");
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

} // namespace

bool serve(const Settings& settings, Hub& hub, const FileStorage& files) {
    if (!httplib::ws::impl::is_valid_utf8(settings.name) || settings.name.size() > 128)
        throw std::runtime_error("Invalid KRUG_NAME");
    Routes routes{hub, files, settings.origin};
    httplib::Server server;
    routes.setup(server);
    if (!server.bind_to_port(settings.host, settings.port))
        throw std::runtime_error("Cannot bind to " + settings.host + ":" + std::to_string(settings.port));
    std::cout << "Доскорд · " << settings.host << ":" << settings.port << std::endl;
    return server.listen_after_bind();
}
