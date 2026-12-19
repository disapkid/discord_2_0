#include "domain/udp_media.hpp"
#include <gtest/gtest.h>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace domain::udp;

TEST(UdpMedia, ParsesSingleRangeListAndDisabledPortConfigs) {
    const auto autoCfg = parseUdpPorts("");
    EXPECT_TRUE(autoCfg.enabled);
    EXPECT_TRUE(autoCfg.ports.empty());

    for (auto disabled : {"0", "off", "OFF", "none", "NONE", " off "}) {
        const auto cfg = parseUdpPorts(disabled);
        EXPECT_FALSE(cfg.enabled) << disabled;
        EXPECT_TRUE(cfg.ports.empty()) << disabled;
    }

    const auto single = parseUdpPorts("8788");
    EXPECT_TRUE(single.enabled);
    EXPECT_EQ(single.ports, std::vector<std::uint16_t>({8788}));

    const auto range = parseUdpPorts("8788-8795");
    EXPECT_TRUE(range.enabled);
    EXPECT_EQ(range.ports, std::vector<std::uint16_t>({8788, 8789, 8790, 8791, 8792, 8793, 8794, 8795}));

    const auto mixed = parseUdpPorts("8443, 8788-8790, 8789");
    EXPECT_TRUE(mixed.enabled);
    EXPECT_EQ(mixed.ports, std::vector<std::uint16_t>({8443, 8788, 8789, 8790}));

    for (auto bad : {"80", "443", "1023", "65536", "08788", "8790-8788", "8788-8820", "8788-8790-8792",
                     "abc", "8788,", ",8788"})
        EXPECT_THROW((void)parseUdpPorts(bad), std::runtime_error) << bad;
}

TEST(UdpMedia, ValidatesEnvelopeHeaderNonceAndReplayWindow) {
    const std::uint64_t id = 0x0123456789abcdefULL;
    EXPECT_EQ(parseUdpId(formatUdpId(id)), id);
    EXPECT_FALSE(parseUdpId("0000000000000000").has_value());
    EXPECT_FALSE(parseUdpId("1234").has_value());
    EXPECT_FALSE(parseUdpId("zzzzzzzzzzzzzzzz").has_value());

    std::uint8_t wire[overhead + 10]{};
    writeEnvelopeHeader(wire, {Channel::Video, Direction::ClientToServer, id, 42});
    const auto parsed = parseEnvelopeHeader(wire, sizeof wire);
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->channel, Channel::Video);
    EXPECT_EQ(parsed->direction, Direction::ClientToServer);
    EXPECT_EQ(parsed->id, id);
    EXPECT_EQ(parsed->counter, 42u);

    std::uint8_t nonce[nonceSize]{};
    buildNonce(nonce, wire);
    for (std::size_t i = 0; i < headerSize; ++i)
        EXPECT_EQ(nonce[i], wire[i]);
    for (std::size_t i = headerSize; i < nonceSize; ++i)
        EXPECT_EQ(nonce[i], 0u);

    wire[0] = 'X';
    EXPECT_FALSE(parseEnvelopeHeader(wire, sizeof wire).has_value());
    writeEnvelopeHeader(wire, {Channel::Audio, Direction::ServerToClient, 0, 1});
    EXPECT_FALSE(parseEnvelopeHeader(wire, sizeof wire).has_value());
    writeEnvelopeHeader(wire, {Channel::Audio, Direction::ServerToClient, 1, 0});
    EXPECT_FALSE(parseEnvelopeHeader(wire, sizeof wire).has_value());
    EXPECT_FALSE(parseEnvelopeHeader(wire, overhead).has_value());

    ReplayWindow w;
    EXPECT_FALSE(w.check(0));
    EXPECT_TRUE(w.check(1));
    // check() must not mutate state before accept().
    EXPECT_TRUE(w.check(1));
    w.accept(1);
    EXPECT_FALSE(w.check(1));

    EXPECT_TRUE(w.check(260));
    w.accept(260);
    EXPECT_FALSE(w.check(4));
    EXPECT_TRUE(w.check(5));
    w.accept(5);
    EXPECT_FALSE(w.check(5));
    EXPECT_TRUE(w.check(200));
    w.accept(200);
    EXPECT_FALSE(w.check(200));
    EXPECT_TRUE(w.check(324));
    w.accept(324);
    EXPECT_FALSE(w.check(260));
    EXPECT_TRUE(w.check(259));
    EXPECT_TRUE(w.check(10000));
    w.accept(10000);
    EXPECT_FALSE(w.check(9744));
    EXPECT_TRUE(w.check(9745));

    const auto ping = buildPing(0x11223344u, 0x55667788u);
    const auto parsedPing = parseProbe(ping, PacketType::Ping);
    ASSERT_TRUE(parsedPing.has_value());
    EXPECT_EQ(parsedPing->clientToken, 0x11223344u);
    EXPECT_EQ(parsedPing->serverToken, 0x55667788u);
    EXPECT_FALSE(parseProbe(ping, PacketType::Pong).has_value());

    const auto pong = buildPong(0x11223344u, 0x99aabbccu);
    const auto parsedPong = parseProbe(pong, PacketType::Pong);
    ASSERT_TRUE(parsedPong.has_value());
    EXPECT_EQ(parsedPong->clientToken, 0x11223344u);
    EXPECT_EQ(parsedPong->serverToken, 0x99aabbccu);

    const auto fullPing = buildPing(0x12345678u, 0, videoProbePlainSize);
    EXPECT_EQ(fullPing.size(), videoProbePlainSize);
    EXPECT_EQ(overhead + fullPing.size(), 1191u);
    const auto parsedFullPing = parseProbe(fullPing, PacketType::Ping);
    ASSERT_TRUE(parsedFullPing.has_value());
    EXPECT_EQ(parsedFullPing->clientToken, 0x12345678u);
    const auto fullPong = buildPong(0x12345678u, 0x87654321u, videoProbePlainSize);
    EXPECT_EQ(fullPong.size(), videoProbePlainSize);
    const auto parsedFullPong = parseProbe(fullPong, PacketType::Pong);
    ASSERT_TRUE(parsedFullPong.has_value());
    EXPECT_EQ(parsedFullPong->serverToken, 0x87654321u);

    EXPECT_TRUE(buildAck(0).empty());
    const auto ack = buildAck(0x99aabbccu);
    const auto parsedAck = parseAck(ack);
    ASSERT_TRUE(parsedAck.has_value());
    EXPECT_EQ(*parsedAck, 0x99aabbccu);
    EXPECT_TRUE(buildAudioPacket(0, "abc").empty());
    const auto audioPkt = buildAudioPacket(42u, "voice-pcm");
    const auto parsedAudio = parseAudioPacket(audioPkt);
    ASSERT_TRUE(parsedAudio.has_value());
    EXPECT_EQ(parsedAudio->callId, 42u);
    EXPECT_EQ(parsedAudio->data, "voice-pcm");
    std::string zeroCallAudio = audioPkt;
    zeroCallAudio[1] = zeroCallAudio[2] = zeroCallAudio[3] = zeroCallAudio[4] = '\0';
    EXPECT_FALSE(parseAudioPacket(zeroCallAudio).has_value());
}

TEST(UdpMedia, ReassemblesOutOfOrderFragmentsAndRecoversDropsViaNack) {
    std::string big(70000, '\0');
    for (std::size_t i = 0; i < big.size(); ++i)
        big[i] = static_cast<char>((i * 31 + 7) & 0xff);
    const auto count = fragmentCountFor(big.size());
    ASSERT_EQ(count, 62u);

    auto shared = std::make_shared<const std::string>(big);
    RetransmitCache cache;
    cache.store(7, 10, flagNackable | flagKey, streamScreen, shared, 1000);

    Reassembler rx;
    for (int i = count - 1; i >= 0; --i) {
        if (i == 3 || i == 17)
            continue;
        const auto chunk = buildFragment(7, 10, flagNackable | flagKey, streamScreen,
                                         static_cast<std::uint16_t>(i), count, big);
        const auto view = parseFragment(chunk);
        ASSERT_TRUE(view.has_value());
        EXPECT_FALSE(rx.push(*view, 1005).has_value());
    }

    const auto nacks = rx.collectNacks(1012);
    ASSERT_EQ(nacks.size(), 1u);
    EXPECT_EQ(nacks[0].msgId, 10u);
    EXPECT_EQ(nacks[0].missing, std::vector<std::uint16_t>({3, 17}));

    const auto wireNack = buildNack(nacks[0]);
    const auto parsedNack = parseNack(wireNack);
    ASSERT_TRUE(parsedNack.has_value());
    EXPECT_EQ(parsedNack->msgId, 10u);
    EXPECT_EQ(parsedNack->missing, nacks[0].missing);

    std::optional<AssembledMessage> completed;
    for (const auto idx : parsedNack->missing) {
        const auto recovered = cache.fragment(parsedNack->msgId, idx, 1020);
        ASSERT_TRUE(recovered.has_value());
        const auto view = parseFragment(*recovered);
        ASSERT_TRUE(view.has_value());
        completed = rx.push(*view, 1020);
    }
    ASSERT_TRUE(completed.has_value());
    EXPECT_EQ(completed->callId, 7u);
    EXPECT_EQ(completed->msgId, 10u);
    EXPECT_EQ(completed->streamKind, streamScreen);
    EXPECT_EQ(completed->payload, big);

    // Late duplicate fragment of completed msgId must be ignored.
    const auto dup = buildFragment(7, 10, flagNackable | flagKey, streamScreen, 0, count, big);
    EXPECT_FALSE(rx.push(*parseFragment(dup), 1025).has_value());
    // Same msgId under a new callId is treated as a distinct call entry.
    const auto nextCall = buildFragment(8, 10, flagNackable | flagKey, streamScreen, 0, 1, "fresh-call");
    const auto nextDone = rx.push(*parseFragment(nextCall), 1026);
    ASSERT_TRUE(nextDone.has_value());
    EXPECT_EQ(nextDone->callId, 8u);
    EXPECT_EQ(nextDone->payload, "fresh-call");

    // Non-nackable screen audio never emits NACKs and expires cleanly.
    const std::string audio(3844, 's');
    const auto audioCount = fragmentCountFor(audio.size());
    ASSERT_EQ(audioCount, 4u);
    for (std::uint16_t i = 0; i < audioCount; ++i) {
        if (i == 1)
            continue;
        auto f = buildFragment(8, 11, flagScreenAudio, streamScreenAudio, i, audioCount, audio);
        EXPECT_FALSE(rx.push(*parseFragment(f), 2000).has_value());
    }
    EXPECT_TRUE(rx.collectNacks(2050).empty());
    EXPECT_TRUE(rx.collectNacks(2200).empty());

    // Keyframe completion evicts older incomplete deltas of the same stream.
    const std::string delta(3000, 'd');
    const auto deltaCount = fragmentCountFor(delta.size());
    auto d0 = buildFragment(8, 20, flagNackable, streamScreen, 0, deltaCount, delta);
    EXPECT_FALSE(rx.push(*parseFragment(d0), 3000).has_value());
    const std::string key(500, 'k');
    auto k0 = buildFragment(8, 21, flagNackable | flagKey, streamScreen, 0, 1, key);
    auto keyDone = rx.push(*parseFragment(k0), 3005);
    ASSERT_TRUE(keyDone.has_value());
    EXPECT_EQ(keyDone->payload, key);
    EXPECT_TRUE(rx.collectNacks(3050).empty());

    // Expired retransmit cache entries must not be served.
    EXPECT_FALSE(cache.fragment(10, 3, 1500).has_value());

    // Stale fragments from an older callId must be dropped and must not generate NACKs.
    Reassembler isolated;
    const std::string activeFrame(3000, 'n');
    const auto activeCount = fragmentCountFor(activeFrame.size());
    ASSERT_GE(activeCount, 3u);
    EXPECT_FALSE(isolated.push(
                     *parseFragment(buildFragment(10, 1, flagNackable, streamScreen, 0, activeCount, activeFrame)),
                     4000)
                     .has_value());
    EXPECT_FALSE(isolated.push(
                     *parseFragment(buildFragment(9, 99, flagNackable, streamScreen, 0, activeCount, activeFrame)),
                     4001)
                     .has_value());
    const auto isolatedNacks = isolated.collectNacks(4020);
    ASSERT_EQ(isolatedNacks.size(), 1u);
    EXPECT_EQ(isolatedNacks[0].msgId, 1u);

    // Camera frames (streamCamera) must not trigger premature newerArrived NACKs for in-flight screen frames.
    Reassembler mixedStreams;
    const std::string screenBig(20000, 's');
    const auto screenCount = fragmentCountFor(screenBig.size());
    ASSERT_GT(screenCount, 5u);
    EXPECT_FALSE(mixedStreams.push(
                     *parseFragment(buildFragment(12, 50, flagNackable | flagKey, streamScreen, 0, screenCount,
                                                  screenBig)),
                     5000)
                     .has_value());
    const auto camDone = mixedStreams.push(
        *parseFragment(buildFragment(12, 51, 0, streamCamera, 0, 1, "cam-jpeg")), 5002);
    ASSERT_TRUE(camDone.has_value());
    EXPECT_EQ(camDone->streamKind, streamCamera);
    EXPECT_TRUE(mixedStreams.collectNacks(5003).empty());
}

TEST(UdpMedia, ReassemblesLargeSlowJpegWhileTimingOutIdleAndOverlongFrames) {
    // 396,445-byte JPEG (348 fragments) streamed continuously over ~348 ms (~9 Mbps) with collectNacks
    // ticked every 10 ms must assemble completely instead of expiring at 110 ms from firstMs.
    std::string jpeg(396445, '\0');
    for (std::size_t i = 0; i < jpeg.size(); ++i)
        jpeg[i] = static_cast<char>((i * 29 + 13) & 0xff);
    const auto count = fragmentCountFor(jpeg.size());
    ASSERT_EQ(count, 348u);

    Reassembler rx;
    std::optional<AssembledMessage> done;
    std::int64_t nextTick = 1010;
    for (std::uint16_t i = 0; i < count; ++i) {
        const std::int64_t nowMs = 1000 + i; // ~1 ms/fragment -> 347 ms total
        const auto chunk = buildFragment(3, 100, 0, streamScreen, i, count, jpeg);
        const auto view = parseFragment(chunk);
        ASSERT_TRUE(view.has_value());
        done = rx.push(*view, nowMs);
        while (nextTick <= nowMs) {
            EXPECT_TRUE(rx.collectNacks(nextTick).empty());
            nextTick += 10;
        }
    }
    ASSERT_TRUE(done.has_value());
    EXPECT_EQ(done->callId, 3u);
    EXPECT_EQ(done->msgId, 100u);
    EXPECT_EQ(done->payload, jpeg);

    // An idle incomplete JPEG with no new fragments must still be evicted after idleTtl.
    const std::string stalled(5000, 'x');
    const auto stalledCount = fragmentCountFor(stalled.size());
    EXPECT_FALSE(
        rx.push(*parseFragment(buildFragment(3, 101, 0, streamScreen, 0, stalledCount, stalled)), 2000)
            .has_value());
    EXPECT_TRUE(rx.collectNacks(2150).empty()); // evicted (> 120 ms idle)
    for (std::uint16_t i = 1; i < stalledCount; ++i) {
        EXPECT_FALSE(
            rx.push(*parseFragment(buildFragment(3, 101, 0, streamScreen, i, stalledCount, stalled)), 2160)
                .has_value());
    }

    // Even with continuous trickled fragments, a frame exceeding maxTtl (1000 ms) must be evicted.
    const std::string trickle(30000, 't');
    const auto trickleCount = fragmentCountFor(trickle.size());
    ASSERT_GT(trickleCount, 15u);
    for (std::uint16_t i = 0; i < 12; ++i) {
        const std::int64_t t = 3000 + std::int64_t(i) * 100;
        EXPECT_FALSE(
            rx.push(*parseFragment(buildFragment(3, 102, 0, streamScreen, i, trickleCount, trickle)), t)
                .has_value());
        EXPECT_TRUE(rx.collectNacks(t).empty());
    }
    // After t=4100 (firstMs=3000 -> elapsed > 1000 ms), slot was dropped; pushing remaining fragments won't complete.
    std::optional<AssembledMessage> trickleDone;
    for (std::uint16_t i = 12; i < trickleCount; ++i) {
        trickleDone =
            rx.push(*parseFragment(buildFragment(3, 102, 0, streamScreen, i, trickleCount, trickle)), 4110);
    }
    EXPECT_FALSE(trickleDone.has_value());
}

} // namespace
