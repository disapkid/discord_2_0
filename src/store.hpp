#pragma once

#include <nlohmann/json.hpp>

#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>

struct sqlite3;
using Json = nlohmann::json;

struct UserError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// The caller serializes access, including the read/modify/write operations.
class Store {
  public:
    explicit Store(const std::string& path);
    ~Store();
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;

    Json users();
    int addUser(const std::string& name, const std::string& hash);
    void setRole(int user, const std::string& role);
    void setBanned(int user, bool banned);
    bool isBanned(int user);
    std::pair<int, std::string> credentials(const std::string& name);
    void saveSession(int user, const std::string& digest, std::int64_t expires);
    int lookupSession(const std::string& digest, std::int64_t now);
    void revokeSession(const std::string& digest);

    Json channels();
    Json channelsFor(int user);
    Json addChannel(const std::string& name);
    Json voiceRooms();
    Json addVoiceRoom(const std::string& name);
    void renameChannel(int id, const std::string& name);
    Json deleteChannel(int id);
    Json openDM(int user, int peer);
    bool canRead(int user, int channel);
    bool isDM(int channel);
    int channelOf(int message);
    bool hasFile(int user, const std::string& id);

    Json history(int channel, int before = 0);
    Json search(int user, int channel, const std::string& query);
    Json pins(int channel);
    Json pin(int id);
    Json post(int user, int channel, const std::string& body, const std::string& nonce, int reply,
              const Json& file = nullptr);
    Json edit(int user, int id, const std::string& body);
    Json erase(int user, int id);
    Json react(int user, int id, const std::string& emoji);

  private:
    sqlite3* db_ = nullptr;
    Json message(int id);
};
