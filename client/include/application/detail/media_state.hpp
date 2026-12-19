#pragma once
#include "application/media.hpp"
#include "application/voice_processing.hpp"
#include "audio/desktop_audio.hpp"
#include "audio/noise_filter.hpp"
#include "video/screen_encoder.hpp"
#include "video/vp8.hpp"
#include "video/live_encoder.hpp"
#include "video/screen_h264.hpp"
#ifdef Q_OS_WIN
#include "platform/windows/hdr_capture_win.hpp"

#include <mutex>
#endif
#include <deque>
#include <atomic>

#include <QGuiApplication>
#include <QScreen>
#include <QAudioDevice>
#include <QAudioSink>
#include <QAudioSource>
#include <QBuffer>
#include <QCamera>
#include <QCameraDevice>
#include <QElapsedTimer>
#include <QHash>
#include <QImageReader>
#include <QMediaCaptureSession>
#include <QMediaDevices>
#include <QPointer>
#include <QScreenCapture>
#include <QThreadPool>
#include <QTimer>
#include <QSettings>
#include <QSoundEffect>
#include <QVideoFrame>
#include <QVideoSink>
#include <QWindowCapture>
#include <QtEndian>
#ifdef Q_OS_MACOS
#include <QPermissions>
#endif
#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

template <class T> T preferred(const QString& key, const QList<T>& devices, T fallback) {
    auto id = QSettings().value(key).toByteArray();
    if (id.isEmpty())
        return fallback;
    for (const auto& device : devices)
        if (device.id() == id)
            return device;
    // Do not open a different camera or microphone without the user's choice.
    return T{};
}

constexpr int rate = 24000;
constexpr int block = rate / 100;         // 10 ms in mono samples
constexpr int packetSize = block * 2 * 2; // 20 ms of signed 16-bit LE PCM
constexpr float voiceGain = 3.0f;         // +9.5 dB default voice boost before soft limiting
constexpr int maxPacket = screen::packetLimit;
constexpr int cameraKind = 1, screenKind = 2;

QAudioFormat audioFormat(const QAudioDevice& device);
qsizetype playbackTarget(const QAudioFormat& format, qsizetype capacity, qsizetype periodFrames = 0);
float softLimit(float x);
void appendSample(QByteArray& out, const QAudioFormat& format, float x);
void appendComponent(QByteArray& out, const QAudioFormat& format, float x);
struct Resampler {
    int phase = 0;
    float previous = 0;
    template <class Write> void push(float sample, int from, int to, Write write) {
        if (from > to) {
            // Average the area under each output interval when downsampling.
            int left = to;
            while (left) {
                int n = std::min(left, from - phase);
                previous += sample * n;
                phase += n;
                left -= n;
                if (phase == from) {
                    write(previous / from);
                    phase = 0;
                    previous = 0;
                }
            }
        } else if (from < to) {
            while (phase < to) {
                write(previous + (sample - previous) * (float(phase) / to));
                phase += from;
            }
            phase -= to;
            previous = sample;
        } else {
            write(sample);
        }
    }
};

struct StreamAudio {
    static constexpr int half = DesktopAudio::pcmBytes / 2;
    int source = 0;
    float gain = .8f;
    QByteArray queue;
    bool started = false;
    qint64 playAt = 0;

    void clear();
    void accept(const QByteArray& data, qint64 now);
    QByteArray take(qint64 now);
};

struct Talker {
    QByteArray queue;
    qint64 readyAt = 0;
    bool playing = false;
    bool fadeIn = false;
    int lastSample = 0;

    void accept(const char* pcm, qint64 now);

    bool mix(std::array<float, block>& sum, qint64 now, float gain = 1.0f);
};

QSize videoLimit(int kind);
QImage readJpeg(QByteArray bytes, int kind);
QByteArray makeJpeg(const QImage& image, int kind);
quint64 channel(int id, int kind);
struct Broadcast {
    QMediaCaptureSession* session = nullptr;
    QVideoSink* sink = nullptr;
    qint64 next = 0, deadline = 0, lastSent = 0;
    screen::Encoder encoder;
    screen::LiveEncoder video;
    std::atomic_int captured{0};
    qint64 encodeNs = 0;
#ifdef Q_OS_WIN
    // Ownership and control stay on the GUI thread. The capture callback replaces
    // one outstanding image instead of queueing a succession of full GPU readbacks.
    std::unique_ptr<screen::HdrCaptureWin> native;
    std::mutex frameLock;
    QImage latest;
#endif
    struct Frame {
        QVideoFrame qt;
        QImage native;
        bool isValid() const { return !native.isNull() || qt.isValid(); }
        QImage toImage() const { return native.isNull() ? qt.toImage() : native; }
    };
    Frame currentFrame();
    void pauseSource(bool paused);
    qint64 dueNs = 0, statsSince = -1;
    quint64 audienceVersion = 0;
    int sentFrames = 0;
    bool forceKey = true, draining = false;
    std::atomic_bool wakePosted{false};
    std::atomic_bool fresh{false};
    QSize resolution;
    bool refresh = true, repeatFirst = false;
    qint64 lastEncoded = -1000;
    int failed = 0;
    bool busy = false, announced = false, rejectH264 = false;
    qint64 previewAt = 0;
    bool previewBusy = false;
};

struct Viewer {
    bool busy = false;
    std::deque<QByteArray> pending;
    int received = 0, decoded = 0;
    qint64 statsSince = -1, lastRepair = -1000;
    bool reportedH264Failure = false;
    QString codec;
    screen::VideoDecoder video;
    screen::H264Decoder h264;
};

struct Media::Impl {
    Media* q;
    QElapsedTimer clock;
    QTimer timer, screenWake;
    std::function<qint64()> videoBacklog;
    QThreadPool pool;
    quint64 generation = 0;
    bool listenOnly = false;
    bool rtc = false;
    // NetEq already handles jitter. This FIFO only bridges SDK and device callbacks.
    QHash<int, QByteArray> playout;
    bool nativeAuto = false;
    bool screenHD = false, screenConfirmed = false, screenVP8 = false, screenH264 = false,
         screenHasViewers = false;
    int profile = screen::Auto, pressure = 0;
    qint64 lastCongestion = -5000, pressureChanged = -5000;
    bool joining = false, running = false, muted = false, deaf = false, preview = false;
    QAudioSource* source = nullptr;
    QAudioSink* sink = nullptr;
    QAudioDevice callOutput;
    QHash<Cue, QSoundEffect*> cues;
    QPointer<QIODevice> microphone, speakers;
    QAudioFormat inputFormat, outputFormat;
    Resampler down, up, toFilter;
    VoiceProcessing processing;
    VoiceProcessing::Block captureBlock{};
    size_t capturedSamples = 0;
    bool suppressNoise = true;
    NoiseFilter noise;
    StreamAudio stream;
    std::unique_ptr<DesktopAudio> desktop;
    QByteArray raw, packet, pending;
    QHash<int, Talker> talkers;
    QHash<int, int> peerVolumes;
    QHash<int, qint64> speakingUntil;
    QHash<int, std::shared_ptr<Broadcast>> broadcasts;
    QHash<quint64, std::shared_ptr<Viewer>> viewers;

    explicit Impl(Media* owner);

    void mark(int id);

    void silence(int id);

    void fail(const QString& message);

    void openAudio();

    bool audioOk() const;

    void startProcessing(bool suppress);
    void processingFailed();
    void playbackReference();
    void resetMic();

    void collect();

    void mix();

    void play();

    void tick();

    std::shared_ptr<Broadcast> prepare(int kind);

    void createSession(const std::shared_ptr<Broadcast>& cast);

    void videoError(int kind);

    template <class Device> void activate(Device* device, int kind, const std::shared_ptr<Broadcast>& cast) {
        connect(
            device, &Device::errorOccurred, q,
            [this, kind, cast] {
                if (broadcasts.value(kind) == cast)
                    videoError(kind);
            },
            Qt::QueuedConnection);
        connect(
            device, &Device::activeChanged, q,
            [this, kind, cast](bool active) {
                if (!active && broadcasts.value(kind) == cast)
                    videoError(kind);
            },
            Qt::QueuedConnection);
        device->start();
    }

    void startQtScreen(const std::shared_ptr<Broadcast>& cast, QScreen* display);

    void openDisplay(const std::shared_ptr<Broadcast>& cast, QScreen* display);

    void openCamera(const std::shared_ptr<Broadcast>& cast);

    bool liveMode() const;
    bool screenReady() const;
    // Viewers or the local preview need fresh frames from the source.
    bool sourceNeeded() const;

    void refreshScreen(const std::shared_ptr<Broadcast>& cast);

    void notePressure(qint64 now);

    void pumpScreen();

    void reportScreen(const std::shared_ptr<Broadcast>& cast, qint64 now, QSize size, const QString& codec,
                      qint64 elapsed);

    void capture(int kind, const std::shared_ptr<Broadcast>& cast, qint64 now);

    void previewScreen(const std::shared_ptr<Broadcast>& cast, qint64 now);

    void decode(int id, int kind, const std::shared_ptr<Viewer>& viewer);
};
