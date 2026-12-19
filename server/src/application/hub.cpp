#include "application/hub.hpp"

#include <ctime>
#include <utility>

using std::string;

Peer::Peer(Outbox& out, string sid) : out(out), sessionId(std::move(sid)), videoKey(identity::token()) {}
void Peer::send(const Json& json) {
    out.push(json.dump());
}

bool Peer::videoReady() const {
    return video && !video->done() && !out.done();
}

Hub::Hub(Store& store, Attachments& files, string name, string invite, bool closed, RtcControl* rtcControl)
    : db(store), files(files), name(std::move(name)), invite(std::move(invite)), closed(closed),
      rtcControl(rtcControl) {}

std::int64_t Hub::now() {
    return std::time(nullptr);
}

string Hub::role(int user) {
    for (const auto& u : db.users())
        if (u["id"] == user)
            return u["role"];
    throw UserError("Нет такого участника.");
}

void Hub::check(int user, int channel) {
    if (!db.canRead(user, channel))
        throw UserError("Нет доступа к каналу.");
}

Json Hub::presence(const Peer& viewer) {
    auto users = db.users();
    for (auto& u : users) {
        Peer* active = nullptr;
        bool online = false;
        for (auto p : peers)
            if (p->id == u["id"] && !p->out.done()) {
                online = true;
                if (p->call.room < 0 || (p->call.room > 0 && db.canRead(viewer.id, p->call.room)))
                    active = p;
            }
        u["online"] = online;
        u["voice"] = active != nullptr;
        u["room"] = active ? active->call.room : 0;
        u["muted"] = active && active->call.muted;
        u["deaf"] = active && active->call.deaf;
        u["camera"] = active && active->call.camera;
        u["screen"] = active && active->call.screen;
        u["screenAudio"] = active && active->call.screenAudio;
        u["screenHD"] = active && active->call.screenHD;
        u["screenVP8"] = active && active->call.screenVP8;
        u["screenH264"] = active && active->call.screenH264;
        if (active == &viewer) {
            std::set<int> audience;
            for (auto* p : peers)
                if (p->watching == active && p->videoReady())
                    audience.insert(p->id);
            u["screenViewers"] = audience;
        }
    }
    return users;
}

void Hub::usersChanged(const Peer* selfUpdate) {
    if (rtcControl)
        updateRtcRooms(selfUpdate);
    for (auto* p : peers)
        if (!p->out.done())
            sendUsers(*p);
}

void Hub::channelsChanged(int channel, Peer* initiator) {
    const auto rooms = db.voiceRooms();
    for (auto* p : peers)
        if (!p->out.done() && (!channel || db.canRead(p->id, channel)))
            p->send({{"type", "channels"},
                     {"channels", db.channelsFor(p->id)},
                     {"voiceRooms", rooms},
                     {"open", p == initiator ? channel : 0}});
}

void Hub::broadcast(int channel, const Json& event, Peer* skip) {
    auto data = event.dump();
    for (auto* p : peers)
        if (p != skip && db.canRead(p->id, channel))
            p->out.push(data);
}

void Hub::message(const Json& m) {
    broadcast(m.at("channel"), {{"type", "message"}, {"message", m}});
}

bool Hub::join(Peer& p) {
    std::lock_guard lock(mutex);
    p.id = db.lookupSession(p.sessionId, now());
    if (!p.id || peers.size() >= 24)
        return false;
    peers.insert(&p);
    p.send({{"type", "hello"},
            {"me", p.id},
            {"users", presence(p)},
            {"screenWatch", true},
            {"screenRepair", true},
            {"screenAudio", true},
            {"rtc", rtcControl != nullptr},
            {"name", name},
            {"channels", db.channelsFor(p.id)},
            {"voiceRooms", db.voiceRooms()},
            {"videoKey", p.videoKey}});
    usersChanged();

    p.recheck = now() + 5;
    return true;
}

bool Hub::receive(Peer& p, Input kind, string& data) {
    std::lock_guard lock(mutex);
    if (p.out.done())
        return false;
    if (now() >= p.recheck) {
        if (!db.lookupSession(p.sessionId, now()))
            return false;
        p.recheck = now() + 5;
    }
    if (kind == Input::Audio)
        relay(p, std::move(data), false);
    if (kind == Input::Text)
        command(p, data);
    return true;
}

void Hub::leave(Peer& p) {
    std::lock_guard lock(mutex);
    disconnectVideo(p);
    peers.erase(&p);
    usersChanged();
}

// Recheck the opaque key for each frame: a video connection can outlive
// its chat peer or be superseded by a replacement on the same account.
Peer* Hub::lookup(const VideoConnection& video) {
    for (auto* p : peers)
        if (p->videoKey == video.key && p->sessionId == video.sessionId)
            return p;
    return nullptr;
}

bool Hub::attach(const VideoConnection& video) {
    std::lock_guard lock(mutex);
    auto* p = lookup(video);
    if (!p || p->out.done())
        return false;
    if (p->video) {
        disconnectVideo(*p);
        usersChanged();
    }
    video.out.push("ready");
    p->video = &video.out;
    return true;
}

bool Hub::receive(const VideoConnection& video, string data) {
    std::lock_guard lock(mutex);
    auto* p = lookup(video);
    if (!p || p->video != &video.out || p->out.done())
        return false;
    relay(*p, std::move(data), true);
    return true;
}

void Hub::detach(const VideoConnection& video) {
    std::lock_guard lock(mutex);
    auto* p = lookup(video);
    if (p && p->video == &video.out) {
        disconnectVideo(*p);
        usersChanged();
    }
}
