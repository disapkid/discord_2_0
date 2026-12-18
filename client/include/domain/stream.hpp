#pragma once
#include <cstdint>

// Room-wide media limits. No dependency on a codec, GUI or transport.
namespace screen::stream {
inline constexpr int width = 1920;
inline constexpr int height = 1080;
inline constexpr int fps = 60;
inline constexpr int keyInterval = 45;
inline constexpr int keyIntervalMs = keyInterval * 1000 / fps;
inline constexpr int packetLimit = 1000000;
constexpr int bitrate(int pressure) {
    return pressure <= 0 ? 12000000 : pressure == 1 ? 8000000 : 4500000;
}

// Retry device loss on previously working hardware, without probing a missing driver every frame.
class Retry {
    bool worked = false;
    std::int64_t next = 0;

  public:
    bool available(std::int64_t now) const { return next >= 0 && now >= next; }
    void succeeded() { worked = true; }
    void failed(std::int64_t now) { next = worked ? now + 5000 : -1; }
};
} // namespace screen::stream
