#pragma once
#include <httplib.h>
#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

using Socket = httplib::ws::WebSocket;

// Each pending JPEG is independently decodable. Replace it in place so a
// high-rate stream cannot keep jumping ahead of another sender's turn.
class VideoQueue {
  public:
    using Packet = std::shared_ptr<const std::string>;

  private:
    struct Stream {
        int sender, kind;
        std::uint64_t updated;
        Packet packet;
    };
    std::deque<Stream> streams;
    std::uint64_t revision = 0;
    std::size_t bytes = 0;
    const std::size_t budget;
    static constexpr std::size_t maxStreams = 48; // 24 peers, camera and screen

  public:
    explicit VideoQueue(std::size_t capacity = 4 * 1024 * 1024) : budget(capacity) {}

    bool empty() const { return streams.empty(); }

    void push(int sender, int kind, const Packet& packet) {
        if (!packet || packet->size() > budget)
            return;
        auto current = std::find_if(streams.begin(), streams.end(), [&](const Stream& s) {
            return s.sender == sender && s.kind == kind;
        });
        if (current == streams.end()) {
            streams.push_back({sender, kind, ++revision, packet});
        } else {
            bytes -= current->packet->size();
            current->packet = packet;
            current->updated = ++revision;
        }
        bytes += packet->size();
        // Evict the oldest image, not necessarily the next stream due to send.
        while (bytes > budget || streams.size() > maxStreams) {
            auto oldest = std::min_element(streams.begin(), streams.end(), [](const Stream& a, const Stream& b) {
                return a.updated < b.updated;
            });
            bytes -= oldest->packet->size();
            streams.erase(oldest);
        }
    }

    Packet pop() {
        auto packet = std::move(streams.front().packet);
        streams.pop_front();
        bytes -= packet->size();
        return packet;
    }

    // Zero matches every sender or both kinds, e.g. when changing rooms.
    void discard(int sender, int kind) {
        for (auto it = streams.begin(); it != streams.end();) {
            if ((!sender || sender == it->sender) && (!kind || kind == it->kind)) {
                bytes -= it->packet->size();
                it = streams.erase(it);
            } else {
                ++it;
            }
        }
    }
};

// The hub only enqueues messages. A blocked receiver must never stall another call.
class Outbox {
    struct Frame {
        bool binary;
        std::string data;
    };
    Socket& socket;
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Frame> queue;
    VideoQueue videos;
    size_t bytes = 0;
    bool stopped = false;
    std::thread writer;

    void run() {
        for (;;) {
            std::unique_lock lock(mutex);
            changed.wait(lock, [&] { return stopped || !queue.empty() || !videos.empty(); });
            if (stopped)
                return;
            Frame next{};
            VideoQueue::Packet video;
            if (!queue.empty()) {
                next = std::move(queue.front());
                bytes -= next.data.size();
                queue.pop_front();
            } else {
                video = videos.pop();
            }
            lock.unlock();
            const auto& data = video ? *video : next.data;
            if (!((video || next.binary) ? socket.send(data.data(), data.size()) : socket.send(data))) {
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
    void pushVideo(int sender, int kind, const VideoQueue::Packet& packet) {
        std::lock_guard lock(mutex);
        if (!stopped) {
            videos.push(sender, kind, packet);
            changed.notify_one();
        }
    }
    void discardVideo(int sender = 0, int kind = 0) {
        std::lock_guard lock(mutex);
        videos.discard(sender, kind);
    }
    void push(const std::string& data, bool binary = false) {
        std::lock_guard lock(mutex);
        if (stopped)
            return;
        // Bound latency for media and memory for slow clients.
        if (binary && (queue.size() >= 24 || bytes > 1024 * 1024))
            return;
        if (queue.size() >= 256 || bytes > 4 * 1024 * 1024) {
            stopped = true;
        } else {
            bytes += data.size();
            queue.push_back({binary, data});
        }
        changed.notify_one();
    }
};
