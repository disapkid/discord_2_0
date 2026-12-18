#include <gtest/gtest.h>
#include "protocol/video_packet.hpp"
#include "video/screen_h264.hpp"
#include <QtEndian>
#include <cstdio>

namespace {
QByteArray packet(quint32 sequence, bool key, const QByteArray& accessUnit) {
    QByteArray bytes = QByteArray::fromHex("024b4832360000000000");
    bytes[5] = key ? 1 : 0;
    qToLittleEndian(sequence, bytes.data() + 6);
    return bytes + accessUnit;
}

void checkImage(const QImage& image) {
    ASSERT_TRUE(image.size() == QSize(1920, 1080) && image.format() == QImage::Format_RGB32);
    const QRgb gray = image.pixel(0, 0);
    ASSERT_TRUE(qRed(gray) >= 129 && qRed(gray) <= 131 && qRed(gray) == qGreen(gray) &&
                qRed(gray) == qBlue(gray));
    // Y=81, U=90, V=240 gives (255,24,0) in limited BT.709. BT.601 would lose the green.
    const QRgb red = image.pixel(1919, 1079);
    ASSERT_TRUE(qRed(red) == 255 && qGreen(red) >= 20 && qGreen(red) <= 27 && qBlue(red) <= 2);
}
void checkDecoder(const screen::H264Decoder& decoder) {
    const auto name = decoder.name();
    if (name == QStringLiteral("H.264 · CPU"))
        return;
#ifdef Q_OS_WIN
    ASSERT_TRUE(name == QStringLiteral("H.264 · D3D11VA"));
#elif defined(Q_OS_LINUX)
    ASSERT_TRUE(name == QStringLiteral("H.264 · VAAPI") || name == QStringLiteral("H.264 · NVDEC"));
#else
    ASSERT_TRUE(false);
#endif
}
} // namespace

TEST(H264, DecodesRecoversAndRejectsInvalidFrames) {
    // Synthetic H.264 High, limited BT.709, 120x68 blocks with 8 bottom rows cropped.
    // The first 8159 blocks use DC prediction with zero residual (repeated 8-bit
    // CAVLC code). The last one is I_PCM. The P slice skips all 8160 blocks.
    const auto sps = QByteArray::fromHex("000000016764002aacb403c0113f2cd404040408");
    const auto pps = QByteArray::fromHex("0000000168ce3880");
    const auto idr = QByteArray::fromHex("0000000165b849") + QByteArray(8158, '\x39') +
                     QByteArray::fromHex("3868") + QByteArray(256, 81) + QByteArray(64, 90) +
                     QByteArray(64, '\xf0') + '\x80';
    const auto key = sps + pps + idr;
    const auto delta = QByteArray::fromHex("0000000141e22001fe18");
    screen::H264Decoder decoder;
    ASSERT_TRUE(screen::canDecodeH264());
    ASSERT_TRUE(screen::isH264(packet(0, true, key)));
    ASSERT_TRUE(screen::isKeyframe(packet(0, true, key)));
    ASSERT_TRUE(!screen::isKeyframe(packet(1, false, delta)));
    ASSERT_TRUE(decoder.decode({}).isNull());
    ASSERT_TRUE(decoder.decode(packet(1, false, delta)).isNull());
    checkImage(decoder.decode(packet(2, true, key)));
    checkDecoder(decoder);
    checkImage(decoder.decode(packet(3, false, delta)));
    checkDecoder(decoder);
    ASSERT_TRUE(decoder.decode(packet(5, false, delta)).isNull());
    ASSERT_TRUE(decoder.decode(packet(4, false, delta)).isNull());
    checkImage(decoder.decode(packet(0xffffffffu, true, key)));
    checkImage(decoder.decode(packet(0, false, delta)));
    decoder.reset();
    ASSERT_TRUE(decoder.decode(packet(1, false, delta)).isNull());
    ASSERT_TRUE(decoder.decode(packet(2, true, idr)).isNull());
    ASSERT_TRUE(decoder.decode(packet(2, true, sps + pps + delta)).isNull());
    ASSERT_TRUE(decoder.decode(packet(2, true, key + idr)).isNull());
    ASSERT_TRUE(decoder.decode(packet(2, true, key.left(80))).isNull());
    const auto tooWide = QByteArray::fromHex("000000016742c02ada00400089f950"); // 4096x1080
    const auto high10 = QByteArray::fromHex("00000001676e002aa6cb403c0113f2cd4040404080");
    ASSERT_TRUE(decoder.decode(packet(2, true, tooWide + pps + idr)).isNull());
    ASSERT_TRUE(decoder.decode(packet(2, true, high10 + pps + idr)).isNull());
    ASSERT_TRUE(decoder.decode(packet(2, true, key + QByteArray(1000000, 0))).isNull());
    checkImage(decoder.decode(packet(3, true, key)));
    ASSERT_TRUE(decoder.decode(packet(4, false, key)).isNull());
    ASSERT_TRUE(decoder.decode(packet(4, false, delta)).isNull());
    checkImage(decoder.decode(packet(5, true, key.mid(1)))); // Three-byte Annex B start code
    // A restart is independently validated even after hardware probing succeeded.
    ASSERT_TRUE(decoder.decode(packet(6, true, key.left(80))).isNull());
    ASSERT_TRUE(decoder.decode(packet(7, false, delta)).isNull());
    checkImage(decoder.decode(packet(8, true, key)));
    checkImage(decoder.decode(packet(9, true, key)));
    checkImage(decoder.decode(packet(10, false, delta)));
    checkDecoder(decoder);
    std::printf("Decoder: %s\n", qPrintable(decoder.name()));
    if (qEnvironmentVariableIntValue("KRUG_REQUIRE_GPU_DECODE") && decoder.name() == "H.264 · CPU")
        FAIL() << "Required hardware is unavailable";
    std::puts("H.264 IDR, P, BT.709, limits and recovery ok");
}
