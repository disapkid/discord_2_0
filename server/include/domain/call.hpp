#pragma once

#include <chrono>

namespace domain {
using Time = std::chrono::steady_clock::time_point;

class Rate {
    Time start;
    int count = 0;

  public:
    explicit Rate(Time now = std::chrono::steady_clock::now());
    bool allow(int maximum, std::chrono::seconds period = std::chrono::seconds(1),
               Time now = std::chrono::steady_clock::now());
};

enum class Stream { Voice, ScreenAudio, Camera, Screen };
enum class Codec { Jpeg, Vp8, H264 };

struct Call {
    int room = 0;
    bool muted = false, deaf = false, camera = false, screen = false;
    bool screenHD = false, screenVP8 = false, screenH264 = false, screenAudio = false;

    bool canWatch(const Call& host) const;
    bool canPublish(Stream stream) const;
    bool canReceive(const Call& sender, Stream stream, Codec codec, bool watching) const;
    bool allowRepair(Time now);

  private:
    Time previousRepair = Time::min(), lastRepair = Time::min();
};
} // namespace domain
