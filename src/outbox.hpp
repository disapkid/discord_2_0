#pragma once
#include <httplib.h>
#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

using Socket = httplib::ws::WebSocket;

// A stream keeps its turn when updated. JPEGs and VP8 keyframes can replace
// stale images, but VP8 deltas need their predecessors in WebSocket order.
class VideoQueue {
  public:
    using Packet = std::shared_ptr<const std::string>;
    enum class Frame { Jpeg, VP8Key, VP8Delta };

  private:
    struct Pending {
        std::uint64_t updated;
        Packet packet;
    };
    struct Stream {
        int sender, kind;
        std::deque<Pending> pending;
    };
    std::list<Stream> streams;
    std::uint64_t revision = 0;
    std::size_t bytes = 0;
    const std::size_t budget;
    static constexpr std::size_t maxStreams = 48; // 24 peers, camera and screen
    static constexpr std::size_t maxPending = 8;

    void dropFront(Stream& stream) {
        bytes -= stream.pending.front().packet->size();
        stream.pending.pop_front();
    }

    void clear(Stream& stream) {
        while (!stream.pending.empty())
            dropFront(stream);
    }

  public:
    explicit VideoQueue(std::size_t capacity = 4 * 1024 * 1024) : budget(capacity) {}

    bool empty() const { return streams.empty(); }

    void push(int sender, int kind, const Packet& packet, Frame frame = Frame::Jpeg) {
        if (!packet || packet->size() > budget)
            return;
        auto current = std::find_if(streams.begin(), streams.end(),
                                    [&](const Stream& s) { return s.sender == sender && s.kind == kind; });
        if (current == streams.end()) {
            current = streams.insert(current, Stream{sender, kind, {}});
        } else if (frame != Frame::VP8Delta) {
            clear(*current);
        } else if (current->pending.size() >= maxPending) {
            // A sequence gap makes the receiver wait for the next keyframe.
            dropFront(*current);
        }
        current->pending.push_back({++revision, packet});
        bytes += packet->size();
        // Evict the oldest image, not necessarily the next stream due to send.
        while (bytes > budget || streams.size() > maxStreams) {
            auto oldest =
                std::min_element(streams.begin(), streams.end(), [](const Stream& a, const Stream& b) {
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

    Packet pop() {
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
    void discard(int sender, int kind) {
        for (auto it = streams.begin(); it != streams.end();) {
            if ((!sender || sender == it->sender) && (!kind || kind == it->kind)) {
                clear(*it);
                it = streams.erase(it);
            } else {
                ++it;
            }
        }
    }
};

// Preserve WebSocket order while keeping screen audio out of the microphone
// and text budgets. Each receiver watches at most one screen at a time.
class ChatQueue {
  public:
    enum class Kind { Text, Voice, ScreenAudio };
    struct Frame {
        Kind kind;
        std::string data;
    };

  private:
    std::deque<Frame> queue;
    std::size_t bytes = 0, screenPackets = 0;
    static constexpr std::size_t maxScreenPackets = 6; // 120 ms of stereo PCM
    static bool isScreenAudio(const Frame& frame) { return frame.kind == Kind::ScreenAudio; }

  public:
    bool empty() const { return queue.empty(); }

    // False means the reliable queue overflowed. Audio alone may be dropped.
    bool push(const std::string& data, Kind kind) {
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

    Frame pop() {
        auto next = std::move(queue.front());
        queue.pop_front();
        if (isScreenAudio(next))
            --screenPackets;
        else
            bytes -= next.data.size();
        return next;
    }

    void discardScreenAudio() {
        if (screenPackets) {
            queue.erase(std::remove_if(queue.begin(), queue.end(), isScreenAudio), queue.end());
            screenPackets = 0;
        }
    }
};

// The hub only enqueues messages. A blocked receiver must never stall another call.
class Outbox {
    Socket& socket;
    std::mutex mutex;
    std::condition_variable changed;
    ChatQueue queue;
    VideoQueue videos;
    bool stopped = false;
    std::thread writer;

    void run() {
        for (;;) {
            std::unique_lock lock(mutex);
            changed.wait(lock, [&] { return stopped || !queue.empty() || !videos.empty(); });
            if (stopped)
                return;
            ChatQueue::Frame next{};
            VideoQueue::Packet video;
            if (!queue.empty())
                next = queue.pop();
            else
                video = videos.pop();
            lock.unlock();
            const auto& data = video ? *video : next.data;
            const bool binary = video || next.kind != ChatQueue::Kind::Text;
            if (!(binary ? socket.send(data.data(), data.size()) : socket.send(data))) {
                stop();
                return;
            }
        }
    }

  public:
    explicit Outbox(Socket& ws) : socket(ws), writer([this] { run(); }) {}
    ~Outbox() {
        stop();
        writer.join();
    }
    void stop() {
        std::lock_guard lock(mutex);
        stopped = true;
        changed.notify_one();
    }
    bool done() {
        std::lock_guard lock(mutex);
        return stopped;
    }
    void pushVideo(int sender, int kind, const VideoQueue::Packet& packet, VideoQueue::Frame frame) {
        std::lock_guard lock(mutex);
        if (!stopped) {
            videos.push(sender, kind, packet, frame);
            changed.notify_one();
        }
    }
    void discardVideo(int sender = 0, int kind = 0) {
        std::lock_guard lock(mutex);
        videos.discard(sender, kind);
    }
    void discardScreenAudio() {
        std::lock_guard lock(mutex);
        queue.discardScreenAudio();
    }
    void push(const std::string& data, ChatQueue::Kind kind = ChatQueue::Kind::Text) {
        std::lock_guard lock(mutex);
        if (stopped)
            return;
        if (!queue.push(data, kind))
            stopped = true;
        changed.notify_one();
    }
};
