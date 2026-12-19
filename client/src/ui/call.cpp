#include "ui/detail/window.hpp"
#include "ui/icons.hpp"
#include "app/version.hpp"
#include <QtEndian>
namespace ui {
bool Window::activeScreen(int id) const {
    const auto peer = user(id);
    return room && id > 0 && id != me && peer["room"].toInt() == room && peer["screen"].toBool();
}

void Window::updateStreamSound() {
    const bool available = watching && user(watching)["screenAudio"].toBool() && !deaf;
    media.setStreamSource(available ? watching : 0);
    const int volume = streamVolume->value();
    const auto hint = !available ? (deaf ? QString("Звук звонка отключён") : QString("Показ без звука"))
                      : volume   ? QString("Заглушить стрим · %1%").arg(volume)
                                 : QString("Включить звук стрима");
    streamMute->setToolTip(hint);
    streamMute->setAccessibleName(hint);
    streamMute->setIcon(icon(available && volume ? "volume-2" : "headphone-off",
                             available && !volume ? red : weak, 17));
    streamMute->setEnabled(available);
    streamVolume->setVisible(available);
    streamVolume->setToolTip(QString("Громкость демонстрации · %1%").arg(volume));
    if (watching)
        if (auto* tile = tiles.value(qint64(watching) * 3 + 2))
            tile->setAudioState(available, volume == 0, hint);
}

void Window::toggleStreamMute() {
    if (streamMute->isEnabled())
        streamVolume->setValue(streamVolume->value() ? 0 : previousVolume);
}

void Window::resetWatch() {
    watchNonce.clear();
    watchTitle->setToolTip({});
    watchTimer.stop();
    media.setStreamSource(0);
    watchBar->hide();
    if (const int old = std::exchange(watching, 0)) {
        media.removePeer(old, 2);
        removeTile(old, 2);
    }
}

void Window::watchScreen(int id) {
    if (id == watching || (id && (!mediaReady || !activeScreen(id))))
        return;
    // An older server still pushes every stream. Filter those frames locally.
    const auto nonce = QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (screenWatch && !net.send({{"type", "watch"}, {"id", id}, {"nonce", nonce}})) {
        if (id)
            return notice("Не удалось открыть показ. Проверьте соединение.");
        notice("Просмотр закрыт. Сервер не получил команду остановки.");
    }
    resetWatch();
    watching = id;
    watchNonce = nonce;
    if (id) {
        watchTitle->setText("Подключаемся · " + user(id)["name"].toString());
        updateStreamSound();
        watchBar->show();
        watchTimer.start(12000);
    }
    drawChannels();
}

QPushButton* Window::watchAction(const Object& peer, bool direct) {
    const int id = peer["id"].toInt();
    const bool selected = watching == id;
    auto button = action(selected ? "Закрыть"
                         : direct ? "Смотреть экран"
                                  : "Смотреть",
                         selected ? "leaveStream" : "watchStream");
    button->setFixedHeight(direct ? 30 : 24);
    button->setIcon(icon(selected ? "x" : "eye", selected ? "#d7d2ef" : "#ffffff", 14));
    button->setIconSize(QSize(14, 14));
    button->setEnabled(mediaReady);
    const auto title = (selected ? "Выйти из просмотра · " : "Смотреть экран · ") + peer["name"].toString();
    button->setAccessibleName(title);
    button->setToolTip(title.toHtmlEscaped());
    connect(button, &QPushButton::clicked, this, [this, id, selected] {
        if (selected == (watching == id))
            watchScreen(selected ? 0 : id);
    });
    return button;
}

void Window::join(int id) {
    if ((!online) || !id || id == room || pending)
        return;
    if (room)
        leave();
    pending = id;
    drawCall();
    media.start();
}

void Window::leave() {
    resetWatch();
    bool wasInCall = room != 0;
    if (wasInCall && online && !deaf && user(me)["room"].toInt() == room)
        emit soundRequested(Media::Cue::Leave);
    room = pending = 0;
    muted = deaf = false;
    if (wasInCall && online)
        net.send({{"type", "voice"}, {"active", false}});
    media.stop();
    for (auto t : tiles) {
        t->hide();
        t->deleteLater();
    }
    tiles.clear();
    videoBox->hide();
    speaking.clear();
    videoOn[1] = videoOn[2] = waiting[1] = waiting[2] = false;
    drawCall();
    if (me)
        drawChannels();
}

void Window::syncVoice() {
    if (room && online) {
        net.setRtcScreenEncoder(videoOn[2] ? media.rtcScreenEncoder() : rtc::ScreenEncoderFactory{});
        if (!net.send({{"type", "voice"},
                       {"active", true},
                       {"rtc", true},
                       {"room", room},
                       {"deaf", deaf},
                       {"muted", muted},
                       {"camera", videoOn[1]},
                       {"screenHD", true},
                       {"screenVP8", true},
                       {"screenH264", Media::supportsH264()},
                       {"screenAudio", screenAudio && videoOn[2] && sendSound->isChecked() && !deaf},
                       {"screen", videoOn[2]}})) {
            leave();
            notice("Не удалось подключиться к звонку.");
        }
    }
    drawCall();
}

void Window::drawCall() {
    voicePanel->setVisible(room || pending);
    const bool sharing = room && videoOn[2];
    sendSound->setVisible(sharing && screenAudio);
    sendSound->setEnabled(!deaf);
    if (watching)
        updateStreamSound();
    const auto self = user(me);
    const bool counted = sharing && screenWatch && self["screen"].toBool();
    audience->setVisible(counted);
    screenStatus->setVisible(sharing && (!counted || !self["screenViewers"].toArray().isEmpty()));
    broadcastInfo->setVisible(sharing);
    screenPreview->setVisible(sharing && showPreview);
    if (!sharing)
        screenPreview->clear();
    const auto previewHint = showPreview ? QString("Скрыть предпросмотр") : QString("Показать предпросмотр");
    previewToggle->setIcon(icon(showPreview ? "eye-off" : "eye", weak, 15));
    previewToggle->setToolTip(previewHint);
    previewToggle->setAccessibleName(previewHint);
    if (!room && !pending)
        return;
    voiceTitle->setText(pending ? "Подключение…" : "На связи");
    truncate(voiceSubtitle, roomName(room ? room : pending), 204);
    auto set = [](QToolButton* b, QString mark, QString text, QString ink, bool enabled) {
        b->setIcon(icon(mark, ink));
        b->setToolTip(text);
        b->setAccessibleName(text);
        b->setEnabled(enabled);
    };
    set(mic, (muted || deaf) ? "mic-off" : "mic",
        (muted || deaf) ? "Включить микрофон" : "Выключить микрофон", (muted || deaf) ? red : weak,
        room && !media.listeningOnly());
    if (room && media.listeningOnly())
        mic->setToolTip("Вы вошли без микрофона");
    set(deafen, deaf ? "headphone-off" : "headphones", deaf ? "Включить звук" : "Отключить звук и микрофон",
        deaf ? red : weak, room);
    set(camera, videoOn[1] ? "video-off" : "video", videoOn[1] ? "Выключить камеру" : "Включить камеру",
        videoOn[1] ? green : weak, room && mediaReady && !waiting[1]);
    set(share, videoOn[2] ? "monitor-off" : "monitor-up",
        videoOn[2] ? "Завершить показ" : "Показать экран или окно", videoOn[2] ? green : weak,
        room && mediaReady && !waiting[2]);
    if (waiting[2])
        set(share, "x", "Отменить выбор экрана", accent, room && mediaReady);
    if (waiting[1])
        set(camera, "x", "Отменить включение камеры", accent, room && mediaReady);
}

void Window::toggleVideo(int kind) {
    if (!room || !mediaReady)
        return;
    if (videoOn[kind] || waiting[kind]) {
        media.stopVideo(kind);
        return;
    }
    waiting[kind] = true;
    drawCall();
    if (kind == 1)
        media.startCamera();
    else
        media.startScreen();
}

void Window::arrange() {
    while (auto it = videos->takeAt(0))
        delete it;
    int n = 0, columns = tiles.size() > 4 ? 3 : tiles.size() > 1 ? 2 : 1;
    for (auto t : tiles) {
        videos->addWidget(t, n / columns, n % columns);
        n++;
    }
    videoBox->setVisible(!tiles.isEmpty());
}

void Window::removeTile(int id, int kind) {
    if (auto t = tiles.take(qint64(id) * 3 + kind)) {
        t->hide();
        t->deleteLater();
        arrange();
    }
}

void Window::display(int id, int kind, QImage image) {
    if (!room)
        return;
    if (kind == 2 && (!watching || id != watching))
        return;
    id = id ? id : me;
    // Voice state and video use different sockets. Ignore a late image after a stop event.
    const auto peer = user(id);
    if (!mediaReady ||
        (id != me && (peer["room"].toInt() != room || !peer[kind == 1 ? "camera" : "screen"].toBool())))
        return;
    auto& tile = tiles[qint64(id) * 3 + kind];
    if (!tile) {
        const bool isStream = kind == 2;
        if (isStream) {
            watchTimer.stop();
            watchTitle->setText("Экран · " + peer["name"].toString());
        }
        tile = new Tile(user(id)["name"].toString() + (isStream ? " · Экран" : ""), isStream);
#ifdef Q_OS_MACOS
        tile->setFullscreenHandler([this](Tile* page) { showVideoPage(page); });
#endif
        if (isStream) {
            tile->setMuteHandler([this] { toggleStreamMute(); });
            updateStreamSound();
        }
        arrange();
    }
    tile->setImage(image);
}

#ifdef Q_OS_MACOS
// A second fullscreen NSWindow switches Spaces. Use the existing window so
// the call stays on its original display, including when already fullscreen.
void Window::showVideoPage(Tile* page) {
    if (!isVisible() || !windowHandle() || fullscreenVideo) {
        if (page != fullscreenVideo)
            page->close();
        return;
    }
    fullscreenVideo = page;
    pages->addWidget(page);
    pages->setCurrentWidget(page);
    page->setFocus();
    connect(page, &QObject::destroyed, pages, [this] {
        // QWidget emits destroyed before QObject has cleared its QPointers.
        fullscreenVideo.clear();
        syncVideoWindow();
    });
    if (videoTransition != VideoTransition::Idle)
        return;
    beforeVideo = windowState() & ~Qt::WindowActive;
    windowHandle()->installEventFilter(this);
    syncVideoWindow();
}

void Window::syncVideoWindow() {
    if (videoTransition != VideoTransition::Idle)
        return;
    if (fullscreenVideo) {
        if (isVisible() && !isFullScreen() && !isMinimized()) {
            videoTransition = VideoTransition::Entering;
            videoDeadline.start();
            showFullScreen();
        }
    } else if (isVisible() && isFullScreen() && !isMinimized() && !(beforeVideo & Qt::WindowFullScreen)) {
        videoTransition = VideoTransition::Leaving;
        videoDeadline.start();
        setWindowState(beforeVideo);
    } else if (windowHandle()) {
        windowHandle()->removeEventFilter(this);
    }
}

void Window::finishVideoTransition() {
    videoDeadline.stop();
    const bool entering = videoTransition == VideoTransition::Entering;
    videoTransition = VideoTransition::Idle;
    // Only act on a *different* request received during the animation.
    // Never retry a transition that macOS declined.
    if (entering != bool(fullscreenVideo))
        QTimer::singleShot(0, this, &Window::syncVideoWindow);
    else if (!fullscreenVideo && windowHandle())
        windowHandle()->removeEventFilter(this);
}

bool Window::eventFilter(QObject* watched, QEvent* event) {
    if (watched == windowHandle() && event->type() == QEvent::WindowStateChange) {
        const auto state = windowHandle()->windowState();
        // Cocoa reports completion on QWindow after the animation. A peer may
        // have stopped sharing, or the viewer reopened the video in between.
        if ((videoTransition == VideoTransition::Entering && state == Qt::WindowFullScreen) ||
            (videoTransition == VideoTransition::Leaving && state != Qt::WindowFullScreen)) {
            finishVideoTransition();
        } else if (videoTransition == VideoTransition::Idle && fullscreenVideo &&
                   static_cast<QWindowStateChangeEvent*>(event)->oldState().testFlag(Qt::WindowFullScreen) &&
                   state != Qt::WindowFullScreen && state != Qt::WindowMinimized) {
            // A follow-up Normal -> Maximized is not another fullscreen exit.
            fullscreenVideo->close();
        }
    }
    return QWidget::eventFilter(watched, event);
}
#endif

} // namespace ui
