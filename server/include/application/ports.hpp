#pragma once

#include "domain/queues.hpp"
#include <cstdint>
#include <string>
#include <vector>

// Implemented by the system crypto provider. Session tokens never enter the database in plaintext.
namespace identity {
std::string token();
std::string digest(const std::string& value);
bool equal(const std::string& a, const std::string& b);
std::string passwordHash(const std::string& password, const std::string& salt);
} // namespace identity

class Attachments {
  public:
    virtual ~Attachments() = default;
    virtual void save(const std::string& id, const std::string& data) = 0;
    virtual void remove(const std::string& id) = 0;
};

// Producer side only. Implementations must not block on a network write while
// a chat or voice operation holds the hub lock.
class Outbox {
  public:
    virtual ~Outbox() = default;
    virtual void push(const std::string& data, ChatQueue::Kind kind = ChatQueue::Kind::Text) = 0;
    virtual void pushVideo(int sender, int kind, const VideoQueue::Packet& packet,
                           VideoQueue::Frame frame) = 0;
    virtual void discardVideo(int sender = 0, int kind = 0) = 0;
    virtual void discardScreenAudio() = 0;
    virtual void stop() = 0;
    virtual bool done() = 0;
};

// Optional encrypted multi-port UDP media transport implemented in infrastructure.
// Operations must never block on network I/O while the hub lock is held.
class UdpTransport {
  public:
    virtual ~UdpTransport() = default;
    virtual std::vector<std::uint16_t> ports() const = 0;
    virtual void registerPeer(std::uint64_t udpId, const std::string& udpKeyHex) = 0;
    virtual void unregisterPeer(std::uint64_t udpId) = 0;
    virtual void resetCall(std::uint64_t udpId) = 0;
    virtual bool sendAudio(std::uint64_t udpId, std::uint32_t callId, const std::string& data,
                           bool screenAudio) = 0;
    virtual bool sendVideo(std::uint64_t udpId, std::uint32_t callId, int sender, int kind,
                           const VideoQueue::Packet& packet, VideoQueue::Frame frame) = 0;
    virtual void discardVideo(std::uint64_t udpId, int sender = 0, int kind = 0) = 0;
    virtual void discardScreenAudio(std::uint64_t udpId) = 0;
    virtual bool videoActive(std::uint64_t udpId) const = 0;
};
