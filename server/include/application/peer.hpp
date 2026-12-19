#pragma once

#include "application/ports.hpp"
#include "application/protocol.hpp"
#include "domain/call.hpp"

struct Peer {
    Peer(Outbox& out, std::string sessionId);
    Outbox& out;
    const std::string sessionId, videoKey;
    int id = 0;
    std::int64_t recheck = 0;
    Outbox* video = nullptr;
    // Both endpoints are connections, not accounts. Cleared under the hub
    // lock before either peer leaves a room or its sockets are destroyed.
    Peer* watching = nullptr;
    domain::Call call;
    bool rtc = false, rtcH264 = false, rtcH264Send = false;
    bool rtcScreenFailed = false;
    std::string rtcId;
    domain::Rate chat, audio, screenAudioFrames, cameraFrames, screenFrames;
    void send(const Json& json);
    bool videoReady() const;
};

struct VideoConnection {
    Outbox& out;
    std::string sessionId, key;
};
