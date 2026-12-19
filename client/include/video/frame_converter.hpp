#pragma once
#include <QImage>
#include <cstdint>

namespace screen {
class FrameConverter {
    QImage scaled;

  public:
    enum class Matrix { Bt709, Bt601 };
    QImage fit(const QImage& image);
    bool toNv12(const QImage& image, uint8_t* y, int strideY, uint8_t* uv, int strideUV,
                Matrix matrix = Matrix::Bt709);
};
} // namespace screen
