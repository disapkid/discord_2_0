#include "infrastructure/detail/api.hpp"
#include "application/hub.hpp"
#include <filesystem>
#include <utility>

namespace network {
using std::string;

Reply error(int status, const string& message) {
    return {status, Json{{"error", message}}.dump()};
}

bool Api::authenticated(const string& session) const {
    return !session.empty() && hub.currentUser(session);
}

static Reply saveUpload(Hub& hub, const string& session, const Upload* form) {
    if (!form)
        throw UserError("Не удалось прочитать файл.");
    if (form->content.empty() || form->content.size() > 25 * 1024 * 1024 || form->filename.empty() ||
        form->filename.size() > 512 || !domain::validUtf8(form->filename))
        throw UserError("Выберите непустой файл размером до 25 МБ.");
    int channel = 0, reply = 0;
    try {
        channel = std::stoi(form->channel);
        if (form->reply)
            reply = std::stoi(*form->reply);
    } catch (const std::exception&) {
        throw UserError("Неверный номер канала.");
    }
    if (!domain::validUtf8(form->body) || !domain::validUtf8(form->nonce))
        throw UserError("Некорректный текст.");
    const auto id =
        hub.upload(session, channel, reply, form->body, form->nonce, form->filename, form->content);
    return {200, Json{{"id", id}}.dump()};
}

Reply Api::request(const string& path, bool post, const string& session, std::string_view body,
                   const Upload* upload) const {
    try {
        if (post) {
            if (path == "/api/register" || path == "/api/login") {
                auto login = hub.authenticate(protocol::parse(string(body)), path == "/api/register");
                return {200, Json{{"me", login.user}}.dump(),
                        "krug_session=" + login.token +
                            "; Path=/; Max-Age=" + std::to_string(Session::lifetime) +
                            "; HttpOnly; SameSite=Strict" + (origin.empty() ? "" : "; Secure")};
            }
            if (path == "/api/logout") {
                hub.logout(session);
                return {200, R"({"ok":true})", "krug_session=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict"};
            }
            if (path == "/api/files")
                return saveUpload(hub, session, upload);
        } else {
            if (path == "/health")
                return {200, R"({"ok":true})"};
            if (path == "/api/me") {
                const int user = hub.currentUser(session);
                if (!user)
                    return error(401, "Войдите снова.");
                return {200, Json{{"me", user}}.dump()};
            }
            if (path == "/api/invite")
                return {200, Json{{"invite", hub.invitation(session)}}.dump()};
            if (path.rfind("/api/files/", 0) == 0) {
                auto id = path.substr(11);
                auto file = files.pathFor(id);
                if (file.empty() || !hub.canDownload(session, id) || !std::filesystem::exists(file))
                    return error(404, "Файл недоступен.");
                return {200, {}, {}, std::move(file)};
            }
        }
        return error(404, "Адрес не найден.");
    } catch (const RequestError& e) {
        return error(e.reason == RequestError::Unauthorized ? 401
                     : e.reason == RequestError::Forbidden  ? 403
                                                            : 429,
                     e.what());
    } catch (const UserError& e) {
        return error(400, e.what());
    } catch (const Json::exception&) {
        return error(400, "Некорректный запрос.");
    }
}

SocketPeer::SocketPeer(Hub& hub, Outbox& out, string session, bool media) : hub(hub) {
    if (media)
        video = std::make_unique<VideoConnection>(VideoConnection{out, std::move(session), {}});
    else
        chat = std::make_unique<Peer>(out, std::move(session));
}

SocketPeer::~SocketPeer() = default;

bool SocketPeer::start() {
    return video || hub.join(*chat);
}

bool SocketPeer::receive(string data, bool binary) {
    if (!binary && !domain::validUtf8(data))
        return false;
    if (chat)
        return hub.receive(*chat, binary ? Hub::Input::Audio : Hub::Input::Text, data);
    if (video->key.empty()) {
        if (binary || data.size() != 64)
            return false;
        video->key = std::move(data);
        return hub.attach(*video);
    }
    return !binary || hub.receive(*video, std::move(data));
}

bool SocketPeer::idle() {
    if (video)
        return !video->key.empty();
    string empty;
    return hub.receive(*chat, Hub::Input::Idle, empty);
}

void SocketPeer::leave() {
    if (chat)
        hub.leave(*chat);
    else if (!video->key.empty())
        hub.detach(*video);
}
} // namespace network
