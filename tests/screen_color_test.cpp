#include <gtest/gtest.h>
#include "video/screen_color.hpp"
#include "video/screen_encoder.hpp"
#include "video/vp8.hpp"
#include <QColorSpace>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QtCore/qfloat16.h>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

namespace {
// DXGI_FORMAT_R16G16B16A16_FLOAT. All supported desktops are little endian.
struct Pixel {
    qfloat16 r, g, b, a;
    Pixel(float r, float g, float b) : r(r), g(g), b(b), a(1.f) {}
    explicit Pixel(float gray) : Pixel(gray, gray, gray) {}
};
static_assert(sizeof(Pixel) == 8 && Q_BYTE_ORDER == Q_LITTLE_ENDIAN);
constexpr float gray128 = 0.2158605f; // inverse sRGB transfer at 128/255

int neutral(QRgb pixel) {
    EXPECT_TRUE(qAlpha(pixel) == 255);
    EXPECT_TRUE(qRed(pixel) == qGreen(pixel) && qRed(pixel) == qBlue(pixel));
    return qRed(pixel);
}

TEST(ScreenColor, ToneMapsSdrWhite) {
    // A desktop's SDR white is user-configurable. The same content should
    // look the same on the wire, even when the capture's scRGB values change.
    for (float nits : {80.f, 160.f, 203.f, 320.f, 400.f}) {
        const float white = nits / 80.f;
        std::vector<Pixel> ramp;
        for (int i = 0; i <= 512; ++i)
            ramp.emplace_back(white * i / 64);
        ramp.emplace_back(white * gray128);
        const int width = int(ramp.size());
        auto image = screen::fromScRgb(ramp.data(), width, 1, width * 8, nits);
        ASSERT_TRUE(image.size() == QSize(width, 1) && image.format() == QImage::Format_RGB32);
        ASSERT_TRUE(image.colorSpace() == QColorSpace::SRgb);
        ASSERT_TRUE(neutral(image.pixel(0, 0)) == 0);
        ASSERT_TRUE(std::abs(neutral(image.pixel(64, 0)) - 235) <= 12);
        ASSERT_TRUE(std::abs(neutral(image.pixel(513, 0)) - 128) <= 10);
        int previous = 0, highlightSteps = 0;
        for (int i = 1; i <= 512; ++i) {
            const int value = neutral(image.pixel(i, 0));
            ASSERT_TRUE(value >= previous);
            if (i > 64 && value > previous)
                ++highlightSteps;
            previous = value;
        }
        ASSERT_TRUE(highlightSteps >= 3); // no flat clipping at desktop white
    }
}

TEST(ScreenColor, PitchAndInvalidPixels) {
    // Two pixels per row plus one magenta padding pixel. Use raw half bits to
    // check channel order and special values independently of float conversion.
    constexpr quint16 one = 0x3c00, nan = 0x7e00, inf = 0x7c00, negInf = 0xfc00;
    const quint16 rows[][3][4] = {
        {{one, 0, 0, one}, {nan, nan, nan, one}, {one, 0, one, one}},
        {{inf, inf, inf, one}, {0, 0, one, one}, {one, 0, one, one}},
        {{0, one, 0, one}, {negInf, negInf, negInf, one}, {one, 0, one, one}},
        {{0xbc00, 0, 0, one}, {one, one, one, one}, {one, 0, one, one}},
    };
    auto image = screen::fromScRgb(rows, 2, 4, 24, 80);
    ASSERT_TRUE(image.size() == QSize(2, 4));
    const auto r = image.pixel(0, 0), b = image.pixel(1, 1), g = image.pixel(0, 2);
    ASSERT_TRUE(qRed(r) > 200 && qGreen(r) < 10 && qBlue(r) < 10);
    ASSERT_TRUE(qGreen(g) > 200 && qRed(g) < 10 && qBlue(g) < 10);
    ASSERT_TRUE(qBlue(b) > 200 && qRed(b) < 10 && qGreen(b) < 10);
    // The fallback for non-finite channels may vary. Equal inputs must stay
    // neutral, opaque and isolated from adjacent pixels.
    neutral(image.pixel(1, 0));
    neutral(image.pixel(0, 1));
    neutral(image.pixel(1, 2));
    ASSERT_TRUE(neutral(image.pixel(0, 3)) == 0);
    ASSERT_TRUE(std::abs(neutral(image.pixel(1, 3)) - 235) <= 12);
    ASSERT_TRUE(screen::fromScRgb(nullptr, 2, 4, 24, 80).isNull());
    for (int stride : {-24, 0, 8, 15})
        ASSERT_TRUE(screen::fromScRgb(rows, 2, 4, stride, 80).isNull());
    for (int invalid : {-1, 0}) {
        ASSERT_TRUE(screen::fromScRgb(rows, invalid, 4, 24, 80).isNull());
        ASSERT_TRUE(screen::fromScRgb(rows, 2, invalid, 24, 80).isNull());
    }
    ASSERT_TRUE(screen::fromScRgb(rows, std::numeric_limits<int>::max(), 1, 24, 80).isNull());
}

TEST(ScreenColor, RotationAndScaling) {
    // Both orientations should fit the stream before the final display rotation.
    const std::vector<Pixel> gray(2560 * 1440, Pixel(gray128));
    for (bool rotated : {false, true}) {
        const int w = rotated ? 1440 : 2560, h = rotated ? 2560 : 1440;
        const auto image = screen::fromScRgb(gray.data(), w, h, w * 8, 80, rotated);
        ASSERT_TRUE(image.size() == (rotated ? QSize(1080, 1920) : QSize(1920, 1080)));
        ASSERT_TRUE(image.colorSpace() == QColorSpace::SRgb);
        ASSERT_TRUE(std::abs(neutral(image.pixel(image.width() - 1, image.height() - 1)) - 128) <= 10);
    }
}

TEST(ScreenColor, ColorBarsThroughJpegAndVp8) {
    constexpr int width = 640, height = 360;
    constexpr float white = 2.5f; // 200 nits
    const std::array<Pixel, 8> bars{Pixel(0),           Pixel(gray128 * white), Pixel(white, 0, 0),
                                    Pixel(0, white, 0), Pixel(0, 0, white),     Pixel(white, white / 2, 0),
                                    Pixel(white),       Pixel(6 * white)};
    std::vector<Pixel> pixels;
    pixels.reserve(width * height);
    for (int y = 0; y < height; ++y)
        for (const auto& bar : bars)
            pixels.insert(pixels.end(), width / bars.size(), bar);
    const auto image = screen::fromScRgb(pixels.data(), width, height, width * 8, 200);
    ASSERT_TRUE(image.size() == QSize(width, height));
    const auto jpeg = screen::Encoder().encode(image, 0, screen::Auto, true, 0).packet;
    ASSERT_TRUE(!jpeg.isEmpty() && jpeg[0] == 2);
    const auto still = QImage::fromData(jpeg.mid(1), "JPEG");
    ASSERT_TRUE(still.size() == image.size());
    const auto vp8 = screen::VideoEncoder().encode(image, 0, 0, true);
    ASSERT_TRUE(screen::isKeyframe(vp8));
    const auto video = screen::VideoDecoder().decode(vp8);
    ASSERT_TRUE(video.size() == QSize(1920, 1080));
    // Sample the interior of each bar, away from subsampled chroma boundaries.
    for (const auto* decoded : {&still, &video}) {
        for (int i = 0; i < int(bars.size()); ++i) {
            auto sample = [i](const QImage& frame) {
                return frame.pixel((2 * i + 1) * frame.width() / 16, frame.height() / 2);
            };
            const auto before = sample(image), after = sample(*decoded);
            ASSERT_TRUE(std::abs(qRed(after) - qRed(before)) <= 10);
            ASSERT_TRUE(std::abs(qGreen(after) - qGreen(before)) <= 10);
            ASSERT_TRUE(std::abs(qBlue(after) - qBlue(before)) <= 10);
        }
    }
}

TEST(ScreenColor, Benchmark) {
    if (!qEnvironmentVariableIntValue("KRUG_BENCH_SCRGB"))
        GTEST_SKIP() << "Set KRUG_BENCH_SCRGB to benchmark";
    constexpr int width = 1920, height = 1080, frames = 30;
    std::vector<Pixel> data;
    data.reserve(width * height);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            data.emplace_back(x / 240.f, y / 640.f, (x ^ y) / 800.f);
    QElapsedTimer timer;
    for (int i = -1; i < frames; ++i) {
        if (i == 0)
            timer.start();
        ASSERT_TRUE(!screen::fromScRgb(data.data(), width, height, width * 8, 200).isNull());
    }
    std::printf("scRGB 1080p conversion only: %.2f ms/frame\n", timer.nsecsElapsed() / 1e6 / frames);
}
} // namespace
