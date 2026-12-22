#include "application/detail/media_state.hpp"

Broadcast::Frame Broadcast::currentFrame(qint64 now) {
#ifdef Q_OS_WIN
    if (native || nativeWindow) {
        std::lock_guard<std::mutex> lock(frameLock);
        if (nativeWindow && !windowFailed.load() && !pendingWindowFrame.isNull())
            latest = std::exchange(pendingWindowFrame, {});
        return {{}, latest};
    }
#endif
    auto frame = sink->videoFrame();
    if (qtWindowCapture) {
        if (frame.isValid()) {
            lastWindowFrame = frame;
            qtWindowInvalid.reset();
        } else if (lastWindowFrame.isValid() && !qtWindowInvalid.recordFailure(now)) {
            frame = lastWindowFrame;
        } else {
            lastWindowFrame = {};
        }
    }
    return {frame, {}};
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
            pendingWindowFrame = {};
        }
    }
#else
    Q_UNUSED(paused)
#endif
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
void Media::Impl::openWindow(const std::shared_ptr<Broadcast>& cast, quintptr windowId,
                             const screen::picker::WindowIdentity& identity) {
    nativeAuto = true;
    cast->windowFailed.store(false);
    cast->nativeWindow = std::make_unique<screen::WindowCaptureWin>();
    cast->nativeWindow->start(
        windowId, identity,
        [this, cast](QImage frame) {
            if (cast->windowFailed.load())
                return;
            {
                std::lock_guard<std::mutex> lock(cast->frameLock);
                cast->pendingWindowFrame = std::move(frame);
            }
            ++cast->captured;
            cast->fresh.store(true);
            if (cast->wakePosted.exchange(true))
                return;
            // Commit to cast->latest on the GUI thread so any pending Win32
            // EVENT_OBJECT_DESTROY message is processed before a frame can publish.
            QMetaObject::invokeMethod(
                q,
                [this, cast] {
                    cast->wakePosted.store(false);
                    if (cast->windowFailed.load() || broadcasts.value(screenKind) != cast || !cast->nativeWindow)
                        return;
                    {
                        std::lock_guard<std::mutex> lock(cast->frameLock);
                        if (!cast->pendingWindowFrame.isNull())
                            cast->latest = std::exchange(cast->pendingWindowFrame, {});
                    }
                    if (liveMode())
                        pumpScreen();
                },
                Qt::QueuedConnection);
        },
        [this, cast](QString message) {
            cast->windowFailed.store(true);
            {
                std::lock_guard<std::mutex> lock(cast->frameLock);
                cast->pendingWindowFrame = {};
            }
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

Media::NativeWindowSnapshot Media::nativeWindows() {
    NativeWindowSnapshot snapshot;
#ifdef Q_OS_WIN
    // Install the destroy hook before enumeration so any window closed while the
    // picker is open (even if its HWND is reused) is detected at confirmation time.
    auto tracker = std::make_shared<screen::WindowDestroyTrackerWin>();
    for (const auto& entry : screen::capturableWindowsWin())
        snapshot.windows.append({entry.title, entry.id, entry.identity});
    snapshot.wasDestroyed = [tracker](quintptr id) { return tracker->wasDestroyed(id); };
#endif
    return snapshot;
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

void Media::selectWindow(quintptr nativeId, const screen::picker::WindowIdentity& identity, int quality) {
    auto cast = d->broadcasts.value(screenKind);
    if (!cast || cast->session)
        return;
#ifdef Q_OS_WIN
    if (!nativeId || !identity.valid())
        return d->videoError(screenKind);
    d->profile = screen::validProfile(quality);
    QSettings().setValue("screen/profile", d->profile);
    d->createSession(cast);
    d->openWindow(cast, nativeId, identity);
#else
    Q_UNUSED(nativeId)
    Q_UNUSED(identity)
    Q_UNUSED(quality)
    d->videoError(screenKind);
#endif
}
