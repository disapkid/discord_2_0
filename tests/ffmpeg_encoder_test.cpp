#include <gtest/gtest.h>
#include "domain/stream.hpp"
#include "protocol/video_packet.hpp"
#include "video/ffmpeg_encoder.hpp"
#include "video/frame_converter.hpp"
#include "video/h264_packet.hpp"
#include "video/screen_h264.hpp"
#include <QCoreApplication>
#include <QtEndian>
#include <cstdio>

namespace {
TEST(Ffmpeg, ConvertsNv12WithPadding) {
    using namespace screen::stream;
    constexpr int yStride = width + 32, uvStride = width + 64;
    QByteArray y(yStride * height, 'x'), uv(uvStride * height / 2, 'x');
    auto* luma = reinterpret_cast<quint8*>(y.data());
    auto* chroma = reinterpret_cast<quint8*>(uv.data());
    screen::FrameConverter converter;
    QImage square(201, 201, QImage::Format_RGB888);
    square.fill(Qt::red);
    ASSERT_TRUE(!converter.toNv12(square, luma, width - 1, chroma, uvStride));
    ASSERT_TRUE(converter.toNv12(square, luma, yStride, chroma, uvStride));
    // Limited BT.709 red, black pillars and untouched padding on both planes.
    const int center = width / 2;
    ASSERT_TRUE(luma[center] >= 61 && luma[center] <= 65);
    ASSERT_TRUE(chroma[center] >= 100 && chroma[center] <= 105 && chroma[center + 1] >= 237);
    for (int row = 0; row < height; ++row) {
        const auto* line = luma + yStride * row;
        ASSERT_TRUE(line[0] == 16 && line[width - 1] == 16 && line[width] == 'x');
    }
    for (int row = 0; row < height / 2; ++row) {
        const auto* line = chroma + uvStride * row;
        ASSERT_TRUE(line[0] == 128 && line[width - 1] == 128 && line[width] == 'x');
    }
}

TEST(Ffmpeg, RequiresIdrForRestart) {
    // A P slice is never a substitute for the IDR required by a new viewer.
    const auto delta = QByteArray::fromHex("0000000141e22001fe18");
    const auto packet = screen::h264Packet(delta, 17, false);
    ASSERT_TRUE(screen::isH264(packet) && !screen::isKeyframe(packet));
    ASSERT_TRUE(qFromLittleEndian<quint32>(packet.constData() + 6) == 17);
    ASSERT_TRUE(screen::h264Packet(delta, 18, true).isEmpty());
    ASSERT_TRUE(screen::h264Packet(QByteArray::fromHex("00000165b849"), 18, true).isEmpty());
}
} // namespace

TEST(Ffmpeg, HardwareRoundTrip) {
    screen::FfmpegEncoder encoder;
    ASSERT_TRUE(encoder.name().isEmpty() && encoder.encode({}, 0, 0, true).isEmpty());
    QImage image(960, 540, QImage::Format_RGB32);
    image.fill(Qt::red);
    auto packet = encoder.encode(image, 0, 0, true);
    if (packet.isEmpty()) {
        ASSERT_TRUE(encoder.name().isEmpty());
        std::puts("NV12 and IDR checks passed. No compatible hardware encoder, GPU round trip skipped.");
        ASSERT_FALSE(qEnvironmentVariableIntValue("KRUG_REQUIRE_FFMPEG_ENCODER"));
        GTEST_SKIP() << "Hardware encoder unavailable";
    }
    ASSERT_TRUE(!encoder.name().isEmpty() && screen::canDecodeH264());
    screen::H264Decoder decoder;
    for (quint32 i = 0; i < 12; ++i) {
        const bool join = i == 5;
        if (join) {
            image.fill(Qt::blue);
            decoder.reset();
        }
        if (i)
            packet = encoder.encode(image, 17 * i, i >= 9 ? 1 : 0, join);
        ASSERT_TRUE(screen::isH264(packet));
        ASSERT_TRUE(qFromLittleEndian<quint32>(packet.constData() + 6) == i);
        if (!i || join || i == 9)
            ASSERT_TRUE(screen::isKeyframe(packet));
        const QImage output = decoder.decode(packet);
        ASSERT_TRUE(output.size() == QSize(screen::stream::width, screen::stream::height));
        const QRgb pixel = output.pixel(960, 540);
        ASSERT_TRUE(i < 5 ? qRed(pixel) > 200 && qBlue(pixel) < 40 : qBlue(pixel) > 200 && qRed(pixel) < 40);
    }
    std::printf("H.264 round trip, viewer join and pressure change passed on %s\n",
                qPrintable(encoder.name()));
}
