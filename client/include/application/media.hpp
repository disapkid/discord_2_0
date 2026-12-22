#pragma once

#include "domain/window_filter.hpp"
#include <QByteArray>
#include <QImage>
#include <QList>
#include <QObject>
#include <QString>
#include <memory>
#include <functional>

class QScreen;
class QCapturableWindow;

class Media final : public QObject {
    Q_OBJECT
  public:
    explicit Media(QObject* parent = nullptr);
    ~Media() override;

    enum class Cue { Join, Leave, Sent };
    Q_ENUM(Cue)
    void playCue(Cue cue);
    static bool supportsH264();
    void start();
    bool listeningOnly() const;
    bool inCall() const;
    void applySettings(bool noise, int quality, int volume);
    void stop();
    void setMuted(bool muted);
    void setDeaf(bool deaf);
    void setRtc(bool active);
    void receiveRtcAudio(int id, bool share, QByteArray pcm);
    void receiveAudio(const QByteArray& data);
    void receiveVideo(const QByteArray& data);
    void removePeer(int id, int kind = 0);
    void setScreenPeers(bool hd, bool confirmed, bool newViewer, bool vp8 = false, bool hasViewers = true,
                        bool h264 = false);
    void videoCongested();
    void repairScreen(bool h264Failed);
    void shareAudio(bool on);
    void setStreamSource(int id);
    void setStreamVolume(int percent);
    void setPeerVolume(int id, int percent);
    int peerVolume(int id) const;
    void clearPeerVolumes();
    void setVideoBacklog(std::function<qint64()> queuedBytes);
    void clearViewers();
    struct NativeWindow {
        QString title;
        quintptr id = 0;
        screen::picker::WindowIdentity identity;
    };
    struct NativeWindowSnapshot {
        QList<NativeWindow> windows;
        std::function<bool(quintptr)> wasDestroyed;
    };
    static NativeWindowSnapshot nativeWindows();
    void startCamera();
    void startScreen();
    void selectSource(QScreen* display, const QCapturableWindow& window, int quality);
    void selectWindow(quintptr nativeId, const screen::picker::WindowIdentity& identity, int quality);
    // A reduced local copy of the shared screen. Keeps capture running without viewers.
    void setScreenPreview(bool on);
    void stopVideo(int kind);

  signals:
    void chooseScreen(int profile);
    void audioOut(QByteArray data);
    void rtcVideoOut(int kind, QImage image);
    void videoOut(QByteArray data);
    void frame(int id, int kind, QImage image);
    void screenPreview(QImage image);
    void speaking(int id, bool on);
    void error(QString message);
    void started();
    void stopped();
    void videoState(int kind, bool active);
    void screenSize(QSize resolution);
    void needKeyframe(int sender, bool h264Failed);
    void viewerRate(int sender, int received, int decoded, QString codec);
    void shareAudioFailed(QString message);
    void screenRate(QSize resolution, int fps, QString codec, int sourceFps, int encodeMs, bool congested);

  private:
    friend struct MediaTest;
    struct Impl;
    std::unique_ptr<Impl> d;
};
