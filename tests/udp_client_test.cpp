#include "monocypher/monocypher.h"
#include "network/udp_media_client.hpp"
#include <gtest/gtest.h>
#include <QCoreApplication>
#include <QEventLoop>
#include <QHostAddress>
#include <QNetworkDatagram>
#include <QTimer>
#include <QUdpSocket>
#include <array>
#include <set>
#include <string>

namespace {
using namespace protocol::udp;

QByteArray sealServer(Channel channel, std::uint64_t id, std::uint64_t counter,
                      const std::array<std::uint8_t, keySize>& key, std::string_view plaintext) {
    QByteArray out(int(overhead + plaintext.size()), Qt::Uninitialized);
    auto* bytes = reinterpret_cast<std::uint8_t*>(out.data());
    writeEnvelopeHeader(bytes, {channel, Direction::ServerToClient, id, counter});
    std::uint8_t nonce[nonceSize]{};
    buildNonce(nonce, bytes);
    crypto_aead_lock(bytes + overhead, bytes + headerSize, key.data(), nonce, bytes, headerSize,
                     reinterpret_cast<const std::uint8_t*>(plaintext.data()), plaintext.size());
    return out;
}

bool openClient(const QByteArray& raw, const std::array<std::uint8_t, keySize>& key, EnvelopeHeader& header,
                std::string& plaintext) {
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(raw.constData());
    const auto parsed = parseEnvelopeHeader(bytes, std::size_t(raw.size()));
    if (!parsed || parsed->direction != Direction::ClientToServer)
        return false;
    header = *parsed;
    std::uint8_t nonce[nonceSize]{};
    buildNonce(nonce, bytes);
    const std::size_t plainSize = std::size_t(raw.size()) - overhead;
    plaintext.resize(plainSize);
    return crypto_aead_unlock(reinterpret_cast<std::uint8_t*>(plaintext.data()), bytes + headerSize,
                              key.data(), nonce, bytes, headerSize, bytes + overhead, plainSize) == 0;
}

template <class Pred> bool waitUntil(Pred pred, int timeoutMs = 4000) {
    QEventLoop loop;
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
        if (pred())
            loop.quit();
    });
    poll.start(10);
    QTimer::singleShot(timeoutMs, &loop, &QEventLoop::quit);
    loop.exec();
    return pred();
}

TEST(UdpClient, MultiPortFailoverAeadReplayFragmentationAndNack) {
    // Bind two local server sockets: blocked drops everything, working replies with valid AEAD Pongs.
    QUdpSocket blocked, working;
    ASSERT_TRUE(blocked.bind(QHostAddress::LocalHost, 0));
    ASSERT_TRUE(working.bind(QHostAddress::LocalHost, 0));
    const quint16 blockedPort = blocked.localPort();
    const quint16 workingPort = working.localPort();

    const QString udpIdHex = QStringLiteral("1122334455667788");
    const QString udpKeyHex =
        QStringLiteral("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
    const auto parsedId = parseUdpId(udpIdHex.toStdString());
    ASSERT_TRUE(parsedId.has_value());
    const auto udpId = *parsedId;
    std::array<std::uint8_t, keySize> key{};
    ASSERT_TRUE(decodeHex(udpKeyHex.toStdString(), key.data(), key.size()));

    std::uint64_t serverAudioCounter = 1, serverVideoCounter = 1;
    constexpr std::uint32_t audioServerToken = 0x1a2b3c4du;
    constexpr std::uint32_t videoServerToken = 0x5e6f7a8bu;
    bool audioAcked = false, videoAcked = false;
    QHostAddress clientAudioAddr, clientVideoAddr;
    quint16 clientAudioPort = 0, clientVideoPort = 0;
    QByteArray rxAudioFromClient, rxVideoFromClient;
    std::uint32_t rxAudioCallId = 0, rxVideoCallId = 0;
    Reassembler serverAudioRx, serverVideoRx;
    RetransmitCache serverVideoCache;
    int nacksReceived = 0;

    QObject::connect(&working, &QUdpSocket::readyRead, &working, [&] {
        while (working.hasPendingDatagrams()) {
            const auto dgram = working.receiveDatagram();
            EnvelopeHeader hdr;
            std::string plain;
            if (!openClient(dgram.data(), key, hdr, plain) || hdr.id != udpId)
                continue;
            if (hdr.channel == Channel::Audio) {
                clientAudioAddr = dgram.senderAddress();
                clientAudioPort = quint16(dgram.senderPort());
            } else {
                clientVideoAddr = dgram.senderAddress();
                clientVideoPort = quint16(dgram.senderPort());
            }
            const auto type = static_cast<PacketType>(plain[0]);
            if (type == PacketType::Ping) {
                const auto probe = parseProbe(plain, PacketType::Ping);
                if (!probe)
                    continue;
                if (hdr.channel == Channel::Video)
                    EXPECT_EQ(dgram.data().size(), int(overhead + videoProbePlainSize));
                else
                    EXPECT_EQ(dgram.data().size(), int(overhead + 9));
                auto& ctr = hdr.channel == Channel::Audio ? serverAudioCounter : serverVideoCounter;
                const auto sTok = hdr.channel == Channel::Audio ? audioServerToken : videoServerToken;
                const std::size_t pongSize = hdr.channel == Channel::Video ? videoProbePlainSize : 0;
                working.writeDatagram(
                    sealServer(hdr.channel, udpId, ctr++, key, buildPong(probe->clientToken, sTok, pongSize)),
                    dgram.senderAddress(), quint16(dgram.senderPort()));
            } else if (type == PacketType::Ack) {
                const auto sTok = parseAck(plain);
                if (sTok && hdr.channel == Channel::Audio && *sTok == audioServerToken) {
                    audioAcked = true;
                    working.writeDatagram(
                        sealServer(Channel::Audio, udpId, serverAudioCounter++, key, buildAck(*sTok)),
                        dgram.senderAddress(), quint16(dgram.senderPort()));
                }
                if (sTok && hdr.channel == Channel::Video && *sTok == videoServerToken) {
                    videoAcked = true;
                    working.writeDatagram(
                        sealServer(Channel::Video, udpId, serverVideoCounter++, key, buildAck(*sTok)),
                        dgram.senderAddress(), quint16(dgram.senderPort()));
                }
            } else if (type == PacketType::Audio) {
                auto pkt = parseAudioPacket(plain);
                if (!pkt)
                    continue;
                rxAudioCallId = pkt->callId;
                rxAudioFromClient = QByteArray(pkt->data.data(), int(pkt->data.size()));
            } else if (type == PacketType::Fragment) {
                auto view = parseFragment(plain);
                if (!view)
                    continue;
                auto& rx = hdr.channel == Channel::Audio ? serverAudioRx : serverVideoRx;
                if (auto msg = rx.push(*view, 100)) {
                    if (hdr.channel == Channel::Audio) {
                        rxAudioCallId = msg->callId;
                        rxAudioFromClient = QByteArray(msg->payload.data(), int(msg->payload.size()));
                    } else {
                        rxVideoCallId = msg->callId;
                        rxVideoFromClient = QByteArray(msg->payload.data(), int(msg->payload.size()));
                    }
                }
            } else if (type == PacketType::Nack) {
                auto nack = parseNack(plain);
                if (!nack)
                    continue;
                ++nacksReceived;
                for (auto idx : nack->missing) {
                    if (auto chunk = serverVideoCache.fragment(nack->msgId, idx, 200)) {
                        working.writeDatagram(
                            sealServer(Channel::Video, udpId, serverVideoCounter++, key, *chunk),
                            clientVideoAddr, clientVideoPort);
                    }
                }
            }
        }
    });

    UdpMediaClient client;
    QByteArray clientGotAudio, clientGotVideo;
    QObject::connect(&client, &UdpMediaClient::audioIn, &client,
                     [&](QByteArray d) { clientGotAudio = std::move(d); });
    QObject::connect(&client, &UdpMediaClient::videoIn, &client,
                     [&](QByteArray d) { clientGotVideo = std::move(d); });

    client.configure(QStringLiteral("127.0.0.1"), {blockedPort, workingPort}, udpIdHex, udpKeyHex);
    ASSERT_TRUE(
        waitUntil([&] { return client.audioReady() && client.videoReady() && audioAcked && videoAcked; }, 5000));
    EXPECT_EQ(client.audioPort(), workingPort);
    EXPECT_EQ(client.videoPort(), workingPort);

    const QByteArray voice(960, 'v');
    // Without an active server-assigned callId, media must not be sent over UDP.
    EXPECT_FALSE(client.sendAudio(voice));
    client.setCallId(7);
    ASSERT_TRUE(client.sendAudio(voice));
    ASSERT_TRUE(waitUntil([&] { return rxAudioFromClient == voice && rxAudioCallId == 7u; }));

    const QByteArray ksa = QByteArray("KSA1", 4) + QByteArray(3840, 's');
    ASSERT_TRUE(client.sendAudio(ksa));
    ASSERT_TRUE(waitUntil([&] { return rxAudioFromClient == ksa && rxAudioCallId == 7u; }));

    // Tampered MAC and wrong direction (reflection) must be silently rejected.
    QByteArray bogus = sealServer(Channel::Audio, udpId, serverAudioCounter, key, buildAudioPacket(7, "bad!"));
    bogus[int(headerSize)] = char(bogus[int(headerSize)] ^ 0x55);
    working.writeDatagram(bogus, clientAudioAddr, clientAudioPort);
    {
        QByteArray reflected(int(overhead + 9), Qt::Uninitialized);
        auto* bytes = reinterpret_cast<std::uint8_t*>(reflected.data());
        writeEnvelopeHeader(bytes, {Channel::Audio, Direction::ClientToServer, udpId, serverAudioCounter});
        std::uint8_t nonce[nonceSize]{};
        buildNonce(nonce, bytes);
        const auto plain = buildAudioPacket(7, "echo");
        crypto_aead_lock(bytes + overhead, bytes + headerSize, key.data(), nonce, bytes, headerSize,
                         reinterpret_cast<const std::uint8_t*>(plain.data()), plain.size());
        working.writeDatagram(reflected, clientAudioAddr, clientAudioPort);
    }

    const auto validDownlink =
        sealServer(Channel::Audio, udpId, serverAudioCounter++, key, buildAudioPacket(7, "good-audio"));
    working.writeDatagram(validDownlink, clientAudioAddr, clientAudioPort);
    ASSERT_TRUE(waitUntil([&] { return clientGotAudio == "good-audio"; }));
    clientGotAudio.clear();
    working.writeDatagram(validDownlink, clientAudioAddr, clientAudioPort); // replay
    QCoreApplication::processEvents();
    EXPECT_TRUE(clientGotAudio.isEmpty());

    // Retired callId packets from an earlier call must be dropped on downlink too.
    client.retireCallId(7);
    client.setCallId(8);
    working.writeDatagram(
        sealServer(Channel::Audio, udpId, serverAudioCounter++, key, buildAudioPacket(7, "stale-call")),
        clientAudioAddr, clientAudioPort);
    working.writeDatagram(
        sealServer(Channel::Audio, udpId, serverAudioCounter++, key, buildAudioPacket(8, "active-call")),
        clientAudioAddr, clientAudioPort);
    ASSERT_TRUE(waitUntil([&] { return clientGotAudio == "active-call"; }));

    // Downlink fragmented H.264 keyframe with simulated packet loss -> recovered via NACK.
    std::string videoFrame(25000, '\0');
    videoFrame[4] = 2;
    videoFrame[5] = 'K';
    videoFrame[6] = 'H';
    videoFrame[7] = '2';
    videoFrame[8] = '6';
    videoFrame[9] = 1;
    for (std::size_t i = 10; i < videoFrame.size(); ++i)
        videoFrame[i] = static_cast<char>((i * 17 + 3) & 0xff);
    const auto sharedFrame = std::make_shared<const std::string>(videoFrame);
    const auto frags = fragmentCountFor(videoFrame.size());
    ASSERT_GT(frags, 10u);
    serverVideoCache.store(8, 77, flagNackable | flagKey, streamScreen, sharedFrame, 150);
    const std::set<std::uint16_t> dropped{2, 9};
    for (std::uint16_t i = 0; i < frags; ++i) {
        if (dropped.count(i))
            continue;
        const auto chunk =
            buildFragment(8, 77, flagNackable | flagKey, streamScreen, i, frags, *sharedFrame);
        working.writeDatagram(sealServer(Channel::Video, udpId, serverVideoCounter++, key, chunk),
                              clientVideoAddr, clientVideoPort);
    }
    ASSERT_TRUE(waitUntil([&] { return clientGotVideo.size() == int(videoFrame.size()); }, 3000));
    EXPECT_GE(nacksReceived, 1);
    EXPECT_EQ(std::string(clientGotVideo.constData(), std::size_t(clientGotVideo.size())), videoFrame);

    QByteArray upVideo(18000, 'q');
    upVideo[0] = 1;
    ASSERT_TRUE(client.sendVideo(upVideo));
    ASSERT_TRUE(waitUntil([&] { return rxVideoFromClient == upVideo && rxVideoCallId == 8u; }));

    client.stop();
    EXPECT_FALSE(client.audioReady());
    EXPECT_FALSE(client.videoReady());
}

TEST(UdpClient, WaitsForServerAckConfirmationBeforeBecomingReady) {
    QUdpSocket server;
    ASSERT_TRUE(server.bind(QHostAddress::LocalHost, 0));
    const quint16 port = server.localPort();

    const QString udpIdHex = QStringLiteral("8877665544332211");
    const QString udpKeyHex =
        QStringLiteral("fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210");
    const auto udpId = *parseUdpId(udpIdHex.toStdString());
    std::array<std::uint8_t, keySize> key{};
    ASSERT_TRUE(decodeHex(udpKeyHex.toStdString(), key.data(), key.size()));

    std::uint64_t serverVideoCounter = 1;
    constexpr std::uint32_t staleToken = 0x13579bdfu;
    constexpr std::uint32_t freshToken = 0x2468ace0u;
    int videoPings = 0;
    bool gotStaleAck = false;
    bool gotFreshAck = false;
    QHostAddress clientAddr;
    quint16 clientPort = 0;

    QObject::connect(&server, &QUdpSocket::readyRead, &server, [&] {
        while (server.hasPendingDatagrams()) {
            const auto dgram = server.receiveDatagram();
            EnvelopeHeader hdr;
            std::string plain;
            if (!openClient(dgram.data(), key, hdr, plain) || hdr.id != udpId ||
                hdr.channel != Channel::Video)
                continue;
            const auto type = static_cast<PacketType>(plain[0]);
            if (type == PacketType::Ping) {
                if (const auto probe = parseProbe(plain, PacketType::Ping)) {
                    ++videoPings;
                    const auto tok = videoPings == 1 ? staleToken : freshToken;
                    server.writeDatagram(sealServer(Channel::Video, udpId, serverVideoCounter++, key,
                                                    buildPong(probe->clientToken, tok)),
                                         dgram.senderAddress(), quint16(dgram.senderPort()));
                }
            } else if (type == PacketType::Ack) {
                if (const auto token = parseAck(plain)) {
                    clientAddr = dgram.senderAddress();
                    clientPort = quint16(dgram.senderPort());
                    if (*token == staleToken)
                        gotStaleAck = true;
                    else if (*token == freshToken)
                        gotFreshAck = true;
                }
            }
        }
    });

    UdpMediaClient client;
    client.configure(QStringLiteral("127.0.0.1"), {port}, udpIdHex, udpKeyHex);
    ASSERT_TRUE(waitUntil([&] { return gotStaleAck; }, 3000));
    // Client must NOT report videoReady until the server confirms Ack back.
    EXPECT_FALSE(client.videoReady());

    // Wait for client to exhaust Ack retries and send a second Ping, then deliver a late Ack for the
    // superseded token — it must NOT mark videoReady.
    ASSERT_TRUE(waitUntil([&] { return gotFreshAck; }, 4000));
    server.writeDatagram(
        sealServer(Channel::Video, udpId, serverVideoCounter++, key, buildAck(staleToken)), clientAddr,
        clientPort);
    QCoreApplication::processEvents();
    EXPECT_FALSE(client.videoReady());

    server.writeDatagram(
        sealServer(Channel::Video, udpId, serverVideoCounter++, key, buildAck(freshToken)), clientAddr,
        clientPort);
    ASSERT_TRUE(waitUntil([&] { return client.videoReady(); }, 2000));
}

TEST(UdpClient, ReassemblesLargeSlowJpegWithPeriodicCollectNacks) {
    std::string jpeg(396445, '\0');
    for (std::size_t i = 0; i < jpeg.size(); ++i)
        jpeg[i] = static_cast<char>((i * 23 + 5) & 0xff);
    const auto count = fragmentCountFor(jpeg.size());
    ASSERT_EQ(count, 348u);

    Reassembler rx;
    std::optional<AssembledMessage> done;
    std::int64_t nextTick = 1010;
    for (std::uint16_t i = 0; i < count; ++i) {
        const std::int64_t nowMs = 1000 + i;
        const auto chunk = buildFragment(5, 200, 0, streamScreen, i, count, jpeg);
        const auto view = parseFragment(chunk);
        ASSERT_TRUE(view.has_value());
        done = rx.push(*view, nowMs);
        while (nextTick <= nowMs) {
            EXPECT_TRUE(rx.collectNacks(nextTick).empty());
            nextTick += 10;
        }
    }
    ASSERT_TRUE(done.has_value());
    EXPECT_EQ(done->callId, 5u);
    EXPECT_EQ(done->msgId, 200u);
    EXPECT_EQ(done->payload, jpeg);
}

TEST(UdpClient, KeepsVideoDisabledWhenPathBlocksFullSizeVideoDatagrams) {
    QUdpSocket server;
    ASSERT_TRUE(server.bind(QHostAddress::LocalHost, 0));
    const quint16 port = server.localPort();

    const QString udpIdHex = QStringLiteral("aabbccddeeff0011");
    const QString udpKeyHex =
        QStringLiteral("111122223333444455556666777788889999aaaabbbbccccddddeeeeffff0000");
    const auto udpId = *parseUdpId(udpIdHex.toStdString());
    std::array<std::uint8_t, keySize> key{};
    ASSERT_TRUE(decodeHex(udpKeyHex.toStdString(), key.data(), key.size()));

    std::uint64_t serverAudioCounter = 1, serverVideoCounter = 1;
    int droppedBigPongs = 0;

    QObject::connect(&server, &QUdpSocket::readyRead, &server, [&] {
        while (server.hasPendingDatagrams()) {
            const auto dgram = server.receiveDatagram();
            EnvelopeHeader hdr;
            std::string plain;
            if (!openClient(dgram.data(), key, hdr, plain) || hdr.id != udpId)
                continue;
            const auto type = static_cast<PacketType>(plain[0]);
            if (type == PacketType::Ping) {
                if (const auto probe = parseProbe(plain, PacketType::Ping)) {
                    const std::size_t pongSize = hdr.channel == Channel::Video ? videoProbePlainSize : 0;
                    auto& ctr = hdr.channel == Channel::Audio ? serverAudioCounter : serverVideoCounter;
                    const auto out =
                        sealServer(hdr.channel, udpId, ctr++, key, buildPong(probe->clientToken, 0x42u, pongSize));
                    if (out.size() > 1100) {
                        ++droppedBigPongs;
                        continue; // Simulate path MTU blackhole dropping >1100-byte S2C datagrams.
                    }
                    server.writeDatagram(out, dgram.senderAddress(), quint16(dgram.senderPort()));
                }
            } else if (type == PacketType::Ack) {
                if (const auto tok = parseAck(plain)) {
                    auto& ctr = hdr.channel == Channel::Audio ? serverAudioCounter : serverVideoCounter;
                    server.writeDatagram(sealServer(hdr.channel, udpId, ctr++, key, buildAck(*tok)),
                                         dgram.senderAddress(), quint16(dgram.senderPort()));
                }
            }
        }
    });

    UdpMediaClient client;
    client.configure(QStringLiteral("127.0.0.1"), {port}, udpIdHex, udpKeyHex);
    ASSERT_TRUE(waitUntil([&] { return client.audioReady() && droppedBigPongs >= 1; }, 3000));
    EXPECT_FALSE(client.videoReady());
}

} // namespace
