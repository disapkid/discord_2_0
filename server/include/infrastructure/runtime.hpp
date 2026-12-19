#pragma once

#include "application/ports.hpp"
#include <memory>

class Hub;

struct Settings {
    std::string host, origin, database, name;
    int port;
    bool closed;
};

Settings readSettings();
std::unique_ptr<RtcControl> readLiveKit();
std::unique_ptr<RtcControl> makeLiveKit(std::string url, std::string key, std::string secret, std::string api);
std::string invitation(const std::string& database);

class FileStorage final : public Attachments {
    const std::string directory;

  public:
    explicit FileStorage(std::string directory);
    void save(const std::string& id, const std::string& data) override;
    void remove(const std::string& id) override;
    std::string pathFor(const std::string& id) const;
};

bool serve(const Settings& settings, Hub& hub, const FileStorage& files);
