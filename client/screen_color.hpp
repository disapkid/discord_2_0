#pragma once
#include <QImage>

namespace screen {
// Windows scRGB uses linear-light half floats. A channel at 1.0 is 80 cd/m².
QImage fromScRgb(const void* pixels, int width, int height, int bytesPerLine, float sdrWhiteNits,
                 bool rotated = false);
inline QSize captureSize(int width, int height, bool rotated) {
    QSize size(width, height);
    const QSize limit = rotated ? QSize(1080, 1920) : QSize(1920, 1080);
    if (width > limit.width() || height > limit.height())
        size.scale(limit, Qt::KeepAspectRatio);
    return size;
}
inline float whiteScale(float nits) {
    return nits >= 80.f && nits <= 1000.f ? 80.f / nits : 1.f;
}
} // namespace screen
