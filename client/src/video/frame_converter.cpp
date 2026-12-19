#include "video/frame_converter.hpp"
#include "domain/stream.hpp"
#include <libyuv.h>
#include <algorithm>
#include <cstring>

namespace screen {
using stream::height;
using stream::width;

QImage FrameConverter::fit(const QImage& image) {
    const bool bgra = image.format() == QImage::Format_RGB32 || image.format() == QImage::Format_ARGB32 ||
                      image.format() == QImage::Format_ARGB32_Premultiplied;
    QImage src = bgra ? image : image.convertToFormat(QImage::Format_RGB32);
    if (src.isNull())
        return {};
    QSize size = src.size().scaled(width, height, Qt::KeepAspectRatio);
    const int w = std::max(2, size.width() & ~1), h = std::max(2, size.height() & ~1);
    if (src.size() == QSize(w, h))
        return src;
    if (scaled.size() != QSize(w, h))
        scaled = QImage(w, h, QImage::Format_RGB32);
    if (scaled.isNull() ||
        libyuv::ARGBScale(src.constBits(), int(src.bytesPerLine()), src.width(), src.height(), scaled.bits(),
                          int(scaled.bytesPerLine()), w, h, libyuv::kFilterBilinear) != 0)
        return {};
    return scaled;
}

bool FrameConverter::toNv12(const QImage& image, uint8_t* y, int strideY, uint8_t* uv, int strideUV,
                            Matrix matrix) {
    if (!y || !uv || strideY < width || strideUV < width)
        return false;
    const auto src = fit(image);
    if (src.isNull())
        return false;
    const int w = src.width(), h = src.height();
    const int left = ((width - w) / 2) & ~1, top = ((height - h) / 2) & ~1;
    // AVFrame buffers can rotate. Clear bars on every non-16:9 frame, respecting row padding.
    if (w != width || h != height) {
        for (int i = 0; i < height; ++i)
            std::memset(y + i * strideY, 16, width);
        for (int i = 0; i < height / 2; ++i)
            std::memset(uv + i * strideUV, 128, width);
    }
    const auto* constants =
        matrix == Matrix::Bt601 ? &libyuv::kArgbI601Constants : &libyuv::kArgbH709Constants;
    return libyuv::ARGBToNV12Matrix(src.constBits(), int(src.bytesPerLine()), y + top * strideY + left,
                                    strideY, uv + (top / 2) * strideUV + left, strideUV, constants, w,
                                    h) == 0;
}
} // namespace screen
