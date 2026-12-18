#pragma once

#include <rnnoise.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <memory>

// Mono 48 kHz. RNNoise expects floating-point samples in the signed PCM16 range.
class NoiseFilter {
    static constexpr int frameSize = 480;
    static constexpr float scale = 32768.0f;
    std::unique_ptr<DenoiseState, decltype(&rnnoise_destroy)> state{nullptr, rnnoise_destroy};
    std::array<float, frameSize> input{}, output{};
    int buffered = 0;

    static float normalized(float x) { return std::isfinite(x) ? std::clamp(x, -1.0f, 1.0f) : 0.0f; }

  public:
    bool enabled() const { return bool(state); }

    bool enable(bool on) {
        if (on == enabled())
            return true;
        if (!on) {
            state.reset();
            reset();
            return true;
        }
        if (rnnoise_get_frame_size() != frameSize)
            return false;
        state.reset(rnnoise_create(nullptr));
        return enabled();
    }

    void reset() {
        buffered = 0;
        input.fill(0);
        output.fill(0);
        // Discard the model's overlap and recurrent history as well as partial input.
        if (state)
            rnnoise_init(state.get(), nullptr);
    }

    template <class Write> void push(float sample, Write write) {
        if (!state) {
            write(sample);
            return;
        }
        input[buffered++] = normalized(sample) * scale;
        if (buffered < frameSize)
            return;
        buffered = 0;
        rnnoise_process_frame(state.get(), output.data(), input.data());
        for (float x : output)
            write(normalized(x / scale));
    }
};
