#include "domain/call.hpp"

namespace domain {
using namespace std::chrono_literals;

Rate::Rate(Time now) : start(now) {}

bool Rate::allow(int maximum, std::chrono::seconds period, Time now) {
    if (now - start >= period) {
        start = now;
        count = 0;
    }
    if (count < maximum) {
        ++count;
        return true;
    }
    return false;
}

bool Call::canWatch(const Call& host) const {
    return room && room == host.room && host.screen;
}

bool Call::canPublish(Stream stream) const {
    if (!room)
        return false;
    switch (stream) {
    case Stream::Voice:
        return !muted;
    case Stream::ScreenAudio:
        return screen && screenAudio && !deaf;
    case Stream::Camera:
        return camera;
    case Stream::Screen:
        return screen;
    }
    return false;
}

bool Call::canReceive(const Call& sender, Stream stream, Codec codec, bool watching) const {
    if (room != sender.room || !sender.canPublish(stream))
        return false;
    switch (stream) {
    case Stream::Voice:
        return !deaf;
    case Stream::ScreenAudio:
        return watching && !deaf;
    case Stream::Camera:
        return true;
    case Stream::Screen:
        return watching && (codec == Codec::Jpeg || (codec == Codec::H264 ? screenH264 : screenVP8));
    }
    return false;
}

bool Call::allowRepair(Time now) {
    // All viewers share a rolling one-second window. Allow a decode failure
    // to follow the request for its keyframe immediately.
    if (now < previousRepair + 1s)
        return false;
    previousRepair = lastRepair;
    lastRepair = now;
    return true;
}
} // namespace domain
