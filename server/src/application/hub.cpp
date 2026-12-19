#include "application/hub.hpp"
#include "domain/udp_media.hpp"

#include <algorithm>
#include <ctime>
#include <utility>

using std::string;

namespace {
std::uint64_t makeUdpId() {
    const auto id = domain::udp::parseUdpId(identity::token().substr(0, 16));
    return id ? *id : 1;
}
} // namespace

Peer::Peer(Outbox& out, string sid)
    : out(out), sessionId(std::move(sid)), videoKey(identity::token()), udpId(makeUdpId()) {}
void Peer::send(const Json& json) {
    out.push(json.dump());
}

bool Peer::videoReady() const {
    return video && !video->done() && !out.done();
}

Hub::Hub(Store& store, Attachments& files, string name, string invite, bool closed, UdpTransport* udp)
    : db(store), files(files), udp(udp), name(std::move(name)), invite(std::move(invite)), closed(closed) {}

bool Hub::mediaReady(const Peer& peer) const {
    return peer.videoReady() || (!peer.out.done() && udp && udp->videoActive(peer.udpId));
}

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
                if (p->watching == active && mediaReady(*p))
                    audience.insert(p->id);
            u["screenViewers"] = audience;
            u["callId"] = active->udpCallId;
        }
    }
    return users;
}

void Hub::usersChanged() {
    for (auto* p : peers)
        p->send({{"type", "users"}, {"users", presence(*p)}});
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
    while (std::any_of(peers.begin(), peers.end(), [&](const Peer* other) { return other->udpId == p.udpId; }))
        p.udpId = makeUdpId();
    peers.insert(&p);
    Json hello{{"type", "hello"},
               {"me", p.id},
               {"users", presence(p)},
               {"screenWatch", true},
               {"screenRepair", true},
               {"screenAudio", true},
               {"name", name},
               {"channels", db.channelsFor(p.id)},
               {"voiceRooms", db.voiceRooms()},
               {"videoKey", p.videoKey}};
    if (udp) {
        const auto udpPorts = udp->ports();
        if (!udpPorts.empty()) {
            string udpKey = identity::token();
            udp->registerPeer(p.udpId, udpKey);
            hello["udpPorts"] = udpPorts;
            hello["udpId"] = domain::udp::formatUdpId(p.udpId);
            hello["udpKey"] = udpKey;
            std::fill(udpKey.begin(), udpKey.end(), '\0');
        }
    }
    p.send(hello);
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
    if (udp)
        udp->unregisterPeer(p.udpId);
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
        if (udp && udp->videoActive(p->udpId)) {
            if (p->video != &video.out)
                p->video->stop();
            p->video = nullptr;
        } else {
            disconnectVideo(*p);
            usersChanged();
        }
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
        p->video->stop();
        p->video = nullptr;
        if (!mediaReady(*p)) {
            leaveVideoRoom(*p);
            usersChanged();
        }
    }
}

void Hub::udpVideoLost(std::uint64_t udpId) {
    std::lock_guard lock(mutex);
    for (auto* p : peers) {
        if (p->udpId != udpId || p->out.done())
            continue;
        if (!mediaReady(*p) && (p->watching || p->call.camera || p->call.screen)) {
            leaveVideoRoom(*p);
            usersChanged();
        }
        break;
    }
}

bool Hub::receiveUdp(std::uint64_t udpId, std::uint32_t callId, string data, bool video) {
    std::lock_guard lock(mutex);
    Peer* sender = nullptr;
    for (auto* p : peers)
        if (p->udpId == udpId && !p->out.done()) {
            sender = p;
            break;
        }
    if (!sender || !sender->call.room || !callId || callId != sender->udpCallId)
        return false;
    if (now() >= sender->recheck) {
        if (!db.lookupSession(sender->sessionId, now())) {
            disconnectPeer(*sender);
            return false;
        }
        sender->recheck = now() + 5;
    }
    relay(*sender, std::move(data), video);
    return true;
}
