#pragma once
#include "protocol/rtc_encoder.hpp"

#include <QByteArray>
#include <QImage>
#include <QObject>
#include <QString>
#include <memory>

// One server-issued room. Destroying this object immediately detaches its Qt
// signals. SDK teardown runs on the worker that owns the connection.
class LiveKitRoom final : public QObject {
    Q_OBJECT
  public:
    // screenOwner == 0 for the call, otherwise the sharing user's ID.
    LiveKitRoom(QString url, QString token, int screenOwner, rtc::ScreenEncoder encoder = {});
    ~LiveKitRoom() override;

    // 20 ms signed PCM16, 24 kHz mono microphone or 48 kHz stereo desktop.
    void sendAudio(QByteArray pcm);
    void sendVideo(QImage image);

  signals:
    void connected();
    void failed();
    void screenCodec(QString codec);
    void screenEncoderFailed();
    // NetEq delivers 10 ms of PCM16 at 48 kHz, mono or interleaved stereo.
    void audioIn(int userId, QByteArray pcm);
    void videoIn(int userId, QImage image);

  private:
    struct Session;
    std::shared_ptr<Session> session_;
    void deliver();
};
