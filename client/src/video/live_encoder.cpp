#include "video/live_encoder.hpp"
#include "video/ffmpeg_encoder.hpp"
#include "video/vp8.hpp"
#include "domain/stream.hpp"
#ifdef Q_OS_WIN
#include "platform/windows/screen_nvenc_win.hpp"
#endif
namespace screen {
struct LiveEncoder::State {
    VideoEncoder software;
#ifdef Q_OS_WIN
    std::unique_ptr<NvEncoder> native;
    stream::Retry nativeRetry;
#endif
    std::unique_ptr<FfmpegEncoder> ffmpeg;
    stream::Retry ffmpegRetry;
    QString engine;

    template <class Encoder>
    QByteArray attempt(std::unique_ptr<Encoder>& encoder, stream::Retry& retry, const QImage& image,
                       qint64 now, int pressure, bool key) {
        if (!retry.available(now))
            return {};
        if (!encoder) {
            encoder = std::make_unique<Encoder>();
            key = true;
        }
        auto data = encoder->encode(image, now, pressure, key);
        if (data.isEmpty()) {
            encoder.reset();
            retry.failed(now);
        } else {
            retry.succeeded();
        }
        return data;
    }
};
LiveEncoder::LiveEncoder() = default;
LiveEncoder::~LiveEncoder() = default;
QString LiveEncoder::name() const {
    return state ? state->engine : QString{};
}
QByteArray LiveEncoder::encode(const QImage& image, qint64 now, int pressure, bool key, bool allowH264) {
    if (image.isNull())
        return {};
    if (!state)
        state = std::make_unique<State>();
    auto& s = *state;
    if (allowH264) {
#ifdef Q_OS_WIN
        auto native = s.attempt(s.native, s.nativeRetry, image, now, pressure, key);
        if (!native.isEmpty()) {
            s.ffmpeg.reset();
            s.engine = "H.264 · NVENC";
            return native;
        }
#endif
        auto packet = s.attempt(s.ffmpeg, s.ffmpegRetry, image, now, pressure, key);
        if (!packet.isEmpty()) {
            s.engine = "H.264 · " + s.ffmpeg->name();
            return packet;
        }
    } else {
#ifdef Q_OS_WIN
        s.native.reset();
#endif
        s.ffmpeg.reset();
    }
    key = key || s.engine != "VP8";
    s.engine = "VP8";
    return s.software.encode(image, now, pressure, key);
}
} // namespace screen
