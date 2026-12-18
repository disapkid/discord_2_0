#include "audio/desktop_audio.hpp"
#include <utility>

void DesktopAudio::push(const char* data, int bytes) {
    if (!data || bytes <= 0 || bytes % 4)
        return;
    std::lock_guard lock(mutex);
    constexpr int limit = 5 * pcmBytes;
    if (bytes > limit) {
        data += bytes - limit;
        bytes = limit;
    }
    pending.append(data, bytes);
    if (pending.size() > limit)
        pending.remove(0, pending.size() - limit);
}

void DesktopAudio::fail(QString message) {
    std::lock_guard lock(mutex);
    if (error.isEmpty())
        error = std::move(message);
}

QByteArray DesktopAudio::takePacket() {
    std::lock_guard lock(mutex);
    if (pending.size() < pcmBytes || !error.isEmpty())
        return {};
    QByteArray packet("KSA1", 4);
    packet.append(pending.constData(), pcmBytes);
    pending.remove(0, pcmBytes);
    return packet;
}

QString DesktopAudio::takeError() {
    std::lock_guard lock(mutex);
    return std::exchange(error, {});
}
