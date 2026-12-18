#pragma once
#include <QByteArray>
#include <QString>
#include <memory>
#include <mutex>

// A fresh instance is created only for an explicitly enabled share with viewers.
// Native callbacks supply whole stereo frames (48 kHz, interleaved little-endian S16).
class DesktopAudio final {
  public:
    static constexpr int pcmBytes = 960 * 2 * 2; // 20 ms
    DesktopAudio();
    ~DesktopAudio();
    void start();
    void stop();
    QByteArray takePacket();
    QString takeError();

  private:
    friend struct MediaTest;
    struct Impl;
    std::mutex mutex;
    QByteArray pending;
    QString error;
    std::unique_ptr<Impl> d;
    void push(const char* data, int bytes);
    void fail(QString message);
};
