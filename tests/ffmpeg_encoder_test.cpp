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

TEST(Ffmpeg, WebRtcNv12MatchesLimitedBt601) {
    using namespace screen::stream;
    constexpr int stride = width + 32;
    QByteArray y(stride * height, 'x'), uv(stride * height / 2, 'x');
    auto* luma = reinterpret_cast<quint8*>(y.data());
    auto* chroma = reinterpret_cast<quint8*>(uv.data());
    QImage image(width, height, QImage::Format_RGB32);
    image.fill(Qt::red);
    screen::FrameConverter converter;
    ASSERT_TRUE(converter.toNv12(image, luma, stride, chroma, stride, screen::FrameConverter::Matrix::Bt601));
    for (int row : {0, height / 2 - 1}) {
        const auto* yy = luma + 2 * row * stride;
        const auto* cc = chroma + row * stride;
        EXPECT_NEAR(yy[width - 1], 81, 2);
        EXPECT_NEAR(cc[width - 2], 90, 2);
        EXPECT_NEAR(cc[width - 1], 240, 2);
        EXPECT_EQ(yy[width], 'x');
        EXPECT_EQ(cc[width], 'x');
    }
}

TEST(Ffmpeg, WebRtcRequiresConstrainedBaselineLevel42AtRestart) {
    constexpr auto profile = screen::H264Profile::ConstrainedBaseline42;
    const auto sps = QByteArray::fromHex("000000016742402ada0280");
    const auto pps = QByteArray::fromHex("00000168ce3880");
    const auto idr = QByteArray::fromHex("00000165b849");
    ASSERT_TRUE(screen::checkAccessUnit(sps + pps + idr, true, profile));
    EXPECT_FALSE(screen::checkAccessUnit(sps + idr, true, profile));
    EXPECT_FALSE(screen::checkAccessUnit(pps + idr, true, profile));
    for (const auto& wrongSps : {QByteArray::fromHex("0000016764002ada0280"), // High
                                 QByteArray::fromHex("0000016742002ada0280"), // Baseline
                                 QByteArray::fromHex("00000167424029da0280"), // Level 4.1
                                 QByteArray::fromHex("000001674240")}) {
        EXPECT_FALSE(screen::checkAccessUnit(wrongSps + pps + idr, true, profile));
        EXPECT_FALSE(screen::checkAccessUnit(sps + wrongSps + pps + idr, true, profile));
    }
}

TEST(Ffmpeg, WebRtcVaapiProducesAnnexBOrReportsUnavailable) {
    using namespace screen::stream;
    screen::FfmpegEncoder encoder;
    QImage image(width, height, QImage::Format_RGB32);
    image.fill(Qt::red);
    EXPECT_TRUE(encoder.encodeVaapi({}, 0, bitrate(0), false).isEmpty());
    EXPECT_TRUE(encoder.encodeVaapi(QImage(1280, 720, QImage::Format_RGB32), 0, bitrate(0), false).isEmpty());
    EXPECT_TRUE(encoder.encodeVaapi(image, 0, 0, false).isEmpty());
    EXPECT_TRUE(encoder.encodeVaapi(image, 0, bitrate(0) + 1, false).isEmpty());
    ASSERT_TRUE(encoder.name().isEmpty());
    const bool available = screen::FfmpegEncoder::vaapiAvailable();
    auto bytes = encoder.encodeVaapi(image, 0, bitrate(0), false);
    if (bytes.isEmpty()) {
        EXPECT_TRUE(encoder.name().isEmpty());
        ASSERT_FALSE(qEnvironmentVariableIntValue("KRUG_REQUIRE_RTC_VAAPI"));
        std::puts("VAAPI H.264 unavailable. Verified the WebRTC fallback signal.");
        return;
    }
    ASSERT_TRUE(available);
    ASSERT_EQ(encoder.name(), QStringLiteral("VAAPI"));
    constexpr auto profile = screen::H264Profile::ConstrainedBaseline42;
    ASSERT_TRUE(screen::checkAccessUnit(bytes, true, profile));
    ASSERT_TRUE(screen::checkAccessUnit(encoder.encodeVaapi(image, 17, bitrate(0), false), false));
    image.fill(Qt::blue);
    ASSERT_TRUE(screen::checkAccessUnit(encoder.encodeVaapi(image, 34, bitrate(0), true), true, profile));
    ASSERT_TRUE(screen::checkAccessUnit(encoder.encodeVaapi(image, 51, bitrate(1), false), true, profile));
    ASSERT_TRUE(screen::checkAccessUnit(encoder.encodeVaapi(image, 68, bitrate(1), false), false));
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
