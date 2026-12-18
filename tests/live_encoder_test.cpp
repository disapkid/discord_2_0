#include <gtest/gtest.h>
#include "domain/stream.hpp"
#include "video/live_encoder.hpp"
#include "video/screen_h264.hpp"
#include "video/vp8.hpp"
#include <QCoreApplication>
#include <cstdio>

TEST(LiveEncoder, RetryAfterDeviceLoss) {
    using namespace screen;
    stream::Retry retry;
    ASSERT_TRUE(retry.available(0));
    retry.succeeded();
    retry.failed(400);
    ASSERT_TRUE(!retry.available(5399) && retry.available(5400));
    stream::Retry absent;
    absent.failed(0);
    ASSERT_TRUE(!absent.available(60000));
}
TEST(LiveEncoder, CodecSwitchAndFallback) {
    using namespace screen;
    LiveEncoder encoder;
    QImage source(1280, 720, QImage::Format_RGB32);
    source.fill(Qt::red);
    VideoDecoder software;
    auto first = encoder.encode(source, 0, 0, false, false);
    ASSERT_TRUE(isVp8(first) && isKeyframe(first) && !software.decode(first).isNull());
    const auto hw = encoder.encode(source, 17, 0, true, canDecodeH264());
    ASSERT_TRUE(!hw.isEmpty() && isKeyframe(hw));
    std::printf("Broadcast encoder: %s\n", qPrintable(encoder.name()));
    if (isH264(hw)) {
        H264Decoder decoder;
        auto frame = decoder.decode(hw);
        ASSERT_TRUE(!frame.isNull() && qRed(frame.pixel(960, 540)) > 200);
        std::printf("Viewer decoder: %s\n", qPrintable(decoder.name()));
    } else {
        ASSERT_TRUE(isVp8(hw) && encoder.name() == "VP8");
        if (qEnvironmentVariableIntValue("KRUG_REQUIRE_HARDWARE"))
            FAIL() << "Required hardware is unavailable";
    }
    source.fill(Qt::blue);
    const auto legacy = encoder.encode(source, 34, 0, true, false);
    ASSERT_TRUE(isVp8(legacy) && isKeyframe(legacy));
    auto frame = software.decode(legacy);
    ASSERT_TRUE(!frame.isNull() && qBlue(frame.pixel(960, 540)) > 200);
}
