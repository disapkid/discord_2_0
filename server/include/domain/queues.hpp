#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <list>
#include <memory>
#include <string>

// A stream keeps its turn when updated. JPEGs and video keyframes can replace
// stale images, but deltas need their predecessors in WebSocket order.
class VideoQueue {
  public:
    using Packet = std::shared_ptr<const std::string>;
    enum class Frame { Jpeg, Key, Delta };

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

    void dropFront(Stream& stream);
    void clear(Stream& stream);

  public:
    explicit VideoQueue(std::size_t capacity = 4 * 1024 * 1024);
    bool empty() const;
    void push(int sender, int kind, const Packet& packet, Frame frame = Frame::Jpeg);
    Packet pop();
    // Zero matches every sender or both kinds.
    void discard(int sender, int kind);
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

    static bool isScreenAudio(const Frame& frame);

  public:
    bool empty() const;
    // False means the reliable queue overflowed. Audio alone may be dropped.
    bool push(const std::string& data, Kind kind);
    Frame pop();
    void discardScreenAudio();
};
