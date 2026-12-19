#pragma once

#include "protocol/udp_media.hpp"
#include <QByteArray>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVector>
#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <string_view>

class QUdpSocket;

// Multi-port XChaCha20-Poly1305 encrypted UDP transport for client audio and video.
// Probes server UDP ports independently for audio and video, fails over across ports,
// and lets Transport fall back seamlessly to WebSocket whenever UDP is unavailable.
class UdpMediaClient final : public QObject {
    Q_OBJECT
  public:
    explicit UdpMediaClient(QObject* parent = nullptr);
    ~UdpMediaClient() override;

    void configure(const QString& host, const QVector<quint16>& ports, const QString& udpIdHex,
                   const QString& udpKeyHex);
    void stop();
    void setCallId(std::uint32_t callId);
    void retireCallId(std::uint32_t callId);
    std::uint32_t callId() const { return callId_; }

    bool audioReady() const { return audio_.ready; }
    bool videoReady() const { return video_.ready; }
    quint16 audioPort() const;
    quint16 videoPort() const;
    qint64 videoBacklog() const;

    bool sendAudio(const QByteArray& data);
    bool sendVideo(const QByteArray& data);

  signals:
    void audioIn(QByteArray data);
    void videoIn(QByteArray data);
    void videoCongested();
    void stateChanged();

  private:
    struct ChannelState {
        int portIndex = 0;
        int attemptsOnPort = 0;
        int totalProbes = 0;
        bool ready = false;
        int confirmRetries = 0;
        std::uint32_t pendingToken = 0;
        std::uint32_t serverToken = 0;
        std::int64_t lastProbeMs = -100000;
        std::int64_t lastProbeRxMs = -100000;
        std::int64_t lastRxMs = -100000;
        std::uint64_t txCounter = 1;
        std::uint32_t nextMsgId = 1;
        protocol::udp::ReplayWindow replay;
        protocol::udp::Reassembler reassembler;
    };

    struct PendingVideo {
        std::uint32_t callId = 0;
        std::uint32_t msgId = 0;
        std::uint8_t flags = 0;
        std::uint8_t streamKind = 0;
        std::uint16_t fragCount = 0;
        std::uint16_t nextIndex = 0;
        std::size_t remainingBytes = 0;
        std::shared_ptr<const std::string> payload;
    };

    quint64 generation_ = 0;
    QVector<QHostAddress> serverAddrs_;
    int addrIndex_ = 0;
    QHostAddress serverAddr_;
    QVector<quint16> ports_;
    std::uint64_t udpId_ = 0;
    std::array<std::uint8_t, protocol::udp::keySize> key_{};
    bool configured_ = false;
    std::uint32_t callId_ = 0;
    std::deque<std::uint32_t> retiredCallIds_;

    QUdpSocket* audioSocket_ = nullptr;
    QUdpSocket* videoSocket_ = nullptr;
    ChannelState audio_;
    ChannelState video_;

    std::deque<PendingVideo> videoTxQueue_;
    qint64 videoTxBytes_ = 0;
    protocol::udp::RetransmitCache videoCache_;
    std::int64_t nackReplyWindowMs_ = 0;
    int nackRepliesInWindow_ = 0;

    QElapsedTimer clock_;
    QTimer probeTimer_;
    QTimer nackTimer_;
    QTimer paceTimer_;

    void startSockets(const QVector<QHostAddress>& addrs);
    void openCurrentAddress();
    void bindSocket(QUdpSocket*& slot, protocol::udp::Channel channel);
    void sendDatagram(protocol::udp::Channel channel, std::string_view plaintext);
    void sendProbe(protocol::udp::Channel channel, std::int64_t nowMs);
    void probeTick();
    void nackTick();
    void drainVideoTx();
    void readPending(protocol::udp::Channel channel);
    bool isRetiredCall(std::uint32_t callId) const;
};
