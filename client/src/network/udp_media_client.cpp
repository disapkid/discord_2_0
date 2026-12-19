#include "network/udp_media_client.hpp"
#include "protocol/video_packet.hpp"
#include "monocypher/monocypher.h"

#include <QHostInfo>
#include <QNetworkDatagram>
#include <QRandomGenerator>
#include <QUdpSocket>
#include <QVariant>
#include <algorithm>
#include <cstring>
#include <utility>

namespace {
using namespace protocol::udp;

QByteArray sealDatagram(Channel channel, std::uint64_t id, std::uint64_t counter,
                        const std::array<std::uint8_t, keySize>& key, std::string_view plaintext) {
    if (plaintext.empty() || plaintext.size() > maxPlaintext)
        return {};
    QByteArray out(int(overhead + plaintext.size()), Qt::Uninitialized);
    auto* bytes = reinterpret_cast<std::uint8_t*>(out.data());
    writeEnvelopeHeader(bytes, {channel, Direction::ClientToServer, id, counter});
    std::uint8_t nonce[nonceSize]{};
    buildNonce(nonce, bytes);
    crypto_aead_lock(bytes + overhead, bytes + headerSize, key.data(), nonce, bytes, headerSize,
                     reinterpret_cast<const std::uint8_t*>(plaintext.data()), plaintext.size());
    return out;
}

bool openDatagram(const std::uint8_t* raw, std::size_t size, const std::array<std::uint8_t, keySize>& key,
                  std::string& plaintext) {
    if (size <= overhead || size > maxDatagram)
        return false;
    std::uint8_t nonce[nonceSize]{};
    buildNonce(nonce, raw);
    const std::size_t plainSize = size - overhead;
    plaintext.resize(plainSize);
    if (crypto_aead_unlock(reinterpret_cast<std::uint8_t*>(plaintext.data()), raw + headerSize, key.data(),
                           nonce, raw, headerSize, raw + overhead, plainSize) != 0) {
        plaintext.clear();
        return false;
    }
    return true;
}

void tuneSocket(QUdpSocket* socket) {
    socket->setSocketOption(QAbstractSocket::ReceiveBufferSizeSocketOption, 2 * 1024 * 1024);
    socket->setSocketOption(QAbstractSocket::SendBufferSizeSocketOption, 2 * 1024 * 1024);
}
} // namespace

UdpMediaClient::UdpMediaClient(QObject* parent) : QObject(parent) {
    clock_.start();
    probeTimer_.setInterval(400);
    connect(&probeTimer_, &QTimer::timeout, this, &UdpMediaClient::probeTick);
    nackTimer_.setInterval(10);
    nackTimer_.setTimerType(Qt::PreciseTimer);
    connect(&nackTimer_, &QTimer::timeout, this, &UdpMediaClient::nackTick);
    paceTimer_.setSingleShot(true);
    paceTimer_.setTimerType(Qt::PreciseTimer);
    connect(&paceTimer_, &QTimer::timeout, this, &UdpMediaClient::drainVideoTx);
}

UdpMediaClient::~UdpMediaClient() {
    stop();
}

void UdpMediaClient::configure(const QString& host, const QVector<quint16>& ports, const QString& udpIdHex,
                               const QString& udpKeyHex) {
    stop();
    if (host.isEmpty() || ports.isEmpty())
        return;
    const auto idBytes = udpIdHex.toLatin1();
    const auto parsedId = parseUdpId(std::string_view(idBytes.constData(), std::size_t(idBytes.size())));
    auto keyBytes = udpKeyHex.toLatin1();
    std::array<std::uint8_t, keySize> decodedKey{};
    const bool keyOk = parsedId && decodeHex(std::string_view(keyBytes.constData(), std::size_t(keyBytes.size())),
                                             decodedKey.data(), decodedKey.size());
    crypto_wipe(keyBytes.data(), std::size_t(keyBytes.size()));
    if (!keyOk) {
        crypto_wipe(decodedKey.data(), decodedKey.size());
        return;
    }

    QVector<quint16> validPorts;
    for (const auto p : ports) {
        if (p >= 1024 && !validPorts.contains(p) && validPorts.size() < int(maxPorts))
            validPorts.push_back(p);
    }
    if (validPorts.isEmpty()) {
        crypto_wipe(decodedKey.data(), decodedKey.size());
        return;
    }

    udpId_ = *parsedId;
    key_ = decodedKey;
    crypto_wipe(decodedKey.data(), decodedKey.size());
    ports_ = std::move(validPorts);
    configured_ = true;

    const int base = static_cast<int>(udpId_ % static_cast<std::uint64_t>(ports_.size()));
    audio_ = {};
    video_ = {};
    audio_.portIndex = base;
    video_.portIndex = ports_.size() > 1 ? (base + 1) % int(ports_.size()) : base;

    QHostAddress direct;
    if (direct.setAddress(host)) {
        startSockets({direct});
        return;
    }
    if (host.compare(QStringLiteral("localhost"), Qt::CaseInsensitive) == 0) {
        startSockets({QHostAddress::LocalHost, QHostAddress::LocalHostIPv6});
        return;
    }
    const auto gen = generation_;
    QHostInfo::lookupHost(host, this, [this, gen](const QHostInfo& info) {
        if (gen != generation_ || !configured_ || info.error() != QHostInfo::NoError)
            return;
        QVector<QHostAddress> addrs;
        for (const auto& addr : info.addresses()) {
            if (addr.protocol() == QAbstractSocket::IPv4Protocol && !addrs.contains(addr))
                addrs.push_back(addr);
        }
        for (const auto& addr : info.addresses()) {
            if (addr.protocol() == QAbstractSocket::IPv6Protocol && !addrs.contains(addr))
                addrs.push_back(addr);
        }
        if (!addrs.isEmpty())
            startSockets(addrs);
    });
}

void UdpMediaClient::stop() {
    ++generation_;
    const bool wasReady = audio_.ready || video_.ready;
    configured_ = false;
    probeTimer_.stop();
    nackTimer_.stop();
    paceTimer_.stop();
    auto closeSocket = [](QUdpSocket*& s) {
        if (auto* old = std::exchange(s, nullptr)) {
            old->disconnect();
            old->close();
            old->deleteLater();
        }
    };
    closeSocket(audioSocket_);
    closeSocket(videoSocket_);
    serverAddrs_.clear();
    addrIndex_ = 0;
    serverAddr_.clear();
    ports_.clear();
    udpId_ = 0;
    callId_ = 0;
    retiredCallIds_.clear();
    crypto_wipe(key_.data(), key_.size());
    audio_ = {};
    video_ = {};
    videoTxQueue_.clear();
    videoTxBytes_ = 0;
    videoCache_.clear();
    nackReplyWindowMs_ = 0;
    nackRepliesInWindow_ = 0;
    if (wasReady)
        emit stateChanged();
}

void UdpMediaClient::setCallId(std::uint32_t callId) {
    if (callId_ == callId)
        return;
    callId_ = callId;
    videoTxQueue_.clear();
    videoTxBytes_ = 0;
    videoCache_.clear();
    paceTimer_.stop();
    audio_.reassembler.clear();
    video_.reassembler.clear();
}

void UdpMediaClient::retireCallId(std::uint32_t callId) {
    if (!callId || isRetiredCall(callId))
        return;
    if (retiredCallIds_.size() >= 32)
        retiredCallIds_.pop_front();
    retiredCallIds_.push_back(callId);
}

bool UdpMediaClient::isRetiredCall(std::uint32_t callId) const {
    return std::find(retiredCallIds_.begin(), retiredCallIds_.end(), callId) != retiredCallIds_.end();
}

quint16 UdpMediaClient::audioPort() const {
    if (!audio_.ready || audio_.portIndex < 0 || audio_.portIndex >= ports_.size())
        return 0;
    return ports_.at(audio_.portIndex);
}

quint16 UdpMediaClient::videoPort() const {
    if (!video_.ready || video_.portIndex < 0 || video_.portIndex >= ports_.size())
        return 0;
    return ports_.at(video_.portIndex);
}

qint64 UdpMediaClient::videoBacklog() const {
    return videoTxBytes_ + (videoSocket_ ? videoSocket_->bytesToWrite() : 0);
}

void UdpMediaClient::startSockets(const QVector<QHostAddress>& addrs) {
    if (!configured_ || ports_.isEmpty() || addrs.isEmpty())
        return;
    serverAddrs_ = addrs;
    addrIndex_ = 0;
    openCurrentAddress();
}

void UdpMediaClient::openCurrentAddress() {
    if (!configured_ || ports_.isEmpty())
        return;
    auto closeSocket = [](QUdpSocket*& s) {
        if (auto* old = std::exchange(s, nullptr)) {
            old->disconnect();
            old->close();
            old->deleteLater();
        }
    };
    while (addrIndex_ >= 0 && addrIndex_ < serverAddrs_.size()) {
        closeSocket(audioSocket_);
        closeSocket(videoSocket_);
        serverAddr_ = serverAddrs_.at(addrIndex_);
        bindSocket(audioSocket_, Channel::Audio);
        bindSocket(videoSocket_, Channel::Video);
        if (audioSocket_ || videoSocket_)
            break;
        ++addrIndex_;
    }
    if (!audioSocket_ && !videoSocket_) {
        probeTimer_.stop();
        nackTimer_.stop();
        return;
    }
    const auto nowMs = clock_.elapsed();
    if (audioSocket_)
        sendProbe(Channel::Audio, nowMs);
    if (videoSocket_)
        sendProbe(Channel::Video, nowMs);
    probeTimer_.start();
    nackTimer_.start();
}

void UdpMediaClient::bindSocket(QUdpSocket*& slot, Channel channel) {
    auto* socket = new QUdpSocket(this);
    const auto bindAddr = serverAddr_.protocol() == QAbstractSocket::IPv6Protocol ? QHostAddress::AnyIPv6
                                                                                  : QHostAddress::AnyIPv4;
    if (!socket->bind(bindAddr, 0)) {
        socket->deleteLater();
        return;
    }
    tuneSocket(socket);
    connect(socket, &QUdpSocket::readyRead, this, [this, channel] { readPending(channel); });
    slot = socket;
}

void UdpMediaClient::sendDatagram(Channel channel, std::string_view plaintext) {
    auto* socket = channel == Channel::Audio ? audioSocket_ : videoSocket_;
    auto& st = channel == Channel::Audio ? audio_ : video_;
    if (!configured_ || !socket || serverAddr_.isNull() || st.portIndex < 0 || st.portIndex >= ports_.size())
        return;
    const auto packet = sealDatagram(channel, udpId_, st.txCounter++, key_, plaintext);
    if (!packet.isEmpty())
        socket->writeDatagram(packet, serverAddr_, ports_.at(st.portIndex));
}

void UdpMediaClient::sendProbe(Channel channel, std::int64_t nowMs) {
    auto& st = channel == Channel::Audio ? audio_ : video_;
    if (!st.ready) {
        st.serverToken = 0;
        st.confirmRetries = 0;
    }
    st.pendingToken = QRandomGenerator::global()->generate();
    st.lastProbeMs = nowMs;
    ++st.totalProbes;
    const std::size_t pingSize = channel == Channel::Video ? videoProbePlainSize : 0;
    sendDatagram(channel, buildPing(st.pendingToken, st.ready ? st.serverToken : 0, pingSize));
}

void UdpMediaClient::probeTick() {
    if (!configured_ || ports_.isEmpty())
        return;
    const auto nowMs = clock_.elapsed();
    bool changed = false;
    auto check = [&](Channel channel, QUdpSocket* socket, ChannelState& st) {
        if (!socket)
            return;
        if (st.ready) {
            if (nowMs - st.lastProbeRxMs > 9000) {
                st.ready = false;
                st.confirmRetries = 0;
                st.serverToken = 0;
                st.attemptsOnPort = 0;
                st.totalProbes = 0;
                if (ports_.size() > 1)
                    st.portIndex = (st.portIndex + 1) % int(ports_.size());
                if (channel == Channel::Video) {
                    videoTxQueue_.clear();
                    videoTxBytes_ = 0;
                    videoCache_.clear();
                    paceTimer_.stop();
                }
                st.reassembler.clear();
                changed = true;
                sendProbe(channel, nowMs);
            } else if (st.confirmRetries > 0 && st.serverToken) {
                --st.confirmRetries;
                sendDatagram(channel, buildAck(st.serverToken));
            } else if (nowMs - st.lastProbeMs >= 3000) {
                sendProbe(channel, nowMs);
            }
            return;
        }
        if (st.confirmRetries > 0 && st.serverToken) {
            --st.confirmRetries;
            sendDatagram(channel, buildAck(st.serverToken));
            return;
        }
        const int fullSweep = int(ports_.size()) * 2;
        const std::int64_t retryGap = st.totalProbes >= fullSweep ? 15000 : 700;
        if (nowMs - st.lastProbeMs < retryGap)
            return;
        if (++st.attemptsOnPort >= 2 && ports_.size() > 1) {
            st.attemptsOnPort = 0;
            st.portIndex = (st.portIndex + 1) % int(ports_.size());
        }
        sendProbe(channel, nowMs);
    };
    const int fullSweep = int(ports_.size()) * 2;
    const bool audioSwept =
        !audioSocket_ || (audio_.totalProbes >= fullSweep && nowMs - audio_.lastProbeMs >= 700);
    const bool videoSwept =
        !videoSocket_ || (video_.totalProbes >= fullSweep && nowMs - video_.lastProbeMs >= 700);
    if (!audio_.ready && !video_.ready && serverAddrs_.size() > 1 && addrIndex_ + 1 < serverAddrs_.size() &&
        audioSwept && videoSwept) {
        ++addrIndex_;
        audio_.attemptsOnPort = audio_.totalProbes = audio_.confirmRetries = 0;
        video_.attemptsOnPort = video_.totalProbes = video_.confirmRetries = 0;
        audio_.serverToken = video_.serverToken = 0;
        openCurrentAddress();
        return;
    }
    check(Channel::Audio, audioSocket_, audio_);
    check(Channel::Video, videoSocket_, video_);
    if (changed)
        emit stateChanged();
}

void UdpMediaClient::nackTick() {
    if (!configured_)
        return;
    const auto nowMs = clock_.elapsed();
    audio_.reassembler.collectNacks(nowMs);
    videoCache_.prune(nowMs);
    if (!video_.ready)
        return;
    for (const auto& nack : video_.reassembler.collectNacks(nowMs))
        sendDatagram(Channel::Video, buildNack(nack));
}

bool UdpMediaClient::sendAudio(const QByteArray& data) {
    if (!configured_ || !audio_.ready || !audioSocket_ || !callId_ || data.isEmpty())
        return false;
    const std::string_view view(data.constData(), std::size_t(data.size()));
    if (view.size() + 5 <= maxPlaintext) {
        sendDatagram(Channel::Audio, buildAudioPacket(callId_, view));
        return true;
    }
    const auto frags = fragmentCountFor(view.size());
    if (!frags)
        return false;
    const auto msgId = audio_.nextMsgId++;
    for (std::uint16_t i = 0; i < frags; ++i)
        sendDatagram(Channel::Audio,
                     buildFragment(callId_, msgId, flagScreenAudio, streamScreenAudio, i, frags, view));
    return true;
}

bool UdpMediaClient::sendVideo(const QByteArray& data) {
    if (!configured_ || !video_.ready || !videoSocket_ || !callId_ || data.isEmpty())
        return false;
    const bool predicted = screen::isPredictedVideo(data);
    if (videoBacklog() >= (predicted ? 192 : 64) * 1024) {
        if (data.at(0) == 2)
            emit videoCongested();
        return true;
    }
    const auto frags = fragmentCountFor(std::size_t(data.size()));
    if (!frags)
        return true;
    const std::uint8_t streamKind = data.at(0) == 1 ? streamCamera : streamScreen;
    const bool isKey = screen::isKeyframe(data);
    const std::uint8_t flags =
        (predicted ? flagNackable : std::uint8_t(0)) | (isKey ? flagKey : std::uint8_t(0));

    // Replace an older unsent JPEG of the same stream rather than queueing stale images.
    if (!predicted) {
        for (auto it = videoTxQueue_.begin(); it != videoTxQueue_.end();) {
            if (it->streamKind == streamKind && !(it->flags & flagNackable) && it->nextIndex == 0) {
                videoTxBytes_ -= qint64(it->remainingBytes);
                it = videoTxQueue_.erase(it);
            } else {
                ++it;
            }
        }
    }

    auto payload = std::make_shared<const std::string>(data.constData(), std::size_t(data.size()));
    const auto msgId = video_.nextMsgId++;
    if (flags & flagNackable)
        videoCache_.store(callId_, msgId, flags, streamKind, payload, clock_.elapsed());

    videoTxBytes_ += qint64(payload->size());
    videoTxQueue_.push_back({callId_, msgId, flags, streamKind, frags, 0, payload->size(), std::move(payload)});
    drainVideoTx();
    return true;
}

void UdpMediaClient::drainVideoTx() {
    if (!configured_ || !video_.ready || !videoSocket_ || !callId_) {
        videoTxQueue_.clear();
        videoTxBytes_ = 0;
        return;
    }
    int budget = 16;
    while (budget > 0 && !videoTxQueue_.empty()) {
        auto& front = videoTxQueue_.front();
        while (budget > 0 && front.nextIndex < front.fragCount) {
            const std::size_t offset = std::size_t(front.nextIndex) * maxChunkSize;
            const std::size_t chunkLen = std::min(maxChunkSize, front.payload->size() - offset);
            const auto plain = buildFragment(front.callId, front.msgId, front.flags, front.streamKind,
                                             front.nextIndex, front.fragCount, *front.payload);
            sendDatagram(Channel::Video, plain);
            ++front.nextIndex;
            front.remainingBytes = front.remainingBytes >= chunkLen ? front.remainingBytes - chunkLen : 0;
            videoTxBytes_ = std::max<qint64>(0, videoTxBytes_ - qint64(chunkLen));
            --budget;
        }
        if (front.nextIndex >= front.fragCount) {
            videoTxBytes_ = std::max<qint64>(0, videoTxBytes_ - qint64(front.remainingBytes));
            videoTxQueue_.pop_front();
        }
    }
    if (!videoTxQueue_.empty() && !paceTimer_.isActive())
        paceTimer_.start(1);
}

void UdpMediaClient::readPending(Channel channel) {
    auto* socket = channel == Channel::Audio ? audioSocket_ : videoSocket_;
    auto& st = channel == Channel::Audio ? audio_ : video_;
    if (!configured_ || !socket)
        return;
    const auto nowMs = clock_.elapsed();
    while (configured_ && (channel == Channel::Audio ? audioSocket_ : videoSocket_) == socket &&
           socket->hasPendingDatagrams()) {
        const auto dgram = socket->receiveDatagram(int(maxDatagram + 64));
        const auto raw = dgram.data();
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(raw.constData());
        const auto header = parseEnvelopeHeader(bytes, std::size_t(raw.size()));
        if (!header || header->direction != Direction::ServerToClient || header->channel != channel ||
            header->id != udpId_)
            continue;
        if (!st.replay.check(header->counter))
            continue;
        std::string plaintext;
        if (!openDatagram(bytes, std::size_t(raw.size()), key_, plaintext))
            continue;
        st.replay.accept(header->counter);
        st.lastRxMs = nowMs;

        const auto type = static_cast<PacketType>(plaintext[0]);
        if (type == PacketType::Pong) {
            if (const auto probe = parseProbe(plaintext, PacketType::Pong)) {
                if (probe->serverToken != 0 && (st.ready || probe->clientToken == st.pendingToken)) {
                    st.attemptsOnPort = 0;
                    st.totalProbes = 0;
                    st.lastProbeRxMs = nowMs;
                    st.serverToken = probe->serverToken;
                    st.confirmRetries = 2;
                    sendDatagram(channel, buildAck(st.serverToken));
                }
            }
        } else if (type == PacketType::Ack) {
            if (const auto token = parseAck(plaintext)) {
                if (*token == st.serverToken) {
                    st.confirmRetries = 0;
                    st.lastProbeRxMs = nowMs;
                    if (!st.ready) {
                        st.ready = true;
                        emit stateChanged();
                    }
                }
            }
        } else if (type == PacketType::Audio && channel == Channel::Audio) {
            if (const auto pkt = parseAudioPacket(plaintext)) {
                if (!isRetiredCall(pkt->callId))
                    emit audioIn(QByteArray(pkt->data.data(), int(pkt->data.size())));
            }
        } else if (type == PacketType::Fragment) {
            if (const auto frag = parseFragment(plaintext)) {
                if (!isRetiredCall(frag->header.callId)) {
                    if (auto assembled = st.reassembler.push(*frag, nowMs)) {
                        if (!isRetiredCall(assembled->callId)) {
                            QByteArray out(assembled->payload.data(), int(assembled->payload.size()));
                            if (channel == Channel::Audio)
                                emit audioIn(std::move(out));
                            else
                                emit videoIn(std::move(out));
                        }
                    }
                }
            }
        } else if (type == PacketType::Nack && channel == Channel::Video) {
            if (const auto nack = parseNack(plaintext)) {
                if (nowMs - nackReplyWindowMs_ >= 1000) {
                    nackReplyWindowMs_ = nowMs;
                    nackRepliesInWindow_ = 0;
                }
                for (const auto idx : nack->missing) {
                    if (nackRepliesInWindow_ >= 180)
                        break;
                    if (auto chunk = videoCache_.fragment(nack->msgId, idx, nowMs)) {
                        sendDatagram(Channel::Video, *chunk);
                        ++nackRepliesInWindow_;
                    }
                }
            }
        }
    }
}
