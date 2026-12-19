#pragma once

#include <memory>
#include <vector>

struct SwrContext;

// One instance per continuous PCM stream. Starting a new stream drops the
// filter history so a mute or a new call cannot replay buffered samples.
class Resampler {
  public:
    // Interleaved float PCM, one or two channels. Replaces output.
    bool convert(const float* input, int frames, int from, int to, int channels, std::vector<float>& output);

  private:
    struct Free {
        void operator()(SwrContext* context) const;
    };
    std::unique_ptr<SwrContext, Free> context;
    int sourceRate = 0, targetRate = 0, channelCount = 0;
    int leadingSilence = -1;

    bool configure(int from, int to, int channels);
    bool process(const float* input, int frames, std::vector<float>& output);
};
