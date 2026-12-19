#include "application/hub.hpp"
#include <algorithm>

using domain::Stream;

void Hub::updateRtcRooms(const Peer* selfUpdate) {
    // One transport per call. A LiveKit subscribe grant cannot allow video
    // but deny audio, so deafened users retain the filtered WebSocket path.
    std::set<int> legacy;
    for (auto* p : peers)
        if ((!p->rtc || p->call.deaf) && !p->out.done())
            legacy.insert(p->call.room);

    decltype(rtcRooms) next;
    for (auto* p : peers) {
        const auto room = p->call.room;
        if (!room || legacy.count(room) || p->out.done())
            continue;
        auto& sources = next[{room, 0}].grants[p->videoKey];
        if (p->call.canPublish(Stream::Voice))
            sources.push_back("microphone");
        if (p->call.canPublish(Stream::Camera))
            sources.push_back("camera");

        // A screen has its own membership. Do not grant call participants
        // permission to subscribe to a screen they have not requested.
        const auto* host = p->watching;
        if (!host || !p->call.canWatch(host->call) || !p->videoReady() || !host->videoReady())
            continue;
        auto& screen = next[{room, host->id}];
        screen.grants.try_emplace(p->videoKey);
        auto& publisher = screen.grants[host->videoKey];
        if (publisher.empty()) {
            screen.h264 = host->rtcH264Send && !host->rtcScreenFailed;
            publisher.push_back("screen_share");
            if (host->call.canPublish(Stream::ScreenAudio))
                publisher.push_back("screen_share_audio");
        }
        screen.h264 = screen.h264 && p->rtcH264;
    }

    // A voluntary microphone or camera toggle can keep the other peers connected.
    // Never relax the membership check or reuse a screen grant after a change.
    for (auto& [key, room] : next) {
        const auto old = rtcRooms.find(key);
        if (old != rtcRooms.end() && old->second.h264 == room.h264) {
            const auto& before = old->second.grants;
            const bool call = key.second == 0;
            const auto same = [&](const auto& a, const auto& b) {
                return a.first == b.first &&
                       (a.second == b.second || (call && selfUpdate && selfUpdate->videoKey == a.first));
            };
            if (std::equal(before.begin(), before.end(), room.grants.begin(), room.grants.end(), same))
                room.name = old->second.name;
        }
        if (room.name.empty())
            room.name = identity::token();
    }
    for (const auto& [key, room] : rtcRooms) {
        const auto current = next.find(key);
        if (current == next.end() || current->second.name != room.name)
            rtcControl->retire(room.name);
    }
    rtcRooms.swap(next);
}

void Hub::rtcScreenFallback(Peer& peer, const std::string& name) {
    if (!peer.rtc || !peer.videoReady() || name.empty())
        return;
    // A publisher may also watch another screen. Bind feedback to the exact
    // connection and room generation, including after a subscription change.
    for (auto* host : {&peer, peer.watching}) {
        if (!host || !host->videoReady() || !peer.call.canWatch(host->call))
            continue;
        const auto it = rtcRooms.find({peer.call.room, host->id});
        if (it == rtcRooms.end() || !it->second.h264 || it->second.name != name ||
            !it->second.grants.count(peer.videoKey))
            continue;
        host->rtcScreenFailed = true;
        return usersChanged();
    }
}

void Hub::sendUsers(Peer& viewer) {
    Json event{{"type", "users"}, {"users", presence(viewer)}};
    const int room = viewer.call.room;
    if (viewer.rtc || !viewer.rtcId.empty()) {
        event["rtcRoom"] = room;
        event["rtcId"] = viewer.rtcId;
    }
    if (viewer.rtc && rtcRooms.count({room, 0})) {
        Json rtc{{"room", room}, {"url", rtcControl->url()}};
        auto add = [&](const char* field, int host) {
            const auto it = rtcRooms.find({room, host});
            if (it == rtcRooms.end())
                return;
            const auto& info = it->second;
            const auto grant = info.grants.find(viewer.videoKey);
            if (grant == info.grants.end())
                return;
            rtc[field] = {
                {"name", info.name},
                {"token", rtcControl->issue(info.name, viewer.id, host != viewer.id, grant->second, now())}};
            if (!host)
                rtc[field]["sources"] = grant->second;
            else
                rtc[field]["h264"] = info.h264;
            if (host && host != viewer.id)
                rtc[field]["host"] = host;
        };
        add("call", 0);
        if (viewer.videoReady()) {
            add("publish", viewer.id);
            if (viewer.watching && viewer.watching->videoReady())
                add("watch", viewer.watching->id);
        }
        event["rtc"] = std::move(rtc);
    }
    viewer.send(event);
}
