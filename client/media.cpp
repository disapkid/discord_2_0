#include "media.hpp"
#include "desktop_audio.hpp"
#include "noise_filter.hpp"
#include "screen_encoder.hpp"
#include "vp8.hpp"
#include "screen_h264.hpp"
#ifdef Q_OS_WIN
#include "hdr_capture_win.hpp"
#include "screen_nvenc_win.hpp"
#include <limits>
#include <mutex>
#include <QScreen>
#endif
#include <deque>
#include <atomic>

#include <QApplication>
#include <QAudioDevice>
#include <QAudioSink>
#include <QAudioSource>
#include <QBuffer>
#include <QCamera>
#include <QCameraDevice>
#include <QDialog>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QHash>
#include <QImageReader>
#include <QLabel>
#include <QListWidget>
#include <QMediaCaptureSession>
#include <QMediaDevices>
#include <QPointer>
#include <QPushButton>
#include <QScreenCapture>
#include <QThreadPool>
#include <QTimer>
#include <QComboBox>
#include <QFormLayout>
#include <QSettings>
#include <QSlider>
#include <QCheckBox>
#include <QVBoxLayout>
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

namespace {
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
constexpr int maxPacket = screen::packetLimit;
constexpr int cameraKind = 1, screenKind = 2;

QAudioFormat audioFormat(const QAudioDevice& device) {
    // Prefer the hardware clock. Some USB devices expose a range of rates
    // through the driver but can open only their currently selected rate.
    const auto native = device.preferredFormat();
    if (native.isValid() && native.channelCount() <= 2)
        return native;
    QAudioFormat f;
    f.setChannelCount(1);
    f.setSampleFormat(QAudioFormat::Int16);
    for (int hz : {rate, 48000, 44100}) {
        f.setSampleRate(hz);
        if (device.isFormatSupported(f))
            return f;
    }
    return native;
}

// Native Qt devices may use stereo float or integer samples. Only the wire
// format is fixed. Keep fractional progress across reads, including at 44.1 kHz.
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

void appendComponent(QByteArray& out, const QAudioFormat& format, float x) {
    auto append = [&](auto value) { out.append(reinterpret_cast<const char*>(&value), sizeof(value)); };
    x = std::clamp(x, -1.0f, 1.0f);
    switch (format.sampleFormat()) {
    case QAudioFormat::UInt8:
        append(quint8(128 + x * 127));
        break;
    case QAudioFormat::Int16:
        append(qint16(x * 32767));
        break;
    case QAudioFormat::Int32:
        append(qint32(x * 2147483647.0));
        break;
    case QAudioFormat::Float:
        append(x);
        break;
    default:
        break;
    }
}

void appendSample(QByteArray& out, const QAudioFormat& format, float x) {
    for (int i = 0; i < format.channelCount(); ++i)
        appendComponent(out, format, x);
}

// The watched stream has its own short jitter buffer. It must not be fed to
// speech detection or the microphone filter, even if the host also speaks.
struct StreamAudio {
    static constexpr int half = DesktopAudio::pcmBytes / 2;
    int source = 0;
    float gain = .8f;
    QByteArray queue;
    bool started = false;
    qint64 playAt = 0;

    void clear() {
        started = false;
        queue.clear();
    }
    void accept(const QByteArray& data, qint64 now) {
        if (!source || gain == 0 || data.size() != DesktopAudio::pcmBytes + 8 ||
            qFromLittleEndian<qint32>(data.constData()) != source ||
            QByteArrayView(data).sliced(4, 4) != "KSA1")
            return;
        if (queue.isEmpty())
            playAt = now + 40;
        if (queue.size() >= 10 * half)
            queue = queue.right(4 * half);
        queue.append(data.constData() + 8, DesktopAudio::pcmBytes);
    }
    QByteArray take(qint64 now) {
        if (queue.size() < half || (!started && now < playAt && queue.size() < 6 * half))
            return {};
        auto block = queue.left(half);
        queue.remove(0, half);
        started = !queue.isEmpty();
        return block;
    }
};

struct Talker {
    QByteArray queue;
    qint64 readyAt = 0;
    bool playing = false;

    void accept(const char* pcm, qint64 now) {
        if (queue.isEmpty())
            readyAt = now + 40;
        // Never replay seconds of delayed speech after a network stall.
        if (queue.size() >= 7 * packetSize)
            queue = queue.right(2 * packetSize);
        queue.append(pcm, packetSize);
    }

    bool mix(std::array<int, block>& sum, qint64 now) {
        if (queue.isEmpty() || (!playing && now < readyAt && queue.size() < 3 * packetSize))
            return false;
        qint64 power = 0;
        for (int i = 0; i < block; ++i) {
            int value = qFromLittleEndian<qint16>(queue.constData() + 2 * i);
            power += value * value;
            sum[i] += value;
        }
        queue.remove(0, block * 2);
        playing = !queue.isEmpty();
        return power > block * 600 * 600;
    }
};

QSize videoLimit(int kind) {
    return kind == cameraKind ? QSize(640, 480) : QSize(1920, 1080);
}

QImage readJpeg(QByteArray bytes, int kind) {
    if (bytes.size() < 4 || quint8(bytes[0]) != 0xff || quint8(bytes[1]) != 0xd8)
        return {};
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer, "JPEG");
    reader.setAutoDetectImageFormat(false);
    const QSize size = reader.size(), limit = videoLimit(kind);
    if (size.isEmpty() || size.width() > limit.width() || size.height() > limit.height())
        return {};
    return reader.read();
}

QByteArray makeJpeg(const QImage& image, int kind) {
    return screen::jpeg(image, kind, kind == cameraKind ? 66 : 91);
}

QComboBox* profilePicker(int selected) {
    auto combo = new QComboBox;
    for (const auto& option : screen::presets)
        combo->addItem(QString::fromUtf8(option.name));
    combo->setCurrentIndex(screen::validProfile(selected));
    return combo;
}

struct Broadcast {
    QPointer<QDialog> picker;
    QMediaCaptureSession* session = nullptr;
    QVideoSink* sink = nullptr;
    qint64 next = 0, deadline = 0, lastSent = 0;
    screen::Encoder encoder;
    screen::VideoEncoder video;
    std::atomic_int captured{0};
    qint64 encodeNs = 0;
#ifdef Q_OS_WIN
    // Ownership and control stay on the GUI thread. The capture callback replaces
    // one outstanding image instead of queueing a succession of full GPU readbacks.
    std::unique_ptr<screen::HdrCaptureWin> native;
    std::mutex frameLock;
    QImage latest;
    // The encoder and retry state belong exclusively to the serial encoder worker.
    std::unique_ptr<screen::NvEncoder> nvenc;
    qint64 nvRetryAt = 0;
    bool nvWorked = false;
#endif
    struct Frame {
        QVideoFrame qt;
        QImage native;
        bool isValid() const { return !native.isNull() || qt.isValid(); }
        QImage toImage() const { return native.isNull() ? qt.toImage() : native; }
    };
    Frame currentFrame() {
#ifdef Q_OS_WIN
        if (native) {
            std::lock_guard<std::mutex> lock(frameLock);
            return {{}, latest};
        }
#endif
        return {sink->videoFrame(), {}};
    }
    void pauseSource(bool paused) {
#ifdef Q_OS_WIN
        if (native) {
            native->setPaused(paused);
            if (paused) {
                std::lock_guard<std::mutex> lock(frameLock);
                latest = {};
            }
        }
#else
        Q_UNUSED(paused)
#endif
    }
    QByteArray encodeLive(const QImage& image, qint64 now, int load, bool key, bool allowH264) {
#ifdef Q_OS_WIN
        if (allowH264 && now >= nvRetryAt) {
            if (!nvenc)
                nvenc = std::make_unique<screen::NvEncoder>();
            auto packet = nvenc->encode(image, now, load, key);
            if (!packet.isEmpty()) {
                nvWorked = true;
                return packet;
            }
            // A mode change can invalidate a working D3D device. Give it time to recover
            // on VP8, but avoid repeatedly probing an unsupported driver.
            nvRetryAt = nvWorked ? now + 5000 : std::numeric_limits<qint64>::max();
            key = true;
        }
        nvenc.reset();
#else
        Q_UNUSED(allowH264)
#endif
        return video.encode(image, now, load, key);
    }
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

quint64 channel(int id, int kind) {
    return (quint64(id) << 8) | quint64(kind);
}
} // namespace

struct Media::Impl {
    Media* q;
    QElapsedTimer clock;
    QTimer timer, screenWake;
    std::function<qint64()> videoBacklog;
    QThreadPool pool;
    quint64 generation = 0;
    bool listenOnly = false;
    bool nativeAuto = false;
    bool screenHD = false, screenConfirmed = false, screenVP8 = false, screenH264 = false,
         screenHasViewers = false;
    int profile = screen::Auto, pressure = 0;
    qint64 lastCongestion = -5000, pressureChanged = -5000;
    bool joining = false, running = false, muted = false, deaf = false;
    QAudioSource* source = nullptr;
    QAudioSink* sink = nullptr;
    QPointer<QIODevice> microphone, speakers;
    QAudioFormat inputFormat, outputFormat;
    Resampler down, up, toFilter;
    NoiseFilter noise;
    StreamAudio stream;
    std::unique_ptr<DesktopAudio> desktop;
    QByteArray raw, packet, pending;
    QHash<int, Talker> talkers;
    QHash<int, qint64> speakingUntil;
    QHash<int, std::shared_ptr<Broadcast>> broadcasts;
    QHash<quint64, std::shared_ptr<Viewer>> viewers;

    explicit Impl(Media* owner) : q(owner) {
        // Screen encoding must not wait behind several simultaneous viewer decodes.
        pool.setMaxThreadCount(5);
        screenWake.setTimerType(Qt::PreciseTimer);
        screenWake.setSingleShot(true);
        connect(&screenWake, &QTimer::timeout, q, [this] { pumpScreen(); });
        clock.start();
        timer.setTimerType(Qt::PreciseTimer);
        timer.setInterval(10);
        connect(&timer, &QTimer::timeout, q, [this] { tick(); });
    }

    void mark(int id) {
        bool fresh = !speakingUntil.contains(id);
        speakingUntil[id] = clock.elapsed() + 200;
        if (fresh)
            emit q->speaking(id, true);
    }

    void silence(int id) {
        if (speakingUntil.remove(id))
            emit q->speaking(id, false);
    }

    void fail(const QString& message) {
        q->stop();
        emit q->error(message);
    }

    void openAudio() {
        const auto mic = listenOnly ? QAudioDevice{}
                                    : preferred("devices/mic", QMediaDevices::audioInputs(),
                                                QMediaDevices::defaultAudioInput());
        const auto output =
            preferred("devices/speakers", QMediaDevices::audioOutputs(), QMediaDevices::defaultAudioOutput());
        if ((!listenOnly && mic.isNull()) || output.isNull()) {
            fail("Проверьте аудиоустройства. В настройках можно выбрать вход без микрофона.");
            return;
        }
        if (!listenOnly)
            inputFormat = audioFormat(mic);
        outputFormat = audioFormat(output);
        if ((!listenOnly && !inputFormat.isValid()) || !outputFormat.isValid()) {
            fail("Устройства не поддерживают передачу звука.");
            return;
        }
        if (!noise.enable(!listenOnly && QSettings().value("devices/noise", true).toBool()))
            emit q->error("Не удалось включить шумоподавление.");
        if (!listenOnly)
            source = new QAudioSource(mic, inputFormat, q);
        sink = new QAudioSink(output, outputFormat, q);
        if (source)
            source->setBufferSize(inputFormat.bytesForDuration(60000));
        sink->setBufferSize(outputFormat.bytesForDuration(60000));
        if (source)
            microphone = source->start();
        sink->setVolume(qBound(0, QSettings().value("devices/volume", 100).toInt(), 100) / 100.f);
        speakers = sink->start();
        if (!audioOk()) {
            fail("Не удалось открыть аудиоустройства. Проверьте доступ к микрофону.");
            return;
        }
        joining = false;
        running = true;
        timer.start();
        emit q->started();
    }

    bool audioOk() const {
        return speakers &&
               (listenOnly || (microphone && source && source->state() != QtAudio::StoppedState)) &&
               sink->state() != QtAudio::StoppedState;
    }

    void resetMic() {
        raw.clear();
        packet.clear();
        down = toFilter = {};
        noise.reset();
        if (microphone)
            microphone->readAll();
        silence(0);
    }

    void collect() {
        const auto bytes = microphone->readAll();
        if (muted || deaf)
            return;
        raw.append(bytes);
        const int stride = inputFormat.bytesPerFrame();
        int at = 0;
        for (; at + stride <= raw.size(); at += stride) {
            float value = 0;
            for (int c = 0; c < inputFormat.channelCount(); ++c)
                value += inputFormat.normalizedSampleValue(raw.constData() + at +
                                                           c * inputFormat.bytesPerSample());
            value /= inputFormat.channelCount();
            if (!std::isfinite(value))
                value = 0;
            auto transmit = [this](float sample) {
                const auto pcm = qToLittleEndian(qint16(std::clamp(sample, -1.0f, 1.0f) * 32767));
                packet.append(reinterpret_cast<const char*>(&pcm), 2);
                if (packet.size() != packetSize)
                    return;
                qint64 power = 0;
                for (int i = 0; i < packetSize; i += 2) {
                    int x = qFromLittleEndian<qint16>(packet.constData() + i);
                    power += x * x;
                }
                if (power > (packetSize / 2) * 600 * 600)
                    mark(0);
                emit q->audioOut(std::exchange(packet, {}));
            };
            if (noise.enabled()) {
                toFilter.push(value, inputFormat.sampleRate(), 48000, [&](float s) {
                    noise.push(s, [&](float filtered) { down.push(filtered, 48000, rate, transmit); });
                });
            } else {
                down.push(value, inputFormat.sampleRate(), rate, transmit);
            }
            if (!running || muted || deaf)
                return;
        }
        raw.remove(0, at);
    }

    void mix() {
        std::array<int, block> samples{};
        const auto now = clock.elapsed();
        QList<int> loud;
        for (auto it = talkers.begin(); it != talkers.end(); ++it)
            if (it->mix(samples, now))
                loud.append(it.key());
        for (int id : loud)
            mark(id);
        pending.reserve(outputFormat.bytesForDuration(11000));
        const auto audio = stream.take(now);
        int index = 0;
        for (int value : samples) {
            up.push(std::clamp(value / 32768.0f, -1.0f, 1.0f), rate, outputFormat.sampleRate(), [&](float x) {
                if (audio.isEmpty())
                    return appendSample(pending, outputFormat, x);
                const int at = std::min(479, index++ * 48000 / outputFormat.sampleRate());
                const auto* pair = audio.constData() + at * 4;
                const float l = stream.gain * qFromLittleEndian<qint16>(pair) / 32768.f;
                const float r = stream.gain * qFromLittleEndian<qint16>(pair + 2) / 32768.f;
                if (outputFormat.channelCount() == 1)
                    appendSample(pending, outputFormat, x + (l + r) * .5f);
                else {
                    appendComponent(pending, outputFormat, x + l);
                    appendComponent(pending, outputFormat, x + r);
                }
            });
        }
    }

    void play() {
        // Keep roughly two blocks queued, respecting short writes by native devices.
        for (int i = 0; i < 3; ++i) {
            const auto free = sink->bytesFree();
            if (free <= 0)
                break;
            if (pending.isEmpty()) {
                if (sink->bufferSize() - free >= outputFormat.bytesForDuration(20000))
                    break;
                mix();
                if (!running)
                    return;
            }
            auto n = speakers->write(pending.constData(), std::min(free, pending.size()));
            if (n < 0)
                return fail("Не удалось воспроизвести звук. Проверьте наушники.");
            if (!n)
                break;
            pending.remove(0, n);
        }
    }

    void tick() {
        if (!running)
            return;
        if (!audioOk())
            return fail("Аудиоустройство отключено. Подключите его и войдите в канал снова.");
        if (!listenOnly)
            collect();
        if (!running)
            return;
        if (desktop) {
            const auto issue = desktop->takeError();
            if (!issue.isEmpty()) {
                desktop.reset();
                emit q->shareAudioFailed(issue);
            } else if (screenReady() && !deaf) {
                auto audio = desktop->takePacket();
                if (!audio.isEmpty())
                    emit q->audioOut(audio);
            }
        }
        if (!running)
            return;
        play();
        const auto now = clock.elapsed();
        // The socket, decoder and paint counters measure different stages.
        // Keep reporting even if the decoder has stopped producing frames.
        for (const auto key : viewers.keys()) {
            if ((key & 255) != screenKind)
                continue;
            const auto v = viewers.value(key);
            if (!v || v->statsSince < 0 || now - v->statsSince < 1000)
                continue;
            const auto duration = now - v->statsSince;
            v->statsSince = now;
            const int received = qRound(1000. * std::exchange(v->received, 0) / duration);
            const int decoded = qRound(1000. * std::exchange(v->decoded, 0) / duration);
            emit q->viewerRate(int(key >> 8), received, decoded, v->codec);
        }
        for (int id : speakingUntil.keys())
            if (speakingUntil.value(id) <= now)
                silence(id);
        for (int kind : broadcasts.keys()) {
            if (kind == screenKind && liveMode()) {
                pumpScreen();
                continue;
            }
            if (auto cast = broadcasts.value(kind); cast && cast->sink && !cast->busy && now >= cast->next)
                capture(kind, cast, now);
        }
    }

    std::shared_ptr<Broadcast> prepare(int kind) {
        if (!running || broadcasts.contains(kind))
            return {};
        auto cast = std::make_shared<Broadcast>();
        broadcasts.insert(kind, cast);
        return cast;
    }

    void createSession(const std::shared_ptr<Broadcast>& cast) {
        cast->session = new QMediaCaptureSession(q);
        cast->sink = new QVideoSink(cast->session);
        cast->session->setVideoSink(cast->sink);
        // Coalesce capture notifications, never enqueue copies of full-size source frames.
        if (broadcasts.value(screenKind) == cast) {
            connect(
                cast->sink, &QVideoSink::videoFrameChanged, cast->sink,
                [this, owner = q, cast] {
                    ++cast->captured;
                    // While nobody watches, the sink keeps only its newest frame.
                    if (cast->fresh.exchange(true) || cast->wakePosted.exchange(true))
                        return;
                    QMetaObject::invokeMethod(
                        owner,
                        [this, cast] {
                            cast->wakePosted.store(false);
                            if (broadcasts.value(screenKind) == cast && liveMode())
                                pumpScreen();
                        },
                        Qt::QueuedConnection);
                },
                Qt::DirectConnection);
        }
        cast->deadline = clock.elapsed() + 10000;
    }

    void videoError(int kind) {
        q->stopVideo(kind);
#ifdef Q_OS_LINUX
        if (kind == screenKind && QGuiApplication::platformName().startsWith("wayland")) {
            emit q->error("Показ экрана отменён или недоступен. Проверьте PipeWire и портал ScreenCast для "
                          "вашей среды.");
            return;
        }
#endif
        emit q->error(kind == cameraKind ? "Камера недоступна. Проверьте подключение и разрешение на съёмку."
                                         : "Не удалось показать экран. Проверьте разрешение на запись экрана "
                                           "или выберите другое окно.");
    }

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

    void startQtScreen(const std::shared_ptr<Broadcast>& cast, QScreen* display) {
        if (!display || !QGuiApplication::screens().contains(display))
            return videoError(screenKind);
        auto device = new QScreenCapture(cast->session);
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
        device->setMaximumFrameRate(60.0);
#endif
        device->setScreen(display);
        cast->session->setScreenCapture(device);
        activate(device, screenKind, cast);
    }

    void openDisplay(const std::shared_ptr<Broadcast>& cast, QScreen* display) {
#ifdef Q_OS_WIN
        // A stopped or unplugged monitor must never be replaced with a different display.
        nativeAuto = true;
        const QPointer<QScreen> selected(display);
        connect(display, &QObject::destroyed, cast->session, [this, cast] {
            if (broadcasts.value(screenKind) == cast)
                videoError(screenKind);
        });
        cast->native = std::make_unique<screen::HdrCaptureWin>();
        cast->native->start(
            display,
            [this, cast](QImage frame) {
                {
                    std::lock_guard<std::mutex> lock(cast->frameLock);
                    cast->latest = std::move(frame);
                }
                ++cast->captured;
                if (cast->fresh.exchange(true) || cast->wakePosted.exchange(true))
                    return;
                QMetaObject::invokeMethod(
                    q,
                    [this, cast] {
                        cast->wakePosted.store(false);
                        if (broadcasts.value(screenKind) == cast && cast->native && liveMode())
                            pumpScreen();
                    },
                    Qt::QueuedConnection);
            },
            [this, cast, selected](QString message) {
                QMetaObject::invokeMethod(
                    q,
                    [this, cast, selected, message] {
                        if (broadcasts.value(screenKind) != cast || !cast->native)
                            return;
                        cast->native->stop();
                        cast->native.reset();
                        cast->latest = {};
                        ++cast->audienceVersion;
                        cast->refresh = cast->forceKey = true;
                        cast->deadline = clock.elapsed() + 10000;
                        cast->dueNs = cast->next = 0;
                        if (!selected || !QGuiApplication::screens().contains(selected.data()))
                            return videoError(screenKind);
                        startQtScreen(cast, selected);
                        emit q->error(message + " Используется резервный захват Qt.");
                    },
                    Qt::QueuedConnection);
            });
#else
        startQtScreen(cast, display);
#endif
    }

    void openCamera(const std::shared_ptr<Broadcast>& cast) {
        const auto device =
            preferred("devices/camera", QMediaDevices::videoInputs(), QMediaDevices::defaultVideoInput());
        if (device.isNull())
            return videoError(cameraKind);
        createSession(cast);
        auto camera = new QCamera(device, cast->session);
        QCameraFormat choice;
        int best = 1000000;
        for (const auto& format : device.videoFormats()) {
            const auto size = format.resolution();
            const auto score = std::abs(size.width() - 640) + std::abs(size.height() - 480);
            if (score < best && format.maxFrameRate() >= 18) {
                choice = format;
                best = score;
            }
        }
        if (!choice.isNull())
            camera->setCameraFormat(choice);
        cast->session->setCamera(camera);
        activate(camera, cameraKind, cast);
    }

    bool liveMode() const {
        return (profile == screen::FullHD60 || (nativeAuto && profile == screen::Auto)) && screenHD &&
               screenVP8;
    }
    bool screenReady() const { return screenConfirmed && screenHasViewers; }

    void refreshScreen(const std::shared_ptr<Broadcast>& cast) {
        if (!running || !screenReady() || !cast->sink || cast->busy)
            return;
        if (liveMode())
            pumpScreen();
        else
            capture(screenKind, cast, clock.elapsed());
    }

    void notePressure(qint64 now) {
        if (now - pressureChanged >= 350) {
            pressure = std::min(2, pressure + 1);
            pressureChanged = now;
        }
        lastCongestion = now;
    }

    void pumpScreen() {
        const auto cast = broadcasts.value(screenKind);
        if (!running || !liveMode() || !cast || !cast->sink || cast->busy)
            return;
        const auto now = clock.elapsed();
        if (cast->announced && !screenReady())
            return;
        if (!cast->refresh && !cast->fresh.load() && now - cast->lastSent < 1000)
            return;
        const auto ns = clock.nsecsElapsed();
        // Keep a fractional 60 Hz clock, independent of the 10 ms audio timer.
        // After a stall, resume at the latest frame instead of sending a burst.
        const qint64 remaining = cast->dueNs - ns;
        if (remaining > 450000) {
            if (!screenWake.isActive())
                screenWake.start(int((remaining + 550000) / 1000000));
            return;
        }
        // Pause before encoding so the codec reference stays in sync on a slow uplink.
        // Leave headroom for the camera, which uses the same socket.
        if (cast->announced && videoBacklog && videoBacklog() >= (cast->draining ? 64 : 160) * 1024) {
            cast->draining = true;
            notePressure(now);
            return;
        }
        cast->draining = false;
        cast->fresh.store(false);
        const auto frame = cast->currentFrame();
        if (!frame.isValid()) {
            if (now >= cast->deadline)
                videoError(screenKind);
            return;
        }
        if (!cast->announced) {
            cast->announced = true;
            cast->pauseSource(true);
            emit q->videoState(screenKind, true);
            return;
        }
        if (pressure && now - lastCongestion > 2500) {
            --pressure;
            lastCongestion = now;
        }
        constexpr qint64 interval = 1000000000 / 60;
        if (cast->dueNs == 0 || ns - cast->dueNs >= interval)
            cast->dueNs = ns;
        cast->dueNs += interval;
        cast->busy = true;
        const bool key = cast->refresh || cast->forceKey || now - cast->lastSent >= 1000;
        cast->refresh = cast->forceKey = false;
        pool.start([this, cast, frame, now, key, load = pressure, version = cast->audienceVersion,
                    h264 = screenH264 && !cast->rejectH264] {
            QElapsedTimer latency;
            latency.start();
            auto packet = cast->encodeLive(frame.toImage(), now, load, key, h264);
            const auto elapsed = latency.nsecsElapsed();
            QMetaObject::invokeMethod(
                q,
                [this, cast, packet = std::move(packet), now, version, elapsed] {
                    if (broadcasts.value(screenKind) != cast)
                        return;
                    cast->busy = false;
                    if (version != cast->audienceVersion || !liveMode() || !screenReady()) {
                        cast->refresh = cast->forceKey = true;
                        refreshScreen(cast);
                        return;
                    }
                    if (packet.isEmpty()) {
                        cast->forceKey = true;
                        cast->refresh = true;
                        if (++cast->failed >= 5) {
                            nativeAuto = false;
                            profile = screen::Auto;
                            cast->next = 0;
                            emit q->error("Кодирование VP8 недоступно. Включён режим «Авто».");
                        }
                        return;
                    }
                    cast->failed = 0;
                    cast->deadline = now + 10000;
                    cast->lastSent = now;
                    reportScreen(cast, now, QSize(1920, 1080),
                                 screen::isH264(packet) ? "H.264 · NVENC" : "VP8", elapsed);
                    if (broadcasts.value(screenKind) == cast && version == cast->audienceVersion &&
                        screenReady())
                        emit q->videoOut(packet);
                    pumpScreen();
                },
                Qt::QueuedConnection);
        });
    }

    void reportScreen(const std::shared_ptr<Broadcast>& cast, qint64 now, QSize size, const QString& codec,
                      qint64 elapsed) {
        if (cast->resolution != size) {
            cast->resolution = size;
            emit q->screenSize(size);
        }
        if (cast->statsSince < 0) {
            cast->statsSince = now;
            cast->captured.store(0);
            cast->encodeNs = 0;
            return;
        }
        cast->encodeNs += elapsed;
        ++cast->sentFrames;
        if (now - cast->statsSince >= 1000) {
            const int fps = qRound(1000.0 * cast->sentFrames / (now - cast->statsSince));
            const int sourceFps = qRound(1000.0 * cast->captured.exchange(0) / (now - cast->statsSince));
            const int encodeMs = qRound(cast->encodeNs / (1000000.0 * cast->sentFrames));
            const bool congested = lastCongestion >= cast->statsSince;
            cast->sentFrames = 0;
            cast->encodeNs = 0;
            cast->statsSince = now;
            emit q->screenRate(size, fps, codec, sourceFps, encodeMs, congested);
        }
    }

    void capture(int kind, const std::shared_ptr<Broadcast>& cast, qint64 now) {
        if (cast->busy || (kind == screenKind && cast->announced && !screenReady()))
            return;
        const auto frame = cast->currentFrame();
        if (!frame.isValid()) {
            if (now >= cast->deadline)
                videoError(kind);
            return;
        }
        if (kind == screenKind) {
            // A valid source must be discoverable before anyone can subscribe.
            if (!cast->announced) {
                cast->announced = true;
                cast->pauseSource(true);
                emit q->videoState(kind, true);
                return;
            }
            if (pressure && now - lastCongestion > 2500) {
                --pressure;
                lastCongestion = now;
            }
            // Some portals emit frames only when content changes. Recheck a
            // paused stream occasionally so it can return to full detail.
            if (!cast->fresh.exchange(false) && !cast->refresh && now - cast->lastEncoded < 300)
                return;
        }
        cast->lastEncoded = now;
        cast->busy = true;
        // A single worker owns this source's encoder. Never enqueue stale frames.
        const auto version = cast->audienceVersion;
        pool.start([this, kind, cast, frame, now, version, preset = profile, hd = screenHD, load = pressure] {
            QElapsedTimer latency;
            latency.start();
            auto image = frame.toImage();
            screen::Result encoded;
            if (kind == screenKind) {
                encoded = cast->encoder.encode(std::move(image), now, preset, hd, load);
            } else {
                const auto limit = videoLimit(kind);
                if (image.width() > limit.width() || image.height() > limit.height())
                    image = image.scaled(limit, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                encoded.packet = makeJpeg(image, kind);
                encoded.interval = std::max(56, int((encoded.packet.size() + 319) / 320));
            }
            QMetaObject::invokeMethod(
                q,
                [this, kind, cast, image, encoded, now, hd, preset, version,
                 elapsed = latency.nsecsElapsed()] {
                    if (broadcasts.value(kind) != cast)
                        return;
                    cast->busy = false;
                    if (kind == screenKind && (version != cast->audienceVersion || !screenReady() ||
                                               screenHD != hd || preset != profile || liveMode())) {
                        cast->refresh = true;
                        cast->next = 0;
                        refreshScreen(cast);
                        return;
                    }
                    if (encoded.packet.isEmpty()) {
                        // A single invalid frame can occur when a captured window resizes.
                        cast->next = now + 50;
                        if (++cast->failed >= 10)
                            videoError(kind);
                        return;
                    }
                    cast->failed = 0;
                    cast->deadline = now + 10000;
                    if (now - cast->next >= timer.interval())
                        cast->next = now;
                    cast->next += encoded.interval;
                    if (kind == cameraKind && !cast->announced) {
                        cast->announced = true;
                        emit q->videoState(kind, true);
                    }
                    if (broadcasts.value(kind) != cast)
                        return;
                    if (kind == screenKind) {
                        const int repeatDelay = cast->repeatFirst ? 280 : 1500;
                        if (encoded.duplicate && !cast->refresh && now - cast->lastSent < repeatDelay)
                            return;
                        // One early refresh covers a viewer whose /video handshake
                        // or voice state arrived after the first screen packet.
                        cast->repeatFirst = cast->refresh;
                        cast->refresh = false;
                        cast->lastSent = now;
                        reportScreen(cast, now, encoded.resolution, "JPEG", elapsed);
                    } else {
                        emit q->frame(0, kind, image);
                    }
                    if (broadcasts.value(kind) == cast &&
                        (kind != screenKind || (version == cast->audienceVersion && screenReady())))
                        emit q->videoOut(encoded.packet);
                },
                Qt::QueuedConnection);
        });
    }

    void decode(int id, int kind, const std::shared_ptr<Viewer>& viewer) {
        viewer->busy = true;
        auto packet = std::move(viewer->pending.front());
        viewer->pending.pop_front();
        pool.start([this, id, kind, viewer, bytes = std::move(packet)] {
            QImage image;
            if (kind == screenKind && screen::isH264(bytes)) {
                viewer->video.reset();
                image = viewer->h264.decode(bytes);
            } else if (kind == screenKind && screen::isVp8(bytes)) {
                viewer->h264.reset();
                image = viewer->video.decode(bytes);
            } else {
                viewer->h264.reset();
                viewer->video.reset();
                image = readJpeg(bytes.mid(1), kind);
            }
            QMetaObject::invokeMethod(
                q,
                [this, id, kind, viewer, image, predicted = screen::isPredictedVideo(bytes),
                 h264Key = screen::isH264(bytes) && screen::isKeyframe(bytes)] {
                    if (viewers.value(channel(id, kind)) != viewer)
                        return;
                    viewer->busy = false;
                    if (!viewer->pending.empty())
                        decode(id, kind, viewer);
                    if (!image.isNull()) {
                        ++viewer->decoded;
                        emit q->frame(id, kind, image);
                    } else if (kind == screenKind && predicted) {
                        // A delta after a gap is unusable until the next keyframe. Ask
                        // for one now, rather than waiting up to a full GOP.
                        const auto now = clock.elapsed();
                        if ((h264Key && !viewer->reportedH264Failure) || now - viewer->lastRepair >= 550) {
                            viewer->reportedH264Failure |= h264Key;
                            viewer->lastRepair = now;
                            emit q->needKeyframe(id, h264Key);
                        }
                    }
                },
                Qt::QueuedConnection);
        });
    }
};

Media::Media(QObject* parent) : QObject(parent), d(std::make_unique<Impl>(this)) {}

Media::~Media() {
    blockSignals(true);
    stop();
    d->pool.waitForDone();
}

void Media::start() {
    if (d->joining || d->running)
        return;
    d->joining = true;
    d->listenOnly = QSettings().value("devices/listenOnly", false).toBool();
    if (d->listenOnly) {
        d->openAudio();
        return;
    }
#ifdef Q_OS_MACOS
    const auto generation = d->generation;
    QMicrophonePermission permission;
    if (qApp->checkPermission(permission) != Qt::PermissionStatus::Granted) {
        qApp->requestPermission(permission, this, [this, generation](const QPermission& result) {
            if (generation != d->generation)
                return;
            if (result.status() == Qt::PermissionStatus::Granted)
                d->openAudio();
            else
                d->fail("Разрешите доступ к микрофону в настройках конфиденциальности macOS.");
        });
        return;
    }
#endif
    d->openAudio();
}

void Media::stop() {
    const bool notify = d->running || d->joining;
    d->running = d->joining = false;
    ++d->generation;
    d->timer.stop();
    d->screenWake.stop();
    stopVideo(cameraKind);
    stopVideo(screenKind);
    d->viewers.clear();
    d->desktop.reset();
    d->stream.clear();
    d->stream.source = 0;
    d->pool.clear();
    if (auto mic = std::exchange(d->source, nullptr)) {
        mic->stop();
        mic->deleteLater();
    }
    if (auto out = std::exchange(d->sink, nullptr)) {
        out->reset();
        out->deleteLater();
    }
    d->microphone = d->speakers = nullptr;
    d->resetMic();
    d->up = {};
    d->pending.clear();
    d->muted = d->deaf = false;
    d->screenH264 = d->screenVP8 = d->screenHD = d->screenConfirmed = d->screenHasViewers = false;
    d->talkers.clear();
    for (int id : d->speakingUntil.keys())
        d->silence(id);
    if (notify)
        emit stopped();
}

void Media::setMuted(bool muted) {
    if (muted == d->muted)
        return;
    d->muted = muted;
    d->resetMic();
}

void Media::setDeaf(bool deaf) {
    if (deaf == d->deaf)
        return;
    d->deaf = deaf;
    d->stream.clear();
    if (deaf)
        d->desktop.reset();
    d->resetMic();
    d->talkers.clear();
    d->pending.clear();
    d->up = {};
    for (int id : d->speakingUntil.keys())
        d->silence(id);
}

void Media::receiveAudio(const QByteArray& data) {
    if (!d->running || d->deaf)
        return;
    if (data.size() != packetSize + 4)
        return d->stream.accept(data, d->clock.elapsed());
    const int id = qFromLittleEndian<qint32>(data.constData());
    if (id > 0 && (d->talkers.size() < 16 || d->talkers.contains(id)))
        d->talkers[id].accept(data.constData() + 4, d->clock.elapsed());
}

void Media::shareAudio(bool on) {
    if (!on || !d->running || !d->screenReady() || d->deaf) {
        d->desktop.reset();
    } else if (!d->desktop) {
        d->desktop = std::make_unique<DesktopAudio>();
        d->desktop->start();
    }
}
void Media::setStreamSource(int id) {
    if (d->stream.source == id)
        return;
    d->stream.clear();
    d->stream.source = id;
}
void Media::setStreamVolume(int percent) {
    d->stream.gain = std::clamp(percent, 0, 100) / 100.f;
    if (!d->stream.gain)
        d->stream.clear();
}

void Media::receiveVideo(const QByteArray& data) {
    if (!d->running || data.size() < 7 || data.size() > maxPacket + 4)
        return;
    const int id = qFromLittleEndian<qint32>(data.constData());
    const int kind = data.at(4);
    if (id <= 0 || (kind != cameraKind && kind != screenKind))
        return;
    const quint64 key = channel(id, kind);
    if (d->viewers.size() >= 32 && !d->viewers.contains(key))
        return;
    auto& viewer = d->viewers[key];
    if (!viewer)
        viewer = std::make_shared<Viewer>();
    const auto packet = data.mid(4);
    if (kind == screenKind) {
        if (viewer->statsSince < 0)
            viewer->statsSince = d->clock.elapsed();
        ++viewer->received;
        viewer->codec = screen::isH264(packet) ? "H.264" : screen::isVp8(packet) ? "VP8" : "JPEG";
    }
    if (kind == screenKind && screen::isPredictedVideo(packet)) {
        // Preserve prediction order. After a gap, decode only from a new keyframe.
        if (screen::isKeyframe(packet) || viewer->pending.size() >= 8)
            viewer->pending.clear();
    } else {
        viewer->pending.clear();
    }
    viewer->pending.push_back(packet);
    if (!viewer->busy)
        d->decode(id, kind, viewer);
}

void Media::removePeer(int id, int kind) {
    if (kind) {
        d->viewers.remove(channel(id, kind));
        return;
    }
    d->viewers.remove(channel(id, cameraKind));
    d->viewers.remove(channel(id, screenKind));
    d->talkers.remove(id);
    d->silence(id);
}

void Media::startCamera() {
    auto cast = d->prepare(cameraKind);
    if (!cast)
        return;
#ifdef Q_OS_MACOS
    QCameraPermission permission;
    if (qApp->checkPermission(permission) != Qt::PermissionStatus::Granted) {
        qApp->requestPermission(permission, this, [this, cast](const QPermission& result) {
            if (d->broadcasts.value(cameraKind) != cast)
                return;
            if (result.status() == Qt::PermissionStatus::Granted)
                d->openCamera(cast);
            else
                d->videoError(cameraKind);
        });
        return;
    }
#endif
    d->openCamera(cast);
}

void Media::setScreenPeers(bool hd, bool confirmed, bool newViewer, bool vp8, bool hasViewers, bool h264) {
    auto cast = d->broadcasts.value(screenKind);
    confirmed = confirmed && cast && cast->announced;
    const bool refresh = hd != d->screenHD || vp8 != d->screenVP8 || h264 != d->screenH264 || newViewer ||
                         confirmed != d->screenConfirmed || hasViewers != d->screenHasViewers;
    d->screenVP8 = vp8;
    d->screenH264 = h264;
    d->screenHD = hd;
    d->screenConfirmed = confirmed;
    d->screenHasViewers = hasViewers;
    if (!cast || !refresh)
        return;
    // A viewer can leave and rejoin while the worker is encoding a frame.
    // Invalidate that result even if the new audience has identical capabilities.
    ++cast->audienceVersion;
    d->screenWake.stop();
    cast->forceKey = cast->refresh = true;
    cast->dueNs = cast->next = 0;
    cast->draining = false;
    if (cast->announced)
        cast->pauseSource(!d->screenReady());
    if (!d->screenReady()) {
        d->desktop.reset();
        cast->statsSince = -1;
        cast->sentFrames = 0;
        cast->resolution = {};
        return;
    }
    cast->deadline = d->clock.elapsed() + 10000;
    d->refreshScreen(cast);
}

void Media::repairScreen(bool h264Failed) {
    auto cast = d->broadcasts.value(screenKind);
    if (!cast || !d->screenReady() || !d->liveMode())
        return;
    if (h264Failed && !cast->rejectH264) {
        ++cast->audienceVersion;
        cast->rejectH264 = true;
    } else {
        d->notePressure(d->clock.elapsed());
    }
    cast->forceKey = cast->refresh = true;
    d->refreshScreen(cast);
}

void Media::videoCongested() {
    if (auto cast = d->broadcasts.value(screenKind)) {
        cast->forceKey = true;
        cast->sentFrames = std::max(0, cast->sentFrames - 1);
    }
    d->notePressure(d->clock.elapsed());
}

void Media::setVideoBacklog(std::function<qint64()> queuedBytes) {
    d->videoBacklog = std::move(queuedBytes);
}

void Media::clearViewers() {
    d->viewers.clear();
}

void Media::startScreen(QWidget* parent) {
    auto cast = d->prepare(screenKind);
    if (!cast)
        return;
    d->profile = screen::validProfile(QSettings().value("screen/profile", int(screen::FullHD60)).toInt());
    d->screenConfirmed = false;
    d->pressure = 0;
    d->pressureChanged = d->lastCongestion = -5000;
#ifdef Q_OS_LINUX
    // Wayland delegates source selection and consent to the desktop portal.
    // Calling setScreen() or enumerating windows here would present a second, unusable picker.
    if (QGuiApplication::platformName().startsWith("wayland")) {
        d->createSession(cast);
        cast->deadline = d->clock.elapsed() + 120000;
        auto device = new QScreenCapture(cast->session);
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
        device->setMaximumFrameRate(60.0);
#endif
        cast->session->setScreenCapture(device);
        d->activate(device, screenKind, cast);
        return;
    }
#endif
    auto dialog = new QDialog(parent);
    cast->picker = dialog;
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle("Демонстрация экрана");
    dialog->resize(480, 360);
    auto layout = new QVBoxLayout(dialog);
    layout->addWidget(new QLabel("Что показать участникам канала?"));
    auto list = new QListWidget;
    layout->addWidget(list);
    auto quality = profilePicker(d->profile);
    layout->addWidget(new QLabel("Качество трансляции"));
    layout->addWidget(quality);
    QList<QPointer<QScreen>> screens;
    for (auto screen : QGuiApplication::screens()) {
        screens.append(screen);
        list->addItem(QString("Экран %1   ·   %2   (%3 × %4)")
                          .arg(screens.size())
                          .arg(screen->name())
                          .arg(screen->size().width())
                          .arg(screen->size().height()));
    }
    QList<QCapturableWindow> windows;
    for (const auto& window : QWindowCapture::capturableWindows()) {
        if (!window.isValid() || window.description().trimmed().isEmpty())
            continue;
        windows.append(window);
        list->addItem("Окно   ·   " + window.description());
    }
    auto buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText("Показать");
    buttons->button(QDialogButtonBox::Cancel)->setText("Отмена");
    layout->addWidget(buttons);
    if (list->count())
        list->setCurrentRow(0);
    else {
        d->videoError(screenKind);
        return;
    }
    connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(list, &QListWidget::itemDoubleClicked, dialog, &QDialog::accept);
    connect(dialog, &QDialog::finished, this, [this, cast, list, screens, windows, quality](int result) {
        if (d->broadcasts.value(screenKind) != cast)
            return;
        cast->picker = nullptr;
        const int row = list->currentRow();
        if (result != QDialog::Accepted || row < 0)
            return stopVideo(screenKind);
        d->profile = quality->currentIndex();
        QSettings().setValue("screen/profile", d->profile);
        d->createSession(cast);
        if (row < screens.size()) {
            if (!screens[row])
                return d->videoError(screenKind);
            d->openDisplay(cast, screens[row]);
        } else {
            const auto window = windows.value(row - screens.size());
            if (!window.isValid())
                return d->videoError(screenKind);
            auto device = new QWindowCapture(cast->session);
            device->setWindow(window);
            cast->session->setWindowCapture(device);
            d->activate(device, screenKind, cast);
        }
    });
    dialog->open();
}

void Media::stopVideo(int kind) {
    auto cast = d->broadcasts.take(kind);
    if (!cast)
        return;
    if (kind == screenKind) {
        d->screenWake.stop();
#ifdef Q_OS_WIN
        if (cast->native) {
            cast->native->stop();
            cast->native.reset();
        }
#endif
        d->desktop.reset();
        d->screenConfirmed = false;
        d->nativeAuto = false;
    }
    if (cast->picker)
        cast->picker->reject();
    if (auto session = cast->session) {
        if (session->camera())
            session->camera()->stop();
        if (session->screenCapture())
            session->screenCapture()->stop();
        if (session->windowCapture())
            session->windowCapture()->stop();
        session->deleteLater();
    }
    emit videoState(kind, false);
}

bool Media::listeningOnly() const {
    return d->listenOnly;
}

void Media::settings(QWidget* parent) {
    QDialog dialog(parent);
    dialog.setWindowTitle("Звук и видео");
    dialog.setMinimumWidth(420);
    QFormLayout form(&dialog);
    form.setContentsMargins(22, 22, 22, 22);
    form.setSpacing(14);
    QSettings prefs;
    auto choices = [&](QString label, QString key, auto devices) {
        auto list = new QComboBox;
        list->addItem("Как в системе", QByteArray{});
        for (auto device : devices)
            list->addItem(device.description(), device.id());
        auto saved = prefs.value(key).toByteArray();
        if (!saved.isEmpty() && list->findData(saved) < 0)
            list->addItem("Устройство отключено", saved);
        list->setCurrentIndex(qMax(0, list->findData(saved)));
        form.addRow(label, list);
        return list;
    };
    auto mic = choices("Микрофон", "devices/mic", QMediaDevices::audioInputs());
    auto speakers = choices("Звук", "devices/speakers", QMediaDevices::audioOutputs());
    auto camera = choices("Камера", "devices/camera", QMediaDevices::videoInputs());
    auto volume = new QSlider(Qt::Horizontal);
    volume->setRange(0, 100);
    volume->setValue(prefs.value("devices/volume", 100).toInt());
    form.addRow("Громкость", volume);
    auto quality = profilePicker(prefs.value("screen/profile", int(screen::FullHD60)).toInt());
    form.addRow("Показ экрана", quality);
    auto guide = new QLabel("Для игр выберите Full HD. В Windows на совместимых видеокартах NVIDIA "
                            "доступно кодирование NVENC, если сервер и зрители обновлены. "
                            "Наведите курсор на частоту кадров, чтобы узнать кодек.");
    guide->setWordWrap(true);
    guide->setStyleSheet("color:#a5a7b5");
    form.addRow(guide);
    auto noise = new QCheckBox("Шумоподавление микрофона");
    noise->setObjectName("noiseSuppression");
    noise->setToolTip(
        "RNNoise обрабатывает голос на вашем компьютере. Звук демонстрации передаётся отдельно.");
    noise->setChecked(prefs.value("devices/noise", true).toBool());
    form.addRow(noise);
    auto listen = new QCheckBox("Входить без микрофона");
    listen->setChecked(prefs.value("devices/listenOnly", false).toBool());
    mic->setDisabled(listen->isChecked());
    connect(listen, &QCheckBox::toggled, mic, &QWidget::setDisabled);
    form.addRow(listen);
    if (d->running || d->joining) {
        auto hint = new QLabel(
            "Выбор устройств и режим без микрофона вступят в силу при следующем входе в разговор.");
        hint->setWordWrap(true);
        hint->setStyleSheet("color:#a5a7b5");
        form.addRow(hint);
    }
    auto buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Save)->setText("Сохранить");
    buttons->button(QDialogButtonBox::Cancel)->setText("Отмена");
    form.addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted)
        return;
    prefs.setValue("devices/mic", mic->currentData());
    prefs.setValue("devices/speakers", speakers->currentData());
    prefs.setValue("devices/camera", camera->currentData());
    prefs.setValue("devices/listenOnly", listen->isChecked());
    prefs.setValue("devices/volume", volume->value());
    prefs.setValue("devices/noise", noise->isChecked());
    if (d->running && !d->listenOnly && noise->isChecked() != d->noise.enabled()) {
        d->resetMic();
        if (!d->noise.enable(noise->isChecked()))
            emit error("Не удалось включить шумоподавление.");
    }
    d->profile = quality->currentIndex();
    prefs.setValue("screen/profile", d->profile);
    if (auto cast = d->broadcasts.value(screenKind)) {
        cast->refresh = cast->forceKey = true;
        cast->next = cast->dueNs = 0;
        cast->statsSince = -1;
        cast->sentFrames = 0;
    }
    if (d->sink)
        d->sink->setVolume(volume->value() / 100.f);
}
