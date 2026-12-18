#include "media.hpp"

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
constexpr int maxPacket = 1000000;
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

void appendSample(QByteArray& out, const QAudioFormat& format, float x) {
    auto append = [&](auto value) {
        for (int i = 0; i < format.channelCount(); ++i)
            out.append(reinterpret_cast<const char*>(&value), sizeof(value));
    };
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
    return kind == cameraKind ? QSize(640, 480) : QSize(1280, 720);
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
    QByteArray packet;
    QBuffer buffer(&packet);
    buffer.open(QIODevice::WriteOnly);
    buffer.putChar(char(kind));
    if (!image.save(&buffer, "JPEG", kind == cameraKind ? 66 : 74) || packet.size() > maxPacket)
        return {};
    return packet;
}

struct Broadcast {
    QPointer<QDialog> picker;
    QMediaCaptureSession* session = nullptr;
    QVideoSink* sink = nullptr;
    qint64 next = 0, deadline = 0, lastSent = 0;
    QByteArray lastScreen;
    bool busy = false, announced = false;
};

struct Viewer {
    bool busy = false;
    QByteArray pending;
};

quint64 channel(int id, int kind) {
    return (quint64(id) << 8) | quint64(kind);
}
} // namespace

struct Media::Impl {
    Media* q;
    QElapsedTimer clock;
    QTimer timer;
    QThreadPool pool;
    quint64 generation = 0;
    bool listenOnly = false;
    bool joining = false, running = false, muted = false, deaf = false;
    QAudioSource* source = nullptr;
    QAudioSink* sink = nullptr;
    QPointer<QIODevice> microphone, speakers;
    QAudioFormat inputFormat, outputFormat;
    Resampler down, up;
    QByteArray raw, packet, pending;
    QHash<int, Talker> talkers;
    QHash<int, qint64> speakingUntil;
    QHash<int, std::shared_ptr<Broadcast>> broadcasts;
    QHash<quint64, std::shared_ptr<Viewer>> viewers;

    explicit Impl(Media* owner) : q(owner) {
        pool.setMaxThreadCount(3);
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
        down = {};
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
            down.push(value, inputFormat.sampleRate(), rate, [this](float sample) {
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
            });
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
        for (int value : samples) {
            up.push(std::clamp(value / 32768.0f, -1.0f, 1.0f), rate, outputFormat.sampleRate(),
                    [this](float x) { appendSample(pending, outputFormat, x); });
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
        play();
        const auto now = clock.elapsed();
        for (int id : speakingUntil.keys())
            if (speakingUntil.value(id) <= now)
                silence(id);
        for (int kind : broadcasts.keys())
            if (auto cast = broadcasts.value(kind); cast && cast->sink && !cast->busy && now >= cast->next)
                capture(kind, cast, now);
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

    void capture(int kind, const std::shared_ptr<Broadcast>& cast, qint64 now) {
        const auto frame = cast->sink->videoFrame();
        if (!frame.isValid()) {
            if (now >= cast->deadline)
                videoError(kind);
            return;
        }
        cast->deadline = now + 10000;
        cast->busy = true;
        // Only one frame per source can be in flight. The next tick samples
        // the latest frame directly from the sink, skipping stale captures.
        pool.start([this, kind, cast, frame, now] {
            auto image = frame.toImage();
            const auto limit = videoLimit(kind);
            if (image.width() > limit.width() || image.height() > limit.height())
                image = image.scaled(limit, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            auto payload = makeJpeg(image, kind);
            QMetaObject::invokeMethod(
                q,
                [this, kind, cast, image, payload, now] {
                    if (broadcasts.value(kind) != cast)
                        return;
                    if (payload.isEmpty())
                        return videoError(kind);
                    cast->busy = false;
                    // Large or noisy images reduce FPS instead of flooding the socket.
                    const qint64 minimumMs = kind == cameraKind ? 56 : 50;
                    const qint64 bytesPerMs = kind == cameraKind ? 320 : 640;
                    const auto budgetMs = (payload.size() + bytesPerMs - 1) / bytesPerMs;
                    // Preserve sub-tick timing without catching up after a long pause.
                    if (now - cast->next >= timer.interval())
                        cast->next = now;
                    cast->next += std::max(minimumMs, budgetMs);
                    // Refresh a static desktop for late joiners without streaming
                    // identical screenshots at the full motion frame rate.
                    if (kind == screenKind) {
                        if (now - cast->lastSent < 500 && payload == cast->lastScreen)
                            return;
                        cast->lastSent = now;
                        cast->lastScreen = payload;
                    }
                    if (!cast->announced) {
                        cast->announced = true;
                        emit q->videoState(kind, true);
                    }
                    if (broadcasts.value(kind) != cast)
                        return;
                    emit q->frame(0, kind, image);
                    if (broadcasts.value(kind) == cast)
                        emit q->videoOut(payload);
                },
                Qt::QueuedConnection);
        });
    }

    void decode(int id, int kind, const std::shared_ptr<Viewer>& viewer) {
        viewer->busy = true;
        pool.start([this, id, kind, viewer, bytes = std::exchange(viewer->pending, {})] {
            const auto image = readJpeg(bytes, kind);
            QMetaObject::invokeMethod(
                q,
                [this, id, kind, viewer, image] {
                    if (viewers.value(channel(id, kind)) != viewer)
                        return;
                    viewer->busy = false;
                    if (!viewer->pending.isEmpty())
                        decode(id, kind, viewer);
                    if (!image.isNull())
                        emit q->frame(id, kind, image);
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
    stopVideo(cameraKind);
    stopVideo(screenKind);
    d->viewers.clear();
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
    d->resetMic();
    d->talkers.clear();
    d->pending.clear();
    d->up = {};
    for (int id : d->speakingUntil.keys())
        d->silence(id);
}

void Media::receiveAudio(const QByteArray& data) {
    if (!d->running || d->deaf || data.size() != packetSize + 4)
        return;
    const int id = qFromLittleEndian<qint32>(data.constData());
    if (id > 0)
        d->talkers[id].accept(data.constData() + 4, d->clock.elapsed());
}

void Media::receiveVideo(const QByteArray& data) {
    if (!d->running || data.size() < 7 || data.size() > maxPacket + 4)
        return;
    const int id = qFromLittleEndian<qint32>(data.constData());
    const int kind = data.at(4);
    if (id <= 0 || (kind != cameraKind && kind != screenKind))
        return;
    const quint64 key = channel(id, kind);
    auto& viewer = d->viewers[key];
    if (!viewer)
        viewer = std::make_shared<Viewer>();
    viewer->pending = data.mid(5);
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

void Media::startScreen(QWidget* parent) {
    auto cast = d->prepare(screenKind);
    if (!cast)
        return;
#ifdef Q_OS_LINUX
    // Wayland delegates source selection and consent to the desktop portal.
    // Calling setScreen() or enumerating windows here would present a second, unusable picker.
    if (QGuiApplication::platformName().startsWith("wayland")) {
        d->createSession(cast);
        cast->deadline = d->clock.elapsed() + 120000;
        auto device = new QScreenCapture(cast->session);
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
        device->setMaximumFrameRate(20.0);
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
    connect(dialog, &QDialog::finished, this, [this, cast, list, screens, windows](int result) {
        if (d->broadcasts.value(screenKind) != cast)
            return;
        cast->picker = nullptr;
        const int row = list->currentRow();
        if (result != QDialog::Accepted || row < 0)
            return stopVideo(screenKind);
        d->createSession(cast);
        if (row < screens.size()) {
            if (!screens[row])
                return d->videoError(screenKind);
            auto device = new QScreenCapture(cast->session);
            device->setScreen(screens[row]);
            cast->session->setScreenCapture(device);
            d->activate(device, screenKind, cast);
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
    if (d->sink)
        d->sink->setVolume(volume->value() / 100.f);
}
