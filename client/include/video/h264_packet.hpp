#pragma once
#include <QByteArray>

namespace screen {
bool checkAccessUnit(QByteArrayView bytes, bool key);
QByteArray h264Packet(QByteArrayView annexB, quint32 sequence, bool requireIdr);
} // namespace screen
