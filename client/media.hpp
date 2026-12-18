#pragma once

#include <QByteArray>
#include <QImage>
#include <QObject>
#include <QString>
#include <memory>
#include <functional>

class QWidget;

class Media final : public QObject {
    Q_OBJECT
  public:
    explicit Media(QObject* parent = nullptr);
    ~Media() override;

    void start();
    bool listeningOnly() const;
    void settings(QWidget* parent);
    void stop();
    void setMuted(bool muted);
    void setDeaf(bool deaf);
    void receiveAudio(const QByteArray& data);
    void receiveVideo(const QByteArray& data);
    void removePeer(int id, int kind = 0);
    void setScreenPeers(bool hd, bool confirmed, bool newViewer, bool vp8 = false, bool hasViewers = true);
    void videoCongested();
    void shareAudio(bool on);
    void setStreamSource(int id);
    void setStreamVolume(int percent);
    void setVideoBacklog(std::function<qint64()> queuedBytes);
    void clearViewers();
    void startCamera();
    void startScreen(QWidget* parent);
    void stopVideo(int kind);

  signals:
    void audioOut(QByteArray data);
    void videoOut(QByteArray data);
    void frame(int id, int kind, QImage image);
    void speaking(int id, bool on);
    void error(QString message);
    void started();
    void stopped();
    void videoState(int kind, bool active);
    void screenSize(QSize resolution);
    void shareAudioFailed(QString message);
    void screenRate(QSize resolution, int fps, bool vp8);

  private:
    friend struct MediaTest;
    struct Impl;
    std::unique_ptr<Impl> d;
};
