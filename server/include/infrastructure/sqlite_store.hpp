#pragma once

#include "application/store.hpp"

struct sqlite3;

class SqliteStore final : public Store {
  public:
    explicit SqliteStore(const std::string& path);
    ~SqliteStore() override;
    SqliteStore(const SqliteStore&) = delete;
    SqliteStore& operator=(const SqliteStore&) = delete;

    Json users() override;
    int addUser(const std::string& name, const std::string& hash) override;
    void setRole(int user, const std::string& role) override;
    void setBanned(int user, bool banned) override;
    bool isBanned(int user) override;
    std::pair<int, std::string> credentials(const std::string& name) override;
    void saveSession(int user, const std::string& digest, std::int64_t expires) override;
    int lookupSession(const std::string& digest, std::int64_t now) override;
    void revokeSession(const std::string& digest) override;

    Json channels() override;
    Json channelsFor(int user) override;
    Json addChannel(const std::string& name) override;
    Json voiceRooms() override;
    Json addVoiceRoom(const std::string& name) override;
    void renameChannel(int id, const std::string& name) override;
    Json deleteChannel(int id) override;
    Json openDM(int user, int peer) override;
    bool canRead(int user, int channel) override;
    bool isDM(int channel) override;
    int channelOf(int message) override;
    bool hasFile(int user, const std::string& id) override;

    Json history(int channel, int before = 0) override;
    Json search(int user, int channel, const std::string& query) override;
    Json pins(int channel) override;
    Json pin(int id) override;
    Json post(int user, int channel, const std::string& body, const std::string& nonce, int reply,
              const Json& file = nullptr) override;
    Json edit(int user, int id, const std::string& body) override;
    Json erase(int user, int id) override;
    Json react(int user, int id, const std::string& emoji) override;

  private:
    sqlite3* db_ = nullptr;
    Json message(int id);
};
