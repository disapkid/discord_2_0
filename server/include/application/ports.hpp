#pragma once

#include "domain/queues.hpp"
#include <string>
#include <vector>

// Implemented by the system crypto provider. Session tokens never enter the database in plaintext.
namespace identity {
std::string token();
std::string digest(const std::string& value);
bool equal(const std::string& a, const std::string& b);
std::string passwordHash(const std::string& password, const std::string& salt);
} // namespace identity

// Sign locally and enqueue room shutdown. Neither operation waits for a network response.
class RtcControl {
  public:
    using Sources = std::vector<std::string>;
    virtual ~RtcControl() = default;
    virtual const std::string& url() const = 0;
    virtual std::string issue(const std::string& room, int user, bool subscribe, const Sources& publish,
                              std::int64_t now) const = 0;
    virtual void retire(const std::string& room) = 0;
};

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
