#pragma once

#include <QByteArray>
#include <QImage>
#include <QObject>
#include <QString>
#include <memory>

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
    void setScreenPeers(bool hd, bool confirmed, bool newViewer);
    void videoCongested();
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

  private:
    friend struct MediaTest;
    struct Impl;
    std::unique_ptr<Impl> d;
};
