#include "application/detail/media_state.hpp"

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

bool Media::Impl::liveMode() const {
    return !rtc && (profile == screen::FullHD60 || (nativeAuto && profile == screen::Auto)) && screenHD &&
           screenVP8;
}

bool Media::Impl::screenReady() const {
    return screenConfirmed && screenHasViewers;
}

bool Media::Impl::sourceNeeded() const {
    return screenReady() || preview;
}

void Media::Impl::refreshScreen(const std::shared_ptr<Broadcast>& cast) {
    if (!running || !screenReady() || !cast->sink || cast->busy)
        return;
    if (liveMode())
        pumpScreen();
    else
        capture(screenKind, cast, clock.elapsed());
}

void Media::Impl::notePressure(qint64 now) {
    if (now - pressureChanged >= 350) {
        pressure = std::min(2, pressure + 1);
        pressureChanged = now;
    }
    lastCongestion = now;
}

void Media::Impl::pumpScreen() {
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
        cast->pauseSource(!sourceNeeded());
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
        auto packet = cast->video.encode(frame.toImage(), now, load, key, h264);
        const auto elapsed = latency.nsecsElapsed();
        QMetaObject::invokeMethod(
            q,
            [this, cast, packet = std::move(packet), now, version, elapsed, engine = cast->video.name()] {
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
                reportScreen(cast, now, QSize(1920, 1080), engine, elapsed);
                if (broadcasts.value(screenKind) == cast && version == cast->audienceVersion && screenReady())
                    emit q->videoOut(packet);
                pumpScreen();
            },
            Qt::QueuedConnection);
    });
}

void Media::Impl::reportScreen(const std::shared_ptr<Broadcast>& cast, qint64 now, QSize size,
                               const QString& codec, qint64 elapsed) {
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

void Media::Impl::capture(int kind, const std::shared_ptr<Broadcast>& cast, qint64 now) {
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
            cast->pauseSource(!sourceNeeded());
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
    pool.start([this, kind, cast, frame, now, version, preset = profile, hd = screenHD, load = pressure,
                rawVideo = rtc, fullRate = nativeAuto && profile == screen::Auto,
                previous = cast->lastRtcScreen] {
        QElapsedTimer latency;
        latency.start();
        auto image = frame.toImage();
        screen::Result encoded;
        if (rawVideo) {
            const int profile = fullRate ? screen::FullHD60 : screen::validProfile(preset);
            const auto& mode = screen::presets[profile];
            const bool moving = kind == screenKind && profile == screen::Auto && !image.isNull() &&
                                cast->rtcMotion.moving(image, now);
            const int width = moving ? mode.movingWidth : mode.stillWidth;
            const QSize cap = kind == cameraKind ? videoLimit(kind) : QSize(width, width * 9 / 16);
            if (image.width() > cap.width() || image.height() > cap.height())
                image = image.scaled(cap, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            encoded.resolution = image.size();
            encoded.interval = kind == cameraKind ? 56 : 1000 / mode.fps;
            // Compare all pixels on the worker. A small cursor or text edit must still get through.
            encoded.duplicate = kind == screenKind && image == previous;
        } else if (kind == screenKind) {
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
            [this, kind, cast, image, encoded, now, hd, preset, version, rawVideo,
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
                if (rtc != rawVideo || version != cast->audienceVersion)
                    return;
                if (rawVideo ? image.isNull() : encoded.packet.isEmpty()) {
                    // A single invalid frame can occur when a captured window resizes.
                    cast->next = now + 50;
                    if (++cast->failed >= 10)
                        videoError(kind);
                    return;
                }
                cast->failed = 0;
                cast->deadline = now + 10000;
                if (!cast->next || now - cast->next >= timer.interval())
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
                    if (rawVideo)
                        cast->lastRtcScreen = image;
                    reportScreen(cast, now, encoded.resolution, rawVideo ? "WebRTC" : "JPEG", elapsed);
                } else {
                    emit q->frame(0, kind, image);
                }
                if (broadcasts.value(kind) == cast && version == cast->audienceVersion &&
                    (kind != screenKind || screenReady())) {
                    if (rawVideo)
                        emit q->rtcVideoOut(kind, image);
                    else
                        emit q->videoOut(encoded.packet);
                }
            },
            Qt::QueuedConnection);
    });
}

void Media::Impl::previewScreen(const std::shared_ptr<Broadcast>& cast, qint64 now) {
    // About 8 frames per second is enough to confirm the source and costs little.
    constexpr int interval = 125;
    if (!preview || !cast->announced || cast->previewBusy || now < cast->previewAt)
        return;
    const auto frame = cast->currentFrame();
    if (!frame.isValid())
        return;
    cast->previewBusy = true;
    cast->previewAt = now + interval;
    pool.start([this, cast, frame] {
        auto image = frame.toImage();
        const QSize limit(480, 270);
        if (image.width() > limit.width() || image.height() > limit.height())
            image = image.scaled(limit, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        QMetaObject::invokeMethod(
            q,
            [this, cast, image] {
                cast->previewBusy = false;
                if (preview && !image.isNull() && broadcasts.value(screenKind) == cast)
                    emit q->screenPreview(image);
            },
            Qt::QueuedConnection);
    });
}

void Media::Impl::decode(int id, int kind, const std::shared_ptr<Viewer>& viewer) {
    viewer->busy = true;
    auto packet = std::move(viewer->pending.front());
    viewer->pending.pop_front();
    pool.start([this, id, kind, viewer, bytes = std::move(packet)] {
        QString codec;
        QImage image;
        if (kind == screenKind && screen::isH264(bytes)) {
            viewer->video.reset();
            image = viewer->h264.decode(bytes);
            codec = viewer->h264.name();
        } else if (kind == screenKind && screen::isVp8(bytes)) {
            viewer->h264.reset();
            image = viewer->video.decode(bytes);
            codec = "VP8";
        } else {
            viewer->h264.reset();
            viewer->video.reset();
            image = readJpeg(bytes.mid(1), kind);
            codec = "JPEG";
        }
        QMetaObject::invokeMethod(
            q,
            [this, id, kind, viewer, image, codec, predicted = screen::isPredictedVideo(bytes),
             h264Key = screen::isH264(bytes) && screen::isKeyframe(bytes)] {
                if (viewers.value(channel(id, kind)) != viewer)
                    return;
                viewer->busy = false;
                if (!viewer->pending.empty())
                    decode(id, kind, viewer);
                if (!image.isNull()) {
                    viewer->codec = codec;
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
