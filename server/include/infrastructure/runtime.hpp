#pragma once

#include "application/ports.hpp"
#include "domain/udp_media.hpp"

class Hub;

struct Settings {
    std::string host, origin, database, name;
    int port;
    bool closed;
    domain::udp::PortConfig udpPorts;
};

Settings readSettings();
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
