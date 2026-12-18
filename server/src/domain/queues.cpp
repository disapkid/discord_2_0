#include "domain/queues.hpp"
#include <algorithm>
#include <utility>
void VideoQueue::dropFront(Stream& stream) {
    bytes -= stream.pending.front().packet->size();
    stream.pending.pop_front();
}

void VideoQueue::clear(Stream& stream) {
    while (!stream.pending.empty())
        dropFront(stream);
}

VideoQueue::VideoQueue(std::size_t capacity) : budget(capacity) {}

bool VideoQueue::empty() const {
    return streams.empty();
}

void VideoQueue::push(int sender, int kind, const Packet& packet, Frame frame) {
    if (!packet || packet->size() > budget)
        return;
    auto current = std::find_if(streams.begin(), streams.end(),
                                [&](const Stream& s) { return s.sender == sender && s.kind == kind; });
    if (current == streams.end()) {
        current = streams.insert(current, Stream{sender, kind, {}});
    } else if (frame != Frame::Delta) {
        clear(*current);
    } else if (current->pending.size() >= maxPending) {
        // A sequence gap makes the receiver wait for the next keyframe.
        dropFront(*current);
    }
    current->pending.push_back({++revision, packet});
    bytes += packet->size();
    // Evict the oldest image, not necessarily the next stream due to send.
    while (bytes > budget || streams.size() > maxStreams) {
        auto oldest = std::min_element(streams.begin(), streams.end(), [](const Stream& a, const Stream& b) {
            return a.pending.front().updated < b.pending.front().updated;
        });
        if (streams.size() > maxStreams)
            clear(*oldest);
        else
            dropFront(*oldest);
        if (oldest->pending.empty())
            streams.erase(oldest);
    }
}

VideoQueue::Packet VideoQueue::pop() {
    auto& stream = streams.front();
    auto packet = stream.pending.front().packet;
    dropFront(stream);
    if (stream.pending.empty())
        streams.pop_front();
    else
        streams.splice(streams.end(), streams, streams.begin());
    return packet;
}

// Zero matches every sender or both kinds, e.g. when changing rooms.
void VideoQueue::discard(int sender, int kind) {
    for (auto it = streams.begin(); it != streams.end();) {
        if ((!sender || sender == it->sender) && (!kind || kind == it->kind)) {
            clear(*it);
            it = streams.erase(it);
        } else {
            ++it;
        }
    }
}

bool ChatQueue::isScreenAudio(const Frame& frame) {
    return frame.kind == Kind::ScreenAudio;
}

bool ChatQueue::empty() const {
    return queue.empty();
}

// False means the reliable queue overflowed. Audio alone may be dropped.
bool ChatQueue::push(const std::string& data, Kind kind) {
    if (kind == Kind::ScreenAudio) {
        if (screenPackets == maxScreenPackets) {
            queue.erase(std::find_if(queue.begin(), queue.end(), isScreenAudio));
            --screenPackets;
        }
        ++screenPackets;
    } else {
        const auto count = queue.size() - screenPackets;
        if (kind == Kind::Voice && (count >= 24 || bytes > 1024 * 1024))
            return true;
        if (count >= 256 || bytes > 4 * 1024 * 1024)
            return false;
        bytes += data.size();
    }
    queue.push_back({kind, data});
    return true;
}

ChatQueue::Frame ChatQueue::pop() {
    auto next = std::move(queue.front());
    queue.pop_front();
    if (isScreenAudio(next))
        --screenPackets;
    else
        bytes -= next.data.size();
    return next;
}

void ChatQueue::discardScreenAudio() {
    if (screenPackets) {
        queue.erase(std::remove_if(queue.begin(), queue.end(), isScreenAudio), queue.end());
        screenPackets = 0;
    }
}
