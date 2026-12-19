#include "video/h264_packet.hpp"
#include "protocol/video_packet.hpp"
#include "domain/stream.hpp"
#include <QtEndian>
#include <cstring>

namespace screen {
// Require one Annex B access unit per packet and in-band SPS/PPS at every
// restart. Never trust the wire key flag on its own after a dropped frame.
bool checkAccessUnit(QByteArrayView bytes, bool key, H264Profile profile) {
    constexpr QByteArrayView prefix("\0\0\1", 3);
    auto pos = bytes.indexOf(prefix);
    if (pos != 0 && !(pos == 1 && bytes.front() == 0))
        return false;
    bool sps = false, pps = false, slice = false;
    int count = 0;
    while (pos >= 0) {
        const auto start = pos + prefix.size();
        pos = bytes.indexOf(prefix, start);
        const auto end = pos < 0 ? bytes.size() : pos;
        if (++count > 128 || end - start < 2)
            return false;
        const auto header = quint8(bytes[start]);
        if (header & 0x80)
            return false;
        switch (header & 31) {
        case 7:
            if (!key || slice)
                return false;
            // Some drivers generate their own SPS. Check profile_idc, constraint_set1_flag
            // and level_idc in the emitted stream before forwarding an RTC restart.
            if (profile == H264Profile::ConstrainedBaseline42 &&
                (end - start < 5 || bytes[start + 1] != 66 || !(bytes[start + 2] & 0x40) ||
                 bytes[start + 3] != 42))
                return false;
            sps = true;
            break;
        case 8:
            if (!sps || slice)
                return false;
            pps = true;
            break;
        case 1:
        case 5:
            if (((header & 31) == 5) != key || (key && !pps))
                return false;
            // first_mb_in_slice == 0 (Exp-Golomb code 1) starts the picture.
            if (bool(bytes[start + 1] & 0x80) == slice)
                return false;
            slice = true;
            break;
        case 6:  // SEI
        case 9:  // Access unit delimiter
        case 12: // Filler
            break;
        default:
            return false;
        }
    }
    return slice;
}

QByteArray h264Packet(QByteArrayView bytes, quint32 sequence, bool requireIdr) {
    if (bytes.isEmpty() || bytes.size() > stream::packetLimit - videoHeader)
        return {};
    const bool idr = checkAccessUnit(bytes, true);
    if (!idr && (requireIdr || !checkAccessUnit(bytes, false)))
        return {};
    QByteArray data(videoHeader + bytes.size(), Qt::Uninitialized);
    std::memcpy(data.data(), "\x02KH26", 5);
    data[5] = idr ? 1 : 0;
    qToLittleEndian<quint32>(sequence, data.data() + 6);
    std::memcpy(data.data() + videoHeader, bytes.data(), bytes.size());
    return data;
}
} // namespace screen
