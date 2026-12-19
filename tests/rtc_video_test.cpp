#include "network/detail/rtc_video.hpp"
#include <gtest/gtest.h>

namespace {
TEST(RtcVideo, PaddedOddFramesKeepColorsAndReuseStorage) {
    constexpr int w = 65, h = 37, stride = 4 * w + 12;
    QByteArray pixels(stride * h, 0);
    livekit::VideoFrame frame;
    const auto* buffer = frame.data();
    for (auto format : {QImage::Format_RGB32, QImage::Format_ARGB32, QImage::Format_RGBA8888,
                        QImage::Format_RGBX8888, QImage::Format_ARGB32_Premultiplied}) {
        SCOPED_TRACE(int(format));
        QImage source(reinterpret_cast<uchar*>(pixels.data()), w, h, stride, format);
        const int alpha = format == QImage::Format_ARGB32_Premultiplied ? 128 : 255;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                source.setPixelColor(x, y, y < 16 ? QColor(255, 0, 0, alpha) : QColor(0, 0, 255, alpha));
        ASSERT_TRUE(rtc::prepareFrame(source, frame));
        EXPECT_EQ(frame.type(), livekit::VideoBufferType::I420);
        EXPECT_EQ(frame.dataSize(), size_t(w * h + 2 * 33 * 19));
        if (buffer)
            EXPECT_EQ(frame.data(), buffer);
        buffer = frame.data();
        auto result = rtc::readFrame(frame);
        ASSERT_EQ(result.size(), source.size());
        EXPECT_GT(result.pixelColor(0, 0).red(), 245);
        EXPECT_GT(result.pixelColor(w - 1, h - 1).blue(), 245);
        EXPECT_EQ(result.pixelColor(0, 0).alpha(), 255);
        source.fill(Qt::green);
        ASSERT_TRUE(rtc::prepareFrame(source, frame));
        EXPECT_EQ(frame.data(), buffer);
        EXPECT_GT(rtc::readFrame(frame).pixelColor(0, 0).green(), 245);
        EXPECT_GT(result.pixelColor(0, 0).red(), 245);
    }
}

TEST(RtcVideo, ResizesAndRejectsInvalidFrames) {
    auto frame = livekit::VideoFrame::create(64, 36, livekit::VideoBufferType::RGBA);
    EXPECT_TRUE(rtc::readFrame(frame).isNull());
    EXPECT_FALSE(rtc::prepareFrame({}, frame));
    EXPECT_FALSE(rtc::prepareFrame(QImage(1921, 10, QImage::Format_RGB32), frame));
    EXPECT_FALSE(rtc::validSize(1920, 1081));
    for (QSize size : {QSize(64, 36), QSize(1920, 1080), QSize(1280, 720), QSize(1080, 1920)}) {
        QImage source(size, QImage::Format_RGB32);
        source.fill(Qt::blue);
        ASSERT_TRUE(rtc::prepareFrame(source, frame));
        const auto result = rtc::readFrame(frame);
        ASSERT_EQ(result.size(), size);
        EXPECT_GT(result.pixelColor(size.width() - 1, size.height() - 1).blue(), 245);
    }
}
} // namespace
