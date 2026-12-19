#pragma once
#include "protocol/rtc_encoder.hpp"

#include <QByteArray>
#include <QImage>
#include <memory>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTimer>
#include <functional>

class QWebSocket;
class RtcSession;

class Transport : public QObject {
    Q_OBJECT
  public:
    explicit Transport(QObject* parent = nullptr);
    ~Transport() override;

    void login(QString address, QString name, QString password, QString invite = QString(),
               bool remember = false);
    void resume(QString address);
    void logout();
    bool send(QJsonObject obj);
    void sendAudio(QByteArray data);
    qint64 videoBacklog() const;
    void sendRtcVideo(int kind, QImage image);
    void setRtcScreenEncoder(rtc::ScreenEncoderFactory factory);
    QString rtcScreenCodec() const;
    void sendVideo(QByteArray data);
    void upload(int channel, QString path, QString body, QString nonce, int reply);
    void download(QString id, QString path);
    void invite();
    QString origin() const { return origin_; }

  signals:
    void eventReceived(QJsonObject obj);
    void audioIn(QByteArray data);
    void rtcChanged(bool active);
    void rtcAudioIn(int id, bool share, QByteArray pcm);
    void rtcVideoIn(int id, int kind, QImage image);
    void videoIn(QByteArray data);
    void videoCongested();
    void error(QString message);
    void disconnected();
    void signedOut();
    void uploaded(QString nonce, bool ok);
    void downloaded(QString path);
    void invitation(QString url);
    void mediaReady(bool ready);

  private:
    std::unique_ptr<RtcSession> rtc_;
    QNetworkAccessManager net_;
    QSet<QNetworkReply*> requests_;
    QString origin_;
    QByteArray token_;
    QString videoKey_;
    QWebSocket* chat_ = nullptr;
    QWebSocket* video_ = nullptr;
    bool remember_ = false;
    bool chatReady_ = false;
    bool videoReady_ = false;
    QTimer retryChat_, retryVideo_;
    int backoff_ = 1000;

    QString settingsKey() const;
    QNetworkRequest request(const QString& path, bool authenticated = true) const;
    void watch(QNetworkReply* reply, std::function<void(QNetworkReply*)> done, qint64 limit = 128 * 1024);
    void start(QString address, QJsonObject auth);
    void verify(bool retry);
    bool accepted(QNetworkReply* reply);
    void open(bool media);
    void lost(bool media);
    void retry();
    void clear();
    void forget();
};
