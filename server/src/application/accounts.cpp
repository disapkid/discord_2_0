#include "application/hub.hpp"
#include <chrono>

using std::string;
using namespace std::chrono_literals;
using protocol::text;

RequestError::RequestError(Reason reason, const char* message) : UserError(message), reason(reason) {}

// A closed installation may still register its first account (the owner).
bool Hub::registrationClosed() {
    return closed && !db.users().empty();
}

Session Hub::authenticate(const Json& cmd, bool create) {
    const auto user = text(cmd, "name"), password = text(cmd, "password");
    std::pair<int, string> credentials;
    domain::validateCredentials(user, password);
    {
        std::lock_guard lock(mutex);
        if (create && registrationClosed())
            throw RequestError(RequestError::Forbidden, "Регистрация на сервере закрыта.");
        if (!auth.allow(40, 60s))
            throw RequestError(RequestError::RateLimited, "Лимит входов. Повторите через минуту.");
        if (create && !identity::equal(invite, text(cmd, "invite")))
            throw RequestError(RequestError::Forbidden, "Неверный код приглашения.");
        if (!create)
            credentials = db.credentials(user);
    }
    // Password derivation is intentionally outside the hub lock.
    auto hash = identity::passwordHash(password, credentials.first ? credentials.second.substr(0, 64)
                                                                   : identity::token());
    if (!create && (!credentials.first || !identity::equal(hash, credentials.second)))
        throw RequestError(RequestError::Unauthorized, "Неверное имя или пароль.");
    auto token = identity::token();
    std::lock_guard lock(mutex);
    // Another registration could have created the owner during PBKDF2.
    if (create && registrationClosed())
        throw RequestError(RequestError::Forbidden, "Регистрация на сервере закрыта.");
    // A ban may have been issued while checking the password outside the lock.
    if (!create && db.isBanned(credentials.first))
        throw RequestError(RequestError::Forbidden, "Вход на сервер заблокирован.");
    int uid = create ? db.addUser(user, hash) : credentials.first;
    db.saveSession(uid, identity::digest(token), now() + Session::lifetime);
    if (create)
        usersChanged();

    return {uid, token};
}

int Hub::currentUser(const string& sid) {
    std::lock_guard lock(mutex);
    return db.lookupSession(sid, now());
}

string Hub::invitation(const string& sid) {
    std::lock_guard lock(mutex);
    int uid = db.lookupSession(sid, now());
    if (!uid || role(uid) == "member")
        throw RequestError(RequestError::Forbidden, "Приглашения доступны только администраторам.");
    if (registrationClosed())
        throw RequestError(RequestError::Forbidden, "Регистрация на сервере закрыта.");
    return invite;
}

void Hub::logout(const string& sid) {
    std::lock_guard lock(mutex);
    db.revokeSession(sid);
    bool changed = false;
    for (auto* p : peers)
        if (p->sessionId == sid) {
            disconnectPeer(*p);
            changed = true;
        }
    if (changed)
        usersChanged();
}

bool Hub::canDownload(const string& sid, const string& id) {
    std::lock_guard lock(mutex);
    int uid = db.lookupSession(sid, now());
    return uid && db.hasFile(uid, id);
}

int Hub::upload(const string& sid, int ch, int reply, const string& body, const string& nonce,
                const string& filename, const string& content) {
    const string id = identity::token();
    {
        std::lock_guard lock(mutex);
        check(db.lookupSession(sid, now()), ch);
        if (!uploads.allow(40, 60s))
            throw RequestError(RequestError::RateLimited, "Подождите минуту и попробуйте снова.");
    }
    const Json info = {
        {"id", id}, {"name", filename}, {"size", content.size()}, {"type", "application/octet-stream"}};
    bool committed = false;
    int messageId;
    try {
        // Disk writes can be slow. Revalidate the session and channel after
        // releasing the lock. A retry may refer to a previously saved file.
        files.save(id, content);
        std::lock_guard lock(mutex);
        const int uid = db.lookupSession(sid, now());
        if (!uid)
            throw UserError("Сессия истекла.");
        auto item = db.post(uid, ch, body, nonce, reply, info);
        committed = item["file"] == info;
        message(item);
        messageId = item.at("id");
    } catch (...) {
        if (!committed)
            files.remove(id);
        throw;
    }
    if (!committed)
        files.remove(id);
    return messageId;
}
