#pragma once

#include "application/ports.hpp"
#include "domain/udp_media.hpp"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class Hub;

// Multi-port XChaCha20-Poly1305 encrypted UDP relay for voice, system audio and video.
class UdpServer final : public UdpTransport {
  public:
    UdpServer(const std::string& bindHost, const domain::udp::PortConfig& config);
    ~UdpServer() override;

    UdpServer(const UdpServer&) = delete;
    UdpServer& operator=(const UdpServer&) = delete;

    void start(Hub& hub);
    void stop();

    std::vector<std::uint16_t> ports() const override;
    void registerPeer(std::uint64_t udpId, const std::string& udpKeyHex) override;
    void unregisterPeer(std::uint64_t udpId) override;
    void resetCall(std::uint64_t udpId) override;
    bool sendAudio(std::uint64_t udpId, std::uint32_t callId, const std::string& data,
                   bool screenAudio) override;
    bool sendVideo(std::uint64_t udpId, std::uint32_t callId, int sender, int kind,
                   const VideoQueue::Packet& packet, VideoQueue::Frame frame) override;
    void discardVideo(std::uint64_t udpId, int sender = 0, int kind = 0) override;
    void discardScreenAudio(std::uint64_t udpId) override;
    bool videoActive(std::uint64_t udpId) const override;

  private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
