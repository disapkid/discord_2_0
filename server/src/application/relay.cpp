#include "application/hub.hpp"
#include <utility>

using domain::Stream;
using std::string;

void Hub::relay(Peer& sender, string frame, bool video) {
    if (!sender.call.room)
        return;
    using Frame = VideoQueue::Frame;
    Frame encoding = Frame::Jpeg;
    auto codec = domain::Codec::Jpeg;
    int kind = 0;
    // 20 ms of 48 kHz stereo s16le, separate from 960-byte microphone PCM.
    const bool screenAudio = !video && frame.size() == 3844 && frame.compare(0, 4, "KSA1") == 0;
    if (video) {
        if (frame.size() < 4 || frame.size() > 1024 * 1024)
            return;
        kind = frame[0];
        // Separate budgets leave headroom for jitter at 60 fps plus camera.
        if (kind == 1 && sender.call.camera) {
            if (!sender.cameraFrames.allow(30))
                return;
        } else if (kind == 2 && sender.call.screen) {
            if (!sender.screenFrames.allow(80))
                return;
            const bool h264 = frame.compare(1, 4, "KH26") == 0;
            if (h264 || frame.compare(1, 4, "KVP8") == 0) {
                // kind | codec | key flag | uint32 LE sequence | encoded frame
                if (!sender.call.screenVP8 || (h264 && !sender.call.screenH264) || frame.size() <= 10 ||
                    (frame[5] != 0 && frame[5] != 1))
                    return;
                codec = h264 ? domain::Codec::H264 : domain::Codec::Vp8;
                encoding = frame[5] ? Frame::Key : Frame::Delta;
            }
        } else {
            return;
        }
    } else if (screenAudio) {
        if (!sender.call.screenAudio || !sender.call.screen || sender.call.deaf || !mediaReady(sender) ||
            !sender.screenAudioFrames.allow(75))
            return;
    } else if (sender.call.muted || frame.size() != 960 || !sender.audio.allow(85))
        return;
    frame.insert(0, 4, '\0');
    for (int i = 0; i < 4; i++)
        frame[i] = char((unsigned(sender.id) >> (8 * i)) & 255U);
    // All recipients share a single immutable copy of the encoded image.
    const auto packet = video ? std::make_shared<const string>(std::move(frame)) : nullptr;

    const Stream stream = video ? (kind == 1 ? Stream::Camera : Stream::Screen)
                                : (screenAudio ? Stream::ScreenAudio : Stream::Voice);
    for (auto* target : peers) {
        if (target == &sender ||
            !target->call.canReceive(sender.call, stream, codec, target->watching == &sender))
            continue;
        if (video) {
            if (udp && target->udpCallId &&
                udp->sendVideo(target->udpId, target->udpCallId, sender.id, kind, packet, encoding))
                continue;
            if (target->video)
                target->video->pushVideo(sender.id, kind, packet, encoding);
        } else if (!screenAudio || mediaReady(*target)) {
            if (udp && target->udpCallId &&
                udp->sendAudio(target->udpId, target->udpCallId, frame, screenAudio))
                continue;
            target->out.push(frame, screenAudio ? ChatQueue::Kind::ScreenAudio : ChatQueue::Kind::Voice);
        }
    }
}
