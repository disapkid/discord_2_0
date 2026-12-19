#include "infrastructure/detail/api.hpp"
#include "domain/rules.hpp"
#include <drogon/WebSocketController.h>
#include <drogon/RequestStream.h>
#include <trantor/utils/ConcurrentTaskQueue.h>
#include <chrono>
#include <iostream>
#include <mutex>

namespace {
using namespace std::chrono_literals;
using std::string;
using Request = drogon::HttpRequestPtr;
using Response = drogon::HttpResponsePtr;
using Socket = drogon::WebSocketConnectionPtr;
using Message = drogon::WebSocketMessageType;
using Clock = std::chrono::steady_clock;

string session(const Request& req) {
    const auto& token = req->getCookie("krug_session");
    return token.size() == 64 ? identity::digest(token) : string{};
}

bool validOrigin(const Request& req, const string& origin) {
    const auto& value = req->getHeader("origin");
    if (!origin.empty())
        return value == origin;
    const auto& host = req->getHeader("host");
    const auto colon = host.find(':', host.rfind("[::1]", 0) == 0 ? 5 : 0);
    const auto name = host.substr(0, colon);
    if (name != "127.0.0.1" && name != "localhost" && name != "[::1]")
        return false;
    if (colon != string::npos &&
        (host.size() == colon + 1 || host.find_first_not_of("0123456789", colon + 1) != string::npos))
        return false;
    return value == "http://" + host;
}

Response response(network::Reply reply) {
    if (!reply.file.empty()) {
        auto res = drogon::HttpResponse::newFileResponse(reply.file, "", drogon::CT_APPLICATION_OCTET_STREAM);
        res->addHeader("Content-Disposition", "attachment");
        return res;
    }
    auto res = drogon::HttpResponse::newHttpResponse();
    res->setStatusCode(static_cast<drogon::HttpStatusCode>(reply.status));
    res->setContentTypeString("application/json; charset=utf-8");
    res->setBody(std::move(reply.body));
    if (!reply.cookie.empty())
        res->addHeader("Set-Cookie", reply.cookie);
    return res;
}

Response serverError() {
    return response(network::error(500, "Произошла ошибка сервера."));
}

// This hook runs before the HTTP router and before any WebSocket upgrade.
// Drogon matches paths case-insensitively, so reject all unknown upgrades here.
Response check(const Request& req, const network::Api& api) {
    const auto& path = req->path();
    const bool ws = path == "/ws" || path == "/video";
    if ((ws || req->method() == drogon::Post) && !validOrigin(req, api.origin))
        return response(network::error(403, "Проверьте адрес сервера."));
    if ((ws || path.rfind("/api/files", 0) == 0) && !api.authenticated(session(req)))
        return response(network::error(401, "Войдите снова."));
    if (!ws && (!req->getHeader("upgrade").empty() || path.size() > 128 ||
                (path != "/health" && path.rfind("/api/", 0) != 0)))
        return response(network::error(404, "Адрес не найден."));
    if (ws &&
        (req->getHeader("sec-websocket-version") != "13" || req->getHeader("sec-websocket-key").size() != 24))
        return response(network::error(400, "Некорректный запрос."));
    return {};
}

std::optional<network::Upload> parseUpload(const Request& req) {
    network::Upload form;
    string* target = nullptr;
    bool complete = false;
    auto reader = drogon::RequestStreamReader::newMultipartReader(
        req,
        [&](drogon::MultipartHeader header) {
            target = nullptr;
            if (header.name == "file" && !header.filename.empty()) {
                form.filename = std::move(header.filename);
                target = &form.content;
            } else if (header.name == "channel")
                target = &form.channel;
            else if (header.name == "body")
                target = &form.body;
            else if (header.name == "reply")
                target = &form.reply.emplace();
            else if (header.name == "nonce")
                target = &form.nonce;
            if (target)
                target->clear();
        },
        [&](const char* data, size_t size) {
            if (target)
                target->append(data, size);
        },
        [&](std::exception_ptr error) { complete = !error; });
    auto body = req->body();
    while (!body.empty()) {
        auto part = body.substr(0, 64 * 1024);
        reader->onStreamData(part.data(), part.size());
        body.remove_prefix(part.size());
    }
    reader->onStreamFinish({});
    if (!complete || form.filename.empty())
        return {};
    return form;
}

// Enqueue from any Hub caller. Only the socket's event loop drains its queue.
// Leave media in the domain queues while Trantor is backlogged, so that a
// changed subscription can still discard it and a slow peer cannot grow RAM.
class Connection final : public Outbox, public std::enable_shared_from_this<Connection> {
    std::mutex mutex;
    ChatQueue chat;
    VideoQueue video;
    bool stopped = false, scheduled = false;

    const std::weak_ptr<drogon::WebSocketConnection> socket;
    const std::weak_ptr<trantor::TcpConnection> transport;
    trantor::EventLoop* const loop;
    network::SocketPeer peer;
    trantor::TimerId timer = trantor::InvalidTimerId;
    Clock::time_point deadline{};
    unsigned ticks = 0, missedPongs = 0;
    size_t drainAt = 0;

    void schedule() {
        if (scheduled)
            return;
        scheduled = true;
        loop->queueInLoop([weak = weak_from_this()] {
            if (auto self = weak.lock())
                self->flush();
        });
    }

    void flush() {
        auto ws = socket.lock();
        auto tcp = transport.lock();
        if (!ws || !tcp)
            return;
        if (done() || !ws->connected()) {
            ws->forceClose();
            return;
        }
        if (tcp->bytesSent() < drainAt) {
            if (Clock::now() >= deadline)
                return ws->forceClose();
            loop->runAfter(5ms, [weak = weak_from_this()] {
                if (auto self = weak.lock())
                    self->flush();
            });
            return;
        }
        ChatQueue::Frame next{};
        VideoQueue::Packet packet;
        {
            std::lock_guard lock(mutex);
            if (stopped) {
                loop->queueInLoop([ws] { ws->forceClose(); });
                return;
            }
            scheduled = false;
            if (!chat.empty())
                next = chat.pop();
            else if (!video.empty())
                packet = video.pop();
            if (!chat.empty() || !video.empty())
                schedule();
        }
        if (packet)
            ws->send(*packet, Message::Binary);
        else if (!next.data.empty())
            ws->send(next.data, next.kind == ChatQueue::Kind::Text ? Message::Text : Message::Binary);
    }

    void tick() {
        try {
            // Give a newly upgraded video socket three seconds to present its key.
            if (++ticks >= 3 && !peer.idle())
                return stop();
            if (ticks % 10 == 0) {
                if (missedPongs == 3)
                    return stop();
                if (auto ws = socket.lock()) {
                    ++missedPongs;
                    ws->send("", Message::Ping);
                }
            }
        } catch (const std::exception&) {
            stop();
        }
    }

  public:
    Connection(Hub& hub, const Request& req, const Socket& ws, const trantor::TcpConnectionPtr& tcp)
        : socket(ws), transport(tcp), loop(tcp->getLoop()),
          peer(hub, *this, session(req), req->path() == "/video") {}

    void start(const Socket& ws, const trantor::TcpConnectionPtr& tcp) {
        tcp->keepAlive();  // WebSockets use a pong deadline instead of HTTP idle timeout.
        ws->disablePing(); // The timer below also counts unanswered pings.
        tcp->setHighWaterMarkCallback(
            [weak = weak_from_this()](const trantor::TcpConnectionPtr& tcp, size_t queued) {
                if (auto self = weak.lock()) {
                    if (tcp->bytesSent() >= self->drainAt)
                        self->deadline = Clock::now() + 5s;
                    self->drainAt = tcp->bytesSent() + queued;
                    // Watch even the last packet in a burst for a stalled write.
                    std::lock_guard lock(self->mutex);
                    if (queued > 4 * 1024 * 1024)
                        self->stopped = true;
                    self->schedule();
                }
            },
            0);
        timer = loop->runEvery(1s, [weak = weak_from_this()] {
            if (auto self = weak.lock())
                self->tick();
        });
        if (!peer.start())
            stop();
    }

    void receive(string data, Message type) {
        if (done())
            return;
        if (type == Message::Pong)
            missedPongs = 0;
        else if (type == Message::Close || ((type == Message::Binary || type == Message::Text) &&
                                            !peer.receive(std::move(data), type == Message::Binary)))
            stop();
    }

    void close() {
        if (timer != trantor::InvalidTimerId)
            loop->invalidateTimer(timer);
        {
            std::lock_guard lock(mutex);
            stopped = true;
        }
        peer.leave();
    }

    void stop() override {
        std::lock_guard lock(mutex);
        if (!stopped) {
            stopped = true;
            schedule();
        }
    }

    bool done() override {
        std::lock_guard lock(mutex);
        return stopped;
    }

    void pushVideo(int sender, int kind, const VideoQueue::Packet& packet, VideoQueue::Frame frame) override {
        std::lock_guard lock(mutex);
        if (!stopped) {
            video.push(sender, kind, packet, frame);
            schedule();
        }
    }

    void discardVideo(int sender, int kind) override {
        std::lock_guard lock(mutex);
        video.discard(sender, kind);
    }

    void discardScreenAudio() override {
        std::lock_guard lock(mutex);
        chat.discardScreenAudio();
    }

    void push(const string& data, ChatQueue::Kind kind) override {
        std::lock_guard lock(mutex);
        if (!stopped) {
            stopped = !chat.push(data, kind);
            schedule();
        }
    }
};

class Sockets final : public drogon::WebSocketController<Sockets, false> {
    Hub& hub;

  public:
    explicit Sockets(Hub& hub) : hub(hub) {}

    WS_PATH_LIST_BEGIN
    WS_PATH_ADD("/ws", drogon::Get);
    WS_PATH_ADD("/video", drogon::Get);
    WS_PATH_LIST_END

    void handleNewConnection(const Request& req, const Socket& ws) override {
        try {
            auto tcp = req->getConnectionPtr().lock();
            if (!tcp)
                return ws->forceClose();
            auto connection = std::make_shared<Connection>(hub, req, ws, tcp);
            ws->setContext(connection);
            connection->start(ws, tcp);
        } catch (const std::exception&) {
            ws->forceClose();
        }
    }

    void handleNewMessage(const Socket& ws, string&& data, const Message& type) override {
        if (auto connection = ws->getContext<Connection>()) {
            try {
                connection->receive(std::move(data), type);
            } catch (const std::exception&) {
                connection->stop();
            }
        }
    }

    void handleConnectionClosed(const Socket& ws) override {
        if (auto connection = ws->getContext<Connection>()) {
            ws->clearContext();
            try {
                connection->close();
            } catch (const std::exception&) {
                std::cerr << "Ошибка завершения соединения.\n";
            }
        }
    }
};

} // namespace

bool serve(const Settings& settings, Hub& hub, const FileStorage& files) {
    if (settings.name.size() > 128 || !domain::validUtf8(settings.name))
        throw std::runtime_error("Invalid KRUG_NAME");
    network::Api api{hub, files, settings.origin};
    std::mutex admission;
    std::optional<trantor::ConcurrentTaskQueue> workers(std::in_place, 4, "KrugHttp");
    auto& app = drogon::app();
    app.setThreadNum(3)
        .setMaxConnectionNum(80)
        .setPipeliningRequestsNumber(8)
        .setIdleConnectionTimeout(10)
        .setClientMaxBodySize(26 * 1024 * 1024)
        .setClientMaxMemoryBodySize(512 * 1024)
        .setClientMaxWebSocketMessageSize(1024 * 1024)
        .enableServerHeader(false)
        .enableGzip(false)
        .enableBrotli(false)
        .setFileTypes({})
        .setHomePage("")
        .setUploadPath(settings.database + ".uploads")
        .setLogLevel(trantor::Logger::kWarn)
        .addListener(settings.host, settings.port);
    app.registerHttpResponseCreationAdvice([](const Response& res) {
        res->addHeader("Cache-Control", "no-store");
        res->addHeader("X-Content-Type-Options", "nosniff");
    });
    app.registerSyncAdvice([&api](const Request& req) {
        try {
            return check(req, api);
        } catch (const std::exception&) {
            return serverError();
        }
    });
    app.registerController(std::make_shared<Sockets>(hub));
    app.registerHandlerViaRegex(
        "/.*",
        [&api, &admission, &workers](const Request& req, std::function<void(const Response&)>&& reply) {
            // Hashing passwords, multipart parsing and file I/O must not block a WebSocket loop.
            std::lock_guard lock(admission);
            if (!workers || workers->getTaskCount() >= 16)
                return reply(response(network::error(429, "Сервер занят. Повторите запрос позже.")));
            workers->runTaskInQueue([&api, req, reply = std::move(reply)] {
                Response res;
                try {
                    const bool post = req->method() == drogon::Post;
                    std::optional<network::Upload> file;
                    if (post && req->path() == "/api/files")
                        file = parseUpload(req);
                    res = response(
                        api.request(req->path(), post, session(req), req->body(), file ? &*file : nullptr));
                    if (req->path() == "/health" && res->statusCode() == drogon::k200OK)
                        res->addHeader("X-Krug", "1");
                } catch (const std::exception&) {
                    res = serverError();
                }
                reply(res);
            });
        },
        {drogon::Get, drogon::Post});
    app.registerBeginningAdvice(
        [&settings] { std::cout << "Доскорд · " << settings.host << ":" << settings.port << std::endl; });
    // Release pending HTTP callbacks and finish active jobs while the I/O
    // loops that own their requests are still alive.
    auto shutdown = [&] {
        app.getLoop()->queueInLoop([&] {
            std::lock_guard lock(admission);
            workers.reset();
            app.quit();
        });
    };
    app.setTermSignalHandler(shutdown).setIntSignalHandler(shutdown);
    app.run();
    return true;
}
