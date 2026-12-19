#pragma once
#include "protocol/rtc_encoder.hpp"
#include <QImage>
#include <QJsonObject>
#include <QTimer>
#include <memory>

class Transport;
class LiveKitRoom;

// One signaling session owns the current grants. Only /ws may switch media routes.
class RtcSession final : public QObject {
  public:
    explicit RtcSession(Transport& net);
    ~RtcSession() override;
    void clear();
    void outgoing(QJsonObject& command);
    void incoming(QJsonObject& event);
    bool legacy() const { return !enabled || (room && confirmed && !active); }
    void audio(QByteArray data);
    void video(int kind, QImage image);
    rtc::ScreenEncoderFactory screenEncoder;
    QString screenCodec() const { return publish.codec; }

  private:
    struct Route {
        QString name;
        QString codec;
        QJsonValue sources;
        std::unique_ptr<LiveKitRoom> client;
    };
    Transport& net;
    Route call, publish, watch;
    QTimer refresh, expires;
    QString request;
    int self = 0, room = 0, watching = 0;
    bool enabled = false, active = false, confirmed = false, fallback = false;

    void stop();
    void authorize(Route& route, const QString& url, const QJsonObject& grant, int owner);
    void failed();
};
