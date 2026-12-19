#include "audio/resampler.hpp"
#include <algorithm>
#include <cstdint>
extern "C" {
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}

void Resampler::Free::operator()(SwrContext* context) const {
    swr_free(&context);
}

bool Resampler::configure(int from, int to, int channels) {
    AVChannelLayout layout{};
    av_channel_layout_default(&layout, channels);
    SwrContext* next = nullptr;
    const int result = swr_alloc_set_opts2(&next, &layout, AV_SAMPLE_FMT_FLT, to, &layout, AV_SAMPLE_FMT_FLT,
                                           from, 0, nullptr);
    av_channel_layout_uninit(&layout);
    context.reset(next);
    // Keep group delay near 1 ms or less even on an 8 kHz device.
    if (result < 0 || av_opt_set_int(next, "filter_size", 16, 0) < 0 || swr_init(next) < 0)
        return false;
    sourceRate = from;
    targetRate = to;
    channelCount = channels;
    leadingSilence = -1;
    // Prime once with one silent audio block, discarding the short startup
    // output. The filter then keeps its phase across arbitrary device reads.
    const int frames = from / 100;
    std::vector<float> silence(frames * channels), discard;
    return process(silence.data(), frames, discard);
}

bool Resampler::process(const float* input, int frames, std::vector<float>& output) {
    const int capacity = swr_get_out_samples(context.get(), frames);
    if (capacity < 0)
        return false;
    output.resize(size_t(capacity) * channelCount);
    const auto* in = reinterpret_cast<const uint8_t*>(input);
    auto* out = reinterpret_cast<uint8_t*>(output.data());
    const int written = swr_convert(context.get(), &out, capacity, &in, frames);
    if (written < 0)
        return false;
    output.resize(size_t(written) * channelCount);
    return true;
}

bool Resampler::convert(const float* input, int frames, int from, int to, int channels,
                        std::vector<float>& output) {
    output.clear();
    if (from < 100 || to < 100 || channels < 1 || channels > 2 || frames < 0 || (frames && !input))
        return false;
    if (!frames)
        return true;
    if (from == to) {
        context.reset();
        output.assign(input, input + size_t(frames) * channels);
        return true;
    }
    if ((!context || sourceRate != from || targetRate != to || channelCount != channels) &&
        !configure(from, to, channels)) {
        context.reset();
        return false;
    }
    // Prevent pre-ringing into the initial silence, including the delay of
    // any preceding conversion in the microphone or playback path.
    if (leadingSilence < 0) {
        const auto* end = input + size_t(frames) * channels;
        const auto* first = std::find_if(input, end, [](float x) { return x != 0; });
        if (first != end) {
            const int64_t delay = swr_get_delay(context.get(), int64_t(from) * to);
            leadingSilence = int((delay + ((first - input) / channels) * int64_t(to)) / from);
        }
    }
    if (!process(input, frames, output)) {
        context.reset();
        output.clear();
        return false;
    }
    if (leadingSilence > 0) {
        const int skip = std::min(leadingSilence, int(output.size() / channels));
        std::fill_n(output.begin(), skip * channels, 0.f);
        leadingSilence -= skip;
    }
    return true;
}
