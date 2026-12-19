#include "application/detail/media_state.hpp"
#include "video/ffmpeg_encoder.hpp"
#include "video/h264_packet.hpp"

quint64 channel(int id, int kind) {
    return (quint64(id) << 8) | quint64(kind);
}
Media::Impl::Impl(Media* owner) : q(owner) {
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

void Media::Impl::mark(int id) {
    bool fresh = !speakingUntil.contains(id);
    speakingUntil[id] = clock.elapsed() + 200;
    if (fresh)
        emit q->speaking(id, true);
}

void Media::Impl::silence(int id) {
    if (speakingUntil.remove(id))
        emit q->speaking(id, false);
}

void Media::Impl::fail(const QString& message) {
    q->stop();
    emit q->error(message);
}

void Media::Impl::tick() {
    if (!running)
        return;
    if (!audioOk())
        return fail("Аудиоустройство отключено. Подключите его и войдите в канал снова.");
    play();
    if (!running)
        return;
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
    if (const auto cast = broadcasts.value(screenKind); cast && cast->sink)
        previewScreen(cast, now);
}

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
    d->running = d->joining = d->rtc = false;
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
    d->render = {};
    d->pending.clear();
    d->muted = d->deaf = false;
    d->screenH264 = d->screenVP8 = d->screenHD = d->screenConfirmed = d->screenHasViewers = false;
    d->playout.clear();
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
    d->playout.clear();
    d->talkers.clear();
    d->pending.clear();
    d->up = {};
    d->render = {};
    for (int id : d->speakingUntil.keys())
        d->silence(id);
}

void Media::setRtc(bool active) {
    if (d->rtc == active)
        return;
    d->rtc = active;
    d->playout.clear();
    d->talkers.clear();
    d->pending.clear();
    d->up = {};
    d->render = {};
    d->stream.clear();
    d->viewers.clear();
    for (auto& cast : d->broadcasts) {
        ++cast->audienceVersion;
        cast->lastRtcScreen = {};
        cast->refresh = cast->forceKey = true;
        cast->next = cast->dueNs = 0;
    }
}

void Media::receiveRtcAudio(int id, bool share, QByteArray pcm) {
    if (!d->rtc || !d->running || d->deaf || id <= 0 || pcm.size() != (share ? 1920 : 960))
        return;
    if (share && (id != d->stream.source || !d->stream.gain))
        return;
    if (!share && d->playout.size() >= 16 && !d->playout.contains(id))
        return;
    auto& queue = share ? d->stream.queue : d->playout[id];
    if (queue.size() >= 3 * pcm.size())
        queue.remove(0, pcm.size());
    queue.append(pcm);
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
    if (d->stream.source && d->stream.gain)
        d->render = {};
    d->stream.clear();
    d->stream.source = id;
}
void Media::setStreamVolume(int percent) {
    const float gain = std::clamp(percent, 0, 100) / 100.f;
    if (!gain && d->stream.gain) {
        if (d->stream.source)
            d->render = {};
        d->stream.clear();
    }
    d->stream.gain = gain;
}

void Media::setPeerVolume(int id, int percent) {
    if (id <= 0)
        return;
    percent = std::clamp(percent, 0, 200);
    if (percent == 100)
        d->peerVolumes.remove(id);
    else
        d->peerVolumes[id] = percent;
}

int Media::peerVolume(int id) const {
    return d->peerVolumes.value(id, 100);
}

void Media::clearPeerVolumes() {
    d->peerVolumes.clear();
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
    d->playout.remove(id);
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
        cast->pauseSource(!d->sourceNeeded());
    if (!d->screenReady()) {
        cast->lastRtcScreen = {};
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

void Media::setScreenPreview(bool on) {
    if (d->preview == on)
        return;
    d->preview = on;
    if (const auto cast = d->broadcasts.value(screenKind)) {
        cast->previewAt = 0;
        if (cast->announced)
            cast->pauseSource(!d->sourceNeeded());
    }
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

bool Media::supportsH264() {
    return screen::canDecodeH264();
}

rtc::ScreenEncoderFactory Media::rtcScreenEncoder() const {
    if (d->profile != screen::FullHD60 || !screen::FfmpegEncoder::vaapiAvailable())
        return {};
    return [] {
        return [encoder = std::make_shared<screen::FfmpegEncoder>()](const QImage& image, qint64 now,
                                                                     int bitrate, bool forceKey) {
            auto data = encoder->encodeVaapi(image, now, bitrate, forceKey);
            const bool key = screen::checkAccessUnit(data, true);
            return rtc::H264Frame{std::move(data), key};
        };
    };
}

bool Media::inCall() const {
    return d->running || d->joining;
}
void Media::applySettings(bool noise, int quality, int volume) {
    QSettings prefs;
    if (d->running && !d->listenOnly && noise != d->suppressNoise) {
        d->suppressNoise = noise;
        d->resetMic();
    }
    d->profile = screen::validProfile(quality);
    prefs.setValue("screen/profile", d->profile);
    if (auto cast = d->broadcasts.value(screenKind)) {
        cast->refresh = cast->forceKey = true;
        cast->next = cast->dueNs = 0;
        cast->statsSince = -1;
        cast->sentFrames = 0;
    }
    if (d->sink)
        d->sink->setVolume(qBound(0, volume, 100) / 100.f);
}
