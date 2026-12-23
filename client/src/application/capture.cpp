#include "application/detail/media_state.hpp"

Broadcast::Frame Broadcast::currentFrame(qint64 now) {
#ifdef Q_OS_WIN
    if (nativeWindow) {
        nativeWindow->syncWindowState();
        std::lock_guard<std::mutex> lock(frameLock);
        const bool hasReadError = nativeWindow->readErrorEpoch() != latestErrorEpoch;
        if (!screen::picker::canReuseFrameCache(!latest.isNull(), hasReadError, latestAudience,
                                               audienceVersion)) {
            latest = {};
        } else if (!hasReadError && !latest.isNull()) {
            latestAudience = audienceVersion;
        }
        return {{}, latest};
    }
    if (native) {
        std::lock_guard<std::mutex> lock(frameLock);
        return {{}, latest};
    }
#endif
    auto frame = sink->videoFrame();
    if (qtWindowCapture) {
        if (frame.isValid()) {
            lastWindowFrame = frame;
            lastWindowAudience = audienceVersion;
            qtWindowInvalid.reset();
        } else if (screen::picker::canReuseFrameCache(lastWindowFrame.isValid(), true, lastWindowAudience,
                                                      audienceVersion) &&
                   !qtWindowInvalid.recordFailure(now)) {
            frame = lastWindowFrame;
        } else {
            lastWindowFrame = {};
        }
    }
    return {frame, {}};
}

void Broadcast::bumpAudience() {
#ifdef Q_OS_WIN
    if (nativeWindow)
        nativeWindow->syncWindowState();
#endif
    ++audienceVersion;
#ifdef Q_OS_WIN
    currentAudience.store(audienceVersion);
    if (nativeWindow) {
        std::lock_guard<std::mutex> lock(frameLock);
        const bool hasReadError = nativeWindow->readErrorEpoch() != latestErrorEpoch;
        if (!screen::picker::canReuseFrameCache(!latest.isNull(), hasReadError, latestAudience,
                                               audienceVersion)) {
            latest = {};
        } else if (!hasReadError && !latest.isNull()) {
            latestAudience = audienceVersion;
        }
    }
#endif
}

bool Broadcast::sourceSuspended() const {
#ifdef Q_OS_WIN
    return nativeWindow && nativeWindow->isMinimized();
#else
    return false;
#endif
}

void Broadcast::pauseSource(bool paused) {
#ifdef Q_OS_WIN
    if (native) {
        native->setPaused(paused);
        if (paused) {
            std::lock_guard<std::mutex> lock(frameLock);
            latest = {};
        }
    }
    if (nativeWindow) {
        nativeWindow->setPaused(paused);
        if (paused) {
            std::lock_guard<std::mutex> lock(frameLock);
            latest = {};
        }
    }
#endif
    if (paused && qtWindowCapture) {
        lastWindowFrame = {};
        qtWindowInvalid.reset();
    }
}

std::shared_ptr<Broadcast> Media::Impl::prepare(int kind) {
    if (!running || broadcasts.contains(kind))
        return {};
    auto cast = std::make_shared<Broadcast>();
    broadcasts.insert(kind, cast);
    return cast;
}

void Media::Impl::createSession(const std::shared_ptr<Broadcast>& cast) {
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

void Media::Impl::videoError(int kind) {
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

void Media::Impl::startQtScreen(const std::shared_ptr<Broadcast>& cast, QScreen* display) {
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

void Media::Impl::openDisplay(const std::shared_ptr<Broadcast>& cast, QScreen* display) {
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
                    cast->bumpAudience();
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

void Media::Impl::openCamera(const std::shared_ptr<Broadcast>& cast) {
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

void Media::startScreen() {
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
    emit chooseScreen(d->profile);
}

#ifdef Q_OS_WIN
void Media::Impl::openWindow(const std::shared_ptr<Broadcast>& cast, screen::WindowHandle handle) {
    nativeAuto = true;
    cast->nativeWindow = std::make_unique<screen::WindowCaptureWin>();
    cast->nativeWindow->start(
        std::move(handle),
        [this, cast](QImage frame, std::uint64_t errorEpoch) {
            {
                std::lock_guard<std::mutex> lock(cast->frameLock);
                cast->latest = std::move(frame);
                cast->latestAudience = cast->currentAudience.load();
                cast->latestErrorEpoch = errorEpoch;
            }
            ++cast->captured;
            if (cast->fresh.exchange(true) || cast->wakePosted.exchange(true))
                return;
            QMetaObject::invokeMethod(
                q,
                [this, cast] {
                    cast->wakePosted.store(false);
                    if (broadcasts.value(screenKind) == cast && cast->nativeWindow && liveMode())
                        pumpScreen();
                },
                Qt::QueuedConnection);
        },
        [this, cast](QString message) {
            QMetaObject::invokeMethod(
                q,
                [this, cast, message] {
                    if (broadcasts.value(screenKind) != cast || !cast->nativeWindow)
                        return;
                    q->stopVideo(screenKind);
                    emit q->error(message);
                },
                Qt::QueuedConnection);
        });
}
#endif

QList<Media::NativeWindow> Media::nativeWindows() {
    QList<NativeWindow> windows;
#ifdef Q_OS_WIN
    for (auto& entry : screen::capturableWindowsWin())
        windows.append({entry.title, entry.id, std::move(entry.handle)});
#endif
    return windows;
}

void Media::selectSource(QScreen* display, const QCapturableWindow& window, int quality) {
    auto cast = d->broadcasts.value(screenKind);
    if (!cast || cast->session)
        return;
    if (!display && !window.isValid())
        return d->videoError(screenKind);
    d->profile = screen::validProfile(quality);
    QSettings().setValue("screen/profile", d->profile);
    d->createSession(cast);
    if (display) {
        d->openDisplay(cast, display);
    } else {
        cast->qtWindowCapture = true;
        auto device = new QWindowCapture(cast->session);
        device->setWindow(window);
        cast->session->setWindowCapture(device);
        d->activate(device, screenKind, cast);
    }
}

void Media::selectWindow(std::shared_ptr<void> handle, int quality) {
    auto cast = d->broadcasts.value(screenKind);
    if (!cast || cast->session)
        return;
#ifdef Q_OS_WIN
    auto token = std::static_pointer_cast<screen::WindowToken>(std::move(handle));
    if (!token)
        return d->videoError(screenKind);
    d->profile = screen::validProfile(quality);
    QSettings().setValue("screen/profile", d->profile);
    d->createSession(cast);
    d->openWindow(cast, std::move(token));
#else
    Q_UNUSED(handle)
    Q_UNUSED(quality)
    d->videoError(screenKind);
#endif
}
