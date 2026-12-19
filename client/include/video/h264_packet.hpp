#pragma once
#include <QByteArray>

namespace screen {
enum class H264Profile { Any, ConstrainedBaseline42 };
bool checkAccessUnit(QByteArrayView bytes, bool key, H264Profile profile = H264Profile::Any);
QByteArray h264Packet(QByteArrayView annexB, quint32 sequence, bool requireIdr);
} // namespace screen
