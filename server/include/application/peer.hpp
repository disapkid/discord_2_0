#pragma once

#include "application/ports.hpp"
#include "application/protocol.hpp"
#include "domain/call.hpp"
#include <cstdint>

struct Peer {
    Peer(Outbox& out, std::string sessionId);
    Outbox& out;
    const std::string sessionId, videoKey, udpKey;
    const std::uint64_t udpId;
    std::uint32_t udpCallId = 0;
    std::uint32_t nextUdpCallSeq = 0;
    int id = 0;
    std::int64_t recheck = 0;
    Outbox* video = nullptr;
    // Both endpoints are connections, not accounts. Cleared under the hub
    // lock before either peer leaves a room or its sockets are destroyed.
    Peer* watching = nullptr;
    domain::Call call;
    domain::Rate chat, audio, screenAudioFrames, cameraFrames, screenFrames;
    void send(const Json& json);
    bool videoReady() const;
};

struct VideoConnection {
    Outbox& out;
    std::string sessionId, key;
};
