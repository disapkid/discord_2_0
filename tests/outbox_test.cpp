#include "outbox.hpp"
#include <iostream>
#include <stdexcept>

namespace {
void require(bool ok, const char* message) {
    if (!ok)
        throw std::runtime_error(message);
}

VideoQueue::Packet packet(char marker, std::size_t length = 8) {
    return std::make_shared<const std::string>(length, marker);
}

void expect(VideoQueue& q, char marker) {
    require(!q.empty(), "missing frame");
    require(q.pop()->front() == marker, "wrong stream or stale frame");
}

void fairness() {
    VideoQueue q;
    q.push(1, 1, packet('a'));
    q.push(1, 2, packet('b'));
    q.push(2, 1, packet('c'));
    // Neither repeated updates nor a fast producer rejoining after a send
    // should take away the other two streams' turns.
    for (int i = 0; i < 1000; ++i)
        q.push(1, 1, packet('x'));
    q.push(1, 1, packet('A'));
    expect(q, 'A');
    q.push(1, 1, packet('d'));
    q.push(1, 2, packet('B'));
    expect(q, 'B');
    expect(q, 'c');
    expect(q, 'd');
    require(q.empty(), "duplicate pending frame");
}

void limits() {
    VideoQueue q(24);
    q.push(1, 1, packet('a'));
    q.push(1, 2, packet('b'));
    q.push(2, 1, packet('c'));
    // Growing A evicts B, the oldest image. A retains its position.
    q.push(1, 1, packet('A', 16));
    q.push(2, 1, packet('!', 25));
    expect(q, 'A');
    expect(q, 'c');
    require(q.empty(), "byte limit exceeded");
    // Shrinking a replacement returns its previous allocation to the budget.
    q.push(1, 1, packet('a', 24));
    q.push(1, 1, packet('A'));
    q.push(2, 1, packet('b'));
    q.push(3, 1, packet('c'));
    expect(q, 'A');
    q.push(4, 1, packet('d', 24));
    expect(q, 'd');
    require(q.empty(), "large frame left stale packets");

    VideoQueue many;
    for (int i = 1; i <= 50; ++i)
        many.push(i, 2, packet(char(i)));
    for (int i = 3; i <= 50; ++i)
        expect(many, char(i));
    require(many.empty(), "stream limit exceeded");
}

void predictedFrames() {
    using F = VideoQueue::Frame;
    VideoQueue q;
    q.push(1, 2, packet('K'), F::VP8Key);
    q.push(1, 2, packet('a'), F::VP8Delta);
    q.push(1, 1, packet('A'));
    q.push(2, 2, packet('L'), F::VP8Key);
    q.push(1, 2, packet('b'), F::VP8Delta);
    q.push(2, 2, packet('c'), F::VP8Delta);
    // Alternate streams while keeping the dependency order of each one.
    for (char marker : std::string("KALacb"))
        expect(q, marker);
    require(q.empty(), "VP8 stream not drained");

    q.push(1, 2, packet('K'), F::VP8Key);
    for (char i = 'a'; i <= 'j'; ++i)
        q.push(1, 2, packet(i), F::VP8Delta);
    for (char i = 'c'; i <= 'j'; ++i)
        expect(q, i);
    require(q.empty(), "VP8 queue exceeded eight frames");

    q.push(1, 2, packet('a'), F::VP8Delta);
    q.push(1, 1, packet('A'));
    q.push(1, 2, packet('b'), F::VP8Delta);
    q.push(1, 2, packet('K'), F::VP8Key);
    q.push(1, 2, packet('c'), F::VP8Delta);
    expect(q, 'K');
    expect(q, 'A');
    expect(q, 'c');
    q.push(1, 2, packet('d'), F::VP8Delta);
    q.push(1, 2, packet('J'));
    expect(q, 'J');
    require(q.empty(), "stale VP8 data after JPEG fallback");

    VideoQueue small(24);
    small.push(1, 2, packet('K'), F::VP8Key);
    small.push(1, 2, packet('a'), F::VP8Delta);
    small.push(2, 2, packet('J'));
    small.push(1, 2, packet('b'), F::VP8Delta);
    expect(small, 'a');
    small.discard(1, 2);
    small.push(2, 2, packet('Z', 24), F::VP8Key);
    expect(small, 'Z');
    require(small.empty(), "VP8 cleanup or budget accounting failed");
}

void cleanup() {
    VideoQueue a(24), b(24);
    auto shared = packet('a');
    a.push(1, 1, shared);
    b.push(1, 1, shared);
    a.push(1, 2, packet('b'));
    a.push(2, 1, packet('c'));
    a.discard(1, 2);
    require(a.pop() == shared, "camera lost when screen stopped");
    a.push(2, 2, packet('d'));
    a.discard(2, 0);
    require(a.empty(), "sender left frames in queue");
    a.push(3, 2, packet('e', 24));
    a.discard(0, 0);
    require(a.empty(), "room switch retained frames");
    require(b.pop() == shared, "one slow client affected another");
}

void screenAudio() {
    using K = ChatQueue::Kind;
    ChatQueue q;
    const auto stereo = [](int i) { return std::string(3848, char(i)); };
    const auto voice = [](int i) { return std::string(964, char(i)); };
    const auto expectFrame = [&](const std::string& data, K kind) {
        require(!q.empty(), "missing chat or audio frame");
        auto item = q.pop();
        require(item.kind == kind && item.data == data, "wrong chat or audio frame");
    };
    q.push("start", K::Text);
    for (int i = 0; i < 24; ++i) {
        q.push(stereo(i), K::ScreenAudio);
        q.push(voice(i), K::Voice);
    }
    q.push(voice(24), K::Voice); // microphone queue is already full
    expectFrame("start", K::Text);
    for (int i = 0; i < 24; ++i) {
        if (i >= 18)
            expectFrame(stereo(i), K::ScreenAudio);
        if (i < 23) // one of the original 24 slots held the text frame
            expectFrame(voice(i), K::Voice);
    }
    require(q.empty(), "audio queue limits failed");
    q.push(stereo(0), K::ScreenAudio);
    q.push(voice(0), K::Voice);
    q.push(stereo(1), K::ScreenAudio);
    q.push("users", K::Text);
    q.discardScreenAudio();
    q.discardScreenAudio();
    q.push(stereo(2), K::ScreenAudio);
    expectFrame(voice(0), K::Voice);
    expectFrame("users", K::Text);
    expectFrame(stereo(2), K::ScreenAudio);
    require(q.empty(), "screen audio retained after unsubscribe");
}
} // namespace

int main() {
    fairness();
    limits();
    predictedFrames();
    cleanup();
    screenAudio();
    std::cout << "OK: JPEG replacement, ordered VP8, screen audio, fairness, limits, room cleanup\n";
}
