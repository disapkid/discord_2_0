#include "application/hub.hpp"
#include <algorithm>

using protocol::number;

void Hub::discardSentVideo(const Peer& sender, int kind) {
    if (!sender.call.room)
        return;
    for (auto* target : peers)
        if (target != &sender && target->call.room == sender.call.room && target->video)
            target->video->discardVideo(sender.id, kind);
}

void Hub::stopScreenAudio(Peer& sender) {
    if (!sender.call.screenAudio)
        return;
    sender.call.screenAudio = false;
    for (auto* p : peers)
        if (p->watching == &sender)
            p->out.discardScreenAudio();
}

void Hub::clearAudience(Peer& sender) {
    sender.rtcScreenFailed = false;
    stopScreenAudio(sender);
    for (auto* p : peers)
        if (p->watching == &sender)
            p->watching = nullptr;
    discardSentVideo(sender, 2);
}

void Hub::leaveVideoRoom(Peer& p) {
    p.out.discardScreenAudio();
    p.watching = nullptr;
    clearAudience(p);
    discardSentVideo(p, 1);
    if (p.video)
        p.video->discardVideo();
    p.call.camera = p.call.screen = false;
}

void Hub::disconnectVideo(Peer& p) {
    leaveVideoRoom(p);
    if (p.video) {
        p.video->stop();
        p.video = nullptr;
    }
}

void Hub::disconnectPeer(Peer& p) {
    p.out.stop();
    disconnectVideo(p);
    p.call.room = 0;
}

void Hub::watch(Peer& p, int id) {
    Peer* next = nullptr;
    if (id) {
        if (!p.call.room || !p.videoReady())
            throw UserError("Для просмотра подключитесь к звонку и дождитесь подключения видео.");
        for (auto* other : peers)
            if (other->id == id && id != p.id && p.call.canWatch(other->call) && other->videoReady()) {
                next = other;
                break;
            }
        if (!next)
            throw UserError("Эта демонстрация недоступна в вашем звонке.");
    }
    // Validate the replacement before changing the old subscription.
    if (p.watching == next)
        return;
    if (p.video)
        p.video->discardVideo(0, 2);
    p.out.discardScreenAudio();
    p.watching = next;
    usersChanged();
}

void Hub::screenRepair(const Peer& viewer, const Json& cmd) {
    auto* host = viewer.watching;
    const auto id = cmd.find("id"), failed = cmd.find("h264Failed");
    if (!host || !viewer.call.canWatch(host->call) || !viewer.videoReady() || !host->videoReady() ||
        id == cmd.end() || !id->is_number_integer() || *id != host->id ||
        (failed != cmd.end() && !failed->is_boolean()))
        return;

    if (!host->call.allowRepair(std::chrono::steady_clock::now()))
        return;
    Json request{{"type", "screenRepair"}};
    if (host->call.screenH264 && viewer.call.screenH264 && failed != cmd.end() && failed->get<bool>())
        request["h264Failed"] = true;
    host->send(request);
}

void Hub::changeVoice(Peer& p, const Json& cmd) {
    const bool active = cmd.at("active").get<bool>();
    const int room = active ? number(cmd, "room", -1) : 0;
    if (room > 0) {
        check(p.id, room);
        if (!db.isDM(room))
            throw UserError("Нет такой комнаты.");
    } else if (active) {
        const auto rooms = db.voiceRooms();
        if (std::none_of(rooms.begin(), rooms.end(), [&](const Json& item) { return item.at("id") == room; }))
            throw UserError("Нет такой комнаты.");
    }
    for (auto* other : peers)
        if (room && other != &p && other->id == p.id && other->call.room && !other->out.done())
            throw UserError("Вы уже в звонке на другом устройстве.");
    bool muted = cmd.value("muted", false), deaf = cmd.value("deaf", false);
    bool camera = cmd.value("camera", false), screen = cmd.value("screen", false);
    bool screenHD = cmd.value("screenHD", false), screenVP8 = cmd.value("screenVP8", false);
    const bool screenH264 = screenVP8 && cmd.value("screenH264", false);
    const bool screenAudio = cmd.value("screenAudio", false) && room && screen && !deaf && p.videoReady();
    const bool rtc = rtcControl && cmd.value("rtc", false);
    const bool rtcH264 = rtc && cmd.value("rtcH264", false);
    const bool rtcH264Send = rtc && cmd.value("rtcH264Send", false);
    const auto rtcId = rtcControl ? protocol::text(cmd, "rtcId") : std::string{};
    if (rtcId.size() > 36 ||
        rtcId.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") !=
            std::string::npos)
        throw UserError("Неверный идентификатор запроса звонка.");
    const bool selfUpdate = rtc && p.rtc && room && p.call.room == room && !p.call.deaf && !deaf &&
                            !rtcId.empty() && !p.rtcId.empty() && rtcId != p.rtcId &&
                            protocol::text(cmd, "rtcUpdate") == p.rtcId;
    const bool codecRemoved = (p.call.screenVP8 && !screenVP8) || (p.call.screenH264 && !screenH264);
    const bool ring = room > 0 && p.call.room != room;
    if (p.call.room != room) {
        leaveVideoRoom(p);
    } else {
        if (!screenAudio)
            stopScreenAudio(p);
        if (deaf && !p.call.deaf)
            p.out.discardScreenAudio();
        if (p.call.camera && !camera)
            discardSentVideo(p, 1);
        if (p.call.screen && !screen)
            clearAudience(p);
        else if (p.call.screen && codecRemoved)
            discardSentVideo(p, 2);
        if (p.video && codecRemoved)
            p.video->discardVideo(0, 2);
    }
    p.call.room = room;
    p.rtc = rtc;
    p.rtcH264 = rtcH264;
    p.rtcH264Send = rtcH264Send;
    p.rtcId = rtcId;
    p.call.deaf = room && deaf;
    p.call.muted = room && (muted || deaf);
    p.call.camera = room && p.video && camera;
    p.call.screen = room && p.video && screen;
    p.call.screenAudio = screenAudio;
    p.call.screenHD = room && screenHD;
    p.call.screenVP8 = room && screenVP8;
    p.call.screenH264 = room && screenH264;
    usersChanged(selfUpdate ? &p : nullptr);
    if (ring)
        for (auto* other : peers) {
            if (other->id != p.id && other->call.room != room && db.canRead(other->id, room))
                other->send({{"type", "ring"}, {"channel", room}, {"user", p.id}});
        }
}
