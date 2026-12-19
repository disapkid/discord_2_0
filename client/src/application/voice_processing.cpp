#include <livekit/audio_processing_module.h>
#include "application/voice_processing.hpp"
#include "protocol/livekit_runtime.hpp"
#include <algorithm>
#include <cmath>
#include <exception>

namespace {
livekit::AudioProcessingModule::Options options(bool suppressNoise) {
    livekit::AudioProcessingModule::Options config;
    config.echo_cancellation = true;
    config.auto_gain_control = true;
    config.high_pass_filter = true;
    config.noise_suppression = suppressNoise;
    return config;
}
} // namespace

struct VoiceProcessing::Processor {
    livekit::AudioProcessingModule apm;
    livekit::AudioFrame frame = livekit::AudioFrame::create(48000, 1, 480);
    explicit Processor(bool noise) : apm(options(noise)) {}
    void load(const Block& pcm) {
        std::transform(pcm.begin(), pcm.end(), frame.data().begin(), [](float x) {
            return static_cast<std::int16_t>(std::isfinite(x) ? std::clamp(x, -1.f, 1.f) * 32767.f : 0.f);
        });
    }
};

VoiceProcessing::VoiceProcessing() = default;
VoiceProcessing::~VoiceProcessing() = default;
bool VoiceProcessing::enabled() const {
    return bool(processor);
}
void VoiceProcessing::stop() {
    processor.reset();
}

bool VoiceProcessing::start(bool suppressNoise) {
    stop();
    if (!initializeLiveKit())
        return false;
    try {
        processor = std::make_unique<Processor>(suppressNoise);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

bool VoiceProcessing::render(const Block& samples, int delayMs) {
    if (!processor)
        return false;
    try {
        processor->load(samples);
        processor->apm.processReverseStream(processor->frame);
        processor->apm.setStreamDelayMs(std::clamp(delayMs, 0, 500));
        return true;
    } catch (const std::exception&) {
        stop();
        return false;
    }
}

bool VoiceProcessing::capture(Block& samples) {
    if (!processor)
        return false;
    try {
        processor->load(samples);
        processor->apm.processStream(processor->frame);
        const auto& pcm = processor->frame.data();
        std::transform(pcm.begin(), pcm.end(), samples.begin(), [](std::int16_t x) { return x / 32768.f; });
        return true;
    } catch (const std::exception&) {
        stop();
        return false;
    }
}
