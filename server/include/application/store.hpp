#pragma once

#include "application/protocol.hpp"
#include <cstdint>
#include <utility>

// Storage boundary. Compound operations and their authorization checks are
// serialized by the caller. Database-specific transactions stay in the adapter.
class Store {
  public:
    virtual ~Store() = default;
    virtual Json users() = 0;
    virtual int addUser(const std::string& name, const std::string& hash) = 0;
    virtual void setRole(int user, const std::string& role) = 0;
    virtual void setBanned(int user, bool banned) = 0;
    virtual bool isBanned(int user) = 0;
    virtual std::pair<int, std::string> credentials(const std::string& name) = 0;
    virtual void saveSession(int user, const std::string& digest, std::int64_t expires) = 0;
    virtual int lookupSession(const std::string& digest, std::int64_t now) = 0;
    virtual void revokeSession(const std::string& digest) = 0;

    virtual Json channels() = 0;
    virtual Json channelsFor(int user) = 0;
    virtual Json addChannel(const std::string& name) = 0;
    virtual Json voiceRooms() = 0;
    virtual Json addVoiceRoom(const std::string& name) = 0;
    virtual void renameChannel(int id, const std::string& name) = 0;
    virtual Json deleteChannel(int id) = 0;
    virtual Json openDM(int user, int peer) = 0;
    virtual bool canRead(int user, int channel) = 0;
    virtual bool isDM(int channel) = 0;
    virtual int channelOf(int message) = 0;
    virtual bool hasFile(int user, const std::string& id) = 0;

    virtual Json history(int channel, int before = 0) = 0;
    virtual Json search(int user, int channel, const std::string& query) = 0;
    virtual Json pins(int channel) = 0;
    virtual Json pin(int id) = 0;
    virtual Json post(int user, int channel, const std::string& body, const std::string& nonce, int reply,
                      const Json& file = nullptr) = 0;
    virtual Json edit(int user, int id, const std::string& body) = 0;
    virtual Json erase(int user, int id) = 0;
    virtual Json react(int user, int id, const std::string& emoji) = 0;
};
