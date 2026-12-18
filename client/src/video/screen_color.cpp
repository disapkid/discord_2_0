#include "video/screen_color.hpp"
#include <QColorSpace>
#include <QtCore/qfloat16.h>
#include <libyuv.h>
#include <array>
#include <cmath>
#include <cstring>

namespace screen {
namespace {
// Keep desktop midtones unchanged, then smoothly roll highlights toward SDR white.
// Match the same curve in screen_gpu_win.cpp. Rebuild only when the Windows slider changes.
struct Transfer {
    float scale = 0;
    std::array<quint8, 65536> table{};
    void prepare(float factor) {
        if (scale == factor)
            return;
        scale = factor;
        for (quint16 i = 0; i < 0x7c00; ++i) {
            qfloat16 half;
            std::memcpy(&half, &i, sizeof(half));
            const float x = float(half) * factor;
            const float tone = x <= 0.6f ? x : 1.f - 0.16f / (x - 0.2f);
            const float srgb =
                tone <= 0.0031308f ? 12.92f * tone : 1.055f * std::pow(tone, 1.f / 2.4f) - 0.055f;
            table[i] = quint8(std::lround(srgb * 255.f));
        }
        // Negative values and NaNs map to black. A positive infinity saturates.
        table[0x7c00] = 255;
    }
};
} // namespace

QImage fromScRgb(const void* pixels, int width, int height, int pitch, float whiteNits, bool rotated) {
    if (!pixels || width < 1 || height < 1 || width > 16384 || height > 16384 || pitch < width * 8 ||
        pitch > 1024 * 1024 || qint64(width) * height > 67108864)
        return {};
    thread_local Transfer lookup;
    lookup.prepare(whiteScale(whiteNits));
    QImage image(width, height, QImage::Format_RGB32);
    if (image.isNull())
        return {};
    const auto& t = lookup.table;
    for (int y = 0; y < height; ++y) {
        auto src = static_cast<const quint8*>(pixels) + qsizetype(y) * pitch;
        auto out = reinterpret_cast<QRgb*>(image.scanLine(y));
        for (int x = 0; x < width; ++x, src += 8) {
            quint16 rgb[3];
            std::memcpy(rgb, src, sizeof(rgb));
            out[x] = qRgb(t[rgb[0]], t[rgb[1]], t[rgb[2]]);
        }
    }
    const auto size = captureSize(width, height, rotated);
    if (size != image.size()) {
        QImage small(size, QImage::Format_RGB32);
        if (small.isNull() || libyuv::ARGBScale(image.constBits(), int(image.bytesPerLine()), width, height,
                                                small.bits(), int(small.bytesPerLine()), size.width(),
                                                size.height(), libyuv::kFilterBilinear))
            return {};
        image = std::move(small);
    }
    image.setColorSpace(QColorSpace::SRgb);
    return image;
}
} // namespace screen
