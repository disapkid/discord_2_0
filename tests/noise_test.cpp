#include <gtest/gtest.h>
#include "audio/noise_filter.hpp"
#include <cmath>
#include <cstdio>
#include <limits>
#include <random>
#include <vector>

namespace {
constexpr int block = 480;

TEST(Noise, BypassFrameCadenceAndReset) {
    NoiseFilter filter;
    std::vector<float> out;
    auto write = [&](float x) {
        ASSERT_TRUE(std::isfinite(x) && std::abs(x) <= 1.0f);
        out.push_back(x);
    };
    ASSERT_TRUE(!filter.enabled());
    filter.reset();
    for (float x : {-1.0f, -0.75f, 0.0f, 0.001f, 1.0f}) {
        filter.push(x, write);
        ASSERT_TRUE(out.size() == 1 && out.front() == x);
        out.clear();
    }

    ASSERT_TRUE(filter.enable(true) && filter.enabled());
    for (int i = 0; i < block - 1; ++i)
        filter.push(0.7f, write);
    ASSERT_TRUE(out.empty());
    ASSERT_TRUE(filter.enable(true)); // unchanged settings must preserve partial input
    filter.push(0.7f, write);
    ASSERT_TRUE(out.size() == block);
    for (int i = 0; i < 10 * block + 123; ++i)
        filter.push(float(std::sin(i * 0.04)), write);
    ASSERT_TRUE(out.size() == 11 * block);

    // Muting must flush both the 123 queued samples and the previous overlap.
    filter.reset();
    ASSERT_TRUE(filter.enabled());
    out.clear();
    for (int i = 0; i < 3 * block; ++i) {
        filter.push(0, write);
        ASSERT_TRUE(out.size() == std::size_t((i + 1) / block * block));
    }
    for (float x : out)
        ASSERT_TRUE(std::abs(x) < 1e-6f);

    out.clear();
    for (int i = 0; i < 4 * block; ++i) {
        const float bad[] = {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                             -std::numeric_limits<float>::infinity(), 2.0f, -2.0f};
        filter.push(bad[i % 5], write);
    }
    ASSERT_TRUE(out.size() == 4 * block);
    out.clear();
    filter.push(0.9f, write);
    ASSERT_TRUE(filter.enable(false) && !filter.enabled());
    filter.push(-0.2f, write);
    ASSERT_TRUE(out.size() == 1 && out[0] == -0.2f);
    out.clear();
    ASSERT_TRUE(filter.enable(true));
    for (int i = 0; i < block - 1; ++i)
        filter.push(0, write);
    ASSERT_TRUE(out.empty());
}

TEST(Noise, AttenuatesStationaryNoise) {
    NoiseFilter filter;
    ASSERT_TRUE(filter.enable(true));
    std::mt19937 generator(42);
    constexpr int samples = 2 * 48000, warmup = 48000 / 2;
    double before = 0, after = 0;
    int count = 0;
    bool nonzero = false;
    for (int i = 0; i < samples; ++i) {
        const float x = 0.2f * (float(generator()) / float(generator.max()) - 0.5f);
        if (i >= warmup)
            before += x * x;
        filter.push(x, [&](float y) {
            ASSERT_TRUE(std::isfinite(y) && std::abs(y) <= 1.0f);
            nonzero |= std::abs(y) > 1e-6f;
            if (count++ >= warmup)
                after += y * y;
        });
    }
    ASSERT_TRUE(count == samples && nonzero);
    ASSERT_TRUE(after < before * 0.5); // at least 3 dB on stationary synthetic noise
    std::printf("OK: bypass, frame cadence, mute reset, finite samples, noise reduction %.1f dB\n",
                10.0 * std::log10(before / std::max(after, 1e-30)));
}
} // namespace
