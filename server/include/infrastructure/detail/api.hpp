#pragma once

#include "infrastructure/runtime.hpp"
#include <optional>
#include <string_view>

struct Peer;
struct VideoConnection;

namespace network {
// Drogon uses JsonCpp. Keep it in a separate translation unit from the
// application protocol and pass only the bytes and metadata of each request.
struct Upload {
    std::string channel, body, nonce, filename, content;
    std::optional<std::string> reply;
};

struct Reply {
    int status;
    std::string body, cookie{}, file{};
};

Reply error(int status, const std::string& message);

struct Api {
    Hub& hub;
    const FileStorage& files;
    const std::string& origin;

    bool authenticated(const std::string& session) const;
    Reply request(const std::string& path, bool post, const std::string& session, std::string_view body,
                  const Upload* upload) const;
};

class SocketPeer {
    Hub& hub;
    std::unique_ptr<Peer> chat;
    std::unique_ptr<VideoConnection> video;

  public:
    SocketPeer(Hub& hub, Outbox& out, std::string session, bool media);
    ~SocketPeer();
    bool start();
    bool receive(std::string data, bool binary);
    bool idle();
    void leave();
};
} // namespace network
