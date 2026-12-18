#include "domain/queues.hpp"
#include <gtest/gtest.h>

namespace {
VideoQueue::Packet packet(char marker, std::size_t length = 8) {
    return std::make_shared<const std::string>(length, marker);
}

void expect(VideoQueue& q, char marker) {
    ASSERT_FALSE(q.empty()) << "missing frame";
    ASSERT_TRUE(q.pop()->front() == marker) << "wrong stream or stale frame";
}

TEST(VideoQueueTest, RoundRobinAcrossActiveStreams) {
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
    ASSERT_TRUE(q.empty()) << "duplicate pending frame";
}

TEST(VideoQueueTest, EvictsOldFramesWithinByteAndStreamLimits) {
    VideoQueue q(24);
    q.push(1, 1, packet('a'));
    q.push(1, 2, packet('b'));
    q.push(2, 1, packet('c'));
    // Growing A evicts B, the oldest image. A retains its position.
    q.push(1, 1, packet('A', 16));
    q.push(2, 1, packet('!', 25));
    expect(q, 'A');
    expect(q, 'c');
    ASSERT_TRUE(q.empty()) << "byte limit exceeded";
    // Shrinking a replacement returns its previous allocation to the budget.
    q.push(1, 1, packet('a', 24));
    q.push(1, 1, packet('A'));
    q.push(2, 1, packet('b'));
    q.push(3, 1, packet('c'));
    expect(q, 'A');
    q.push(4, 1, packet('d', 24));
    expect(q, 'd');
    ASSERT_TRUE(q.empty()) << "large frame left stale packets";

    VideoQueue many;
    for (int i = 1; i <= 50; ++i)
        many.push(i, 2, packet(char(i)));
    for (int i = 3; i <= 50; ++i)
        expect(many, char(i));
    ASSERT_TRUE(many.empty()) << "stream limit exceeded";
}

TEST(VideoQueueTest, MaintainsDependenciesAndHandlesCodecChanges) {
    using F = VideoQueue::Frame;
    VideoQueue q;
    q.push(1, 2, packet('K'), F::Key);
    q.push(1, 2, packet('a'), F::Delta);
    q.push(1, 1, packet('A'));
    q.push(2, 2, packet('L'), F::Key);
    q.push(1, 2, packet('b'), F::Delta);
    q.push(2, 2, packet('c'), F::Delta);
    // Alternate streams while keeping the dependency order of each one.
    for (char marker : std::string("KALacb"))
        expect(q, marker);
    ASSERT_TRUE(q.empty()) << "VP8 stream not drained";

    q.push(1, 2, packet('K'), F::Key);
    for (char i = 'a'; i <= 'j'; ++i)
        q.push(1, 2, packet(i), F::Delta);
    for (char i = 'c'; i <= 'j'; ++i)
        expect(q, i);
    ASSERT_TRUE(q.empty()) << "VP8 queue exceeded eight frames";

    q.push(1, 2, packet('a'), F::Delta);
    q.push(1, 1, packet('A'));
    q.push(1, 2, packet('b'), F::Delta);
    q.push(1, 2, packet('K'), F::Key);
    q.push(1, 2, packet('c'), F::Delta);
    expect(q, 'K');
    expect(q, 'A');
    expect(q, 'c');
    q.push(1, 2, packet('d'), F::Delta);
    q.push(1, 2, packet('J'));
    expect(q, 'J');
    ASSERT_TRUE(q.empty()) << "stale VP8 data after JPEG fallback";

    VideoQueue small(24);
    small.push(1, 2, packet('K'), F::Key);
    small.push(1, 2, packet('a'), F::Delta);
    small.push(2, 2, packet('J'));
    small.push(1, 2, packet('b'), F::Delta);
    expect(small, 'a');
    small.discard(1, 2);
    small.push(2, 2, packet('Z', 24), F::Key);
    expect(small, 'Z');
    ASSERT_TRUE(small.empty()) << "VP8 cleanup or budget accounting failed";
}

TEST(VideoQueueTest, DiscardIsScopedToSenderAndRecipient) {
    VideoQueue a(24), b(24);
    auto shared = packet('a');
    a.push(1, 1, shared);
    b.push(1, 1, shared);
    a.push(1, 2, packet('b'));
    a.push(2, 1, packet('c'));
    a.discard(1, 2);
    ASSERT_TRUE(a.pop() == shared) << "camera lost when screen stopped";
    a.push(2, 2, packet('d'));
    a.discard(2, 0);
    ASSERT_TRUE(a.empty()) << "sender left frames in queue";
    a.push(3, 2, packet('e', 24));
    a.discard(0, 0);
    ASSERT_TRUE(a.empty()) << "room switch retained frames";
    ASSERT_TRUE(b.pop() == shared) << "one slow client affected another";
}

TEST(ChatQueueTest, AudioLimitsAndUnsubscribePreserveText) {
    using K = ChatQueue::Kind;
    ChatQueue q;
    const auto stereo = [](int i) { return std::string(3848, char(i)); };
    const auto voice = [](int i) { return std::string(964, char(i)); };
    const auto expectFrame = [&](const std::string& data, K kind) {
        ASSERT_FALSE(q.empty()) << "missing chat or audio frame";
        auto item = q.pop();
        ASSERT_TRUE(item.kind == kind && item.data == data) << "wrong chat or audio frame";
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
    ASSERT_TRUE(q.empty()) << "audio queue limits failed";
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
    ASSERT_TRUE(q.empty()) << "screen audio retained after unsubscribe";
}
TEST(ChatQueueTest, OverflowRejectsReliableMessagesUntilSpaceIsReleased) {
    ChatQueue queue;
    for (int i = 0; i < 256; ++i)
        ASSERT_TRUE(queue.push(std::to_string(i), ChatQueue::Kind::Text));
    EXPECT_FALSE(queue.push("overflow", ChatQueue::Kind::Text));
    EXPECT_EQ(queue.pop().data, "0");
    ASSERT_TRUE(queue.push("retry", ChatQueue::Kind::Text));
    for (int i = 1; i < 256; ++i)
        EXPECT_EQ(queue.pop().data, std::to_string(i));
    EXPECT_EQ(queue.pop().data, "retry");
    EXPECT_TRUE(queue.empty());
}
} // namespace
