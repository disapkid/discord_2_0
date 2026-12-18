#pragma once
#include <QImage>
#include <cstdint>

namespace screen {
class FrameConverter {
    QImage scaled;

  public:
    QImage fit(const QImage& image);
    bool toNv12(const QImage& image, uint8_t* y, int strideY, uint8_t* uv, int strideUV);
};
} // namespace screen
