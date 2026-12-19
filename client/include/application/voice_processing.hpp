#pragma once
#include <array>
#include <memory>

class VoiceProcessing {
  public:
    using Block = std::array<float, 480>; // 10 ms mono, 48 kHz
    VoiceProcessing();
    ~VoiceProcessing();
    bool start(bool suppressNoise);
    void stop();
    bool enabled() const;
    bool render(const Block& samples, int delayMs);
    bool capture(Block& samples);

  private:
    struct Processor;
    std::unique_ptr<Processor> processor;
};
