#include "ui/detail/window.hpp"
#include "ui/icons.hpp"
#include "app/version.hpp"
#include <QtEndian>
#include "application/audience.hpp"
#ifdef Q_OS_LINUX
#include <QtDBus/QDBusConnection>
#include <QtDBus/QDBusMessage>
#endif
namespace ui {
void Window::receive(Object event) {
    const QString type = event["type"].toString();
    if (type == "screenRepair") {
        if (screenRepair && room && videoOn[2])
            media.repairScreen(event["h264Failed"].toBool());
        return;
    }
    if (type == "hello") {
        screenRepair = event["screenRepair"].toBool();
        online = true;
        if (!pane)
            buildChat();
        me = event["me"].toInt();
        loadPeerVolumes();
        screenWatch = event["screenWatch"].toBool();
        screenAudio = event["screenAudio"].toBool();
        QSettings().setValue("lastServer", net.origin());
        address->setText(net.origin());
        password->clear();
        code->clear();
        setMode(false);
        mainPage->setEnabled(true);
        pages->setCurrentWidget(mainPage);
        status->setText("В сети");
        toast->hide();
        submit->setEnabled(true);
        readChannels(event);
        unread.clear();
        for (auto v : channels) {
            auto c = v.toObject();
            int id = c["id"].toInt();
            if (c["last"].toInt() > QSettings().value(readKey(id), 0).toInt())
                unread.insert(id);
        }
        updatePeople(event["users"].toArray());
        select(!channel(current).isEmpty() ? current : firstPublic());
    } else if (type == "users") {
        const auto roster = event["users"].toArray();
        if (roster != users)
            updatePeople(roster);
    } else if (type == "channels") {
        const auto before = channel(current);
        readChannels(event);
        unread.removeIf([this](int id) { return channel(id).isEmpty(); });
        const int open = event["open"].toInt();
        if (open > 0 && !channel(open).isEmpty())
            select(open);
        else if (channel(current).isEmpty())
            select(firstPublic());
        else if (before["name"] != channel(current)["name"])
            select(current);
        else
            drawChannels();
    } else if (type == "message") {
        auto m = event["message"].toObject();
        int id = m["channel"].toInt(), mid = m["id"].toInt();
        for (qsizetype i = 0; i < channels.size(); i++) {
            auto c = channels.at(i).toObject();
            if (c["id"].toInt() != id || c["last"].toInt() >= mid)
                continue;
            c["last"] = mid;
            channels[i] = c;
            if (id != current && m["user"].toInt() != me) {
                unread.insert(id);
                drawChannels();
            } else
                QSettings().setValue(readKey(id), mid);
            if (m["user"].toInt() != me)
                notification(c["name"].toString() + " · " + user(m["user"].toInt())["name"].toString(),
                             m["body"].toString().isEmpty() ? "Вложение" : m["body"].toString());
            break;
        }
    } else if (type == "ring") {
        ring = event["channel"].toInt();
        incomingText->setText(user(event["user"].toInt())["name"].toString() + " звонит");
        incoming->show();
        ringTimer.start(30000);
        notification("Доскорд", incomingText->text());
    } else if (type == "error") {
        if (event["op"] == "voice")
            leave();
        if (event["op"] == "watch") {
            if (watchNonce.isEmpty() || event["nonce"].toString() != watchNonce)
                return;
            // A failed switch can leave the previous subscription on the server.
            if (watching)
                watchScreen(0);
        }
        notice(event["error"].toString());
    }
    if (pane)
        pane->handle(event);
}

static QSet<int> roomMembers(const Array& users, int room) {
    QSet<int> members;
    for (const auto& value : users) {
        const auto user = value.toObject();
        if (user["room"].toInt() == room)
            members.insert(user["id"].toInt());
    }
    return members;
}

void Window::updatePeople(Array all) {
    const auto old = users;
    users = all;
    // A host can stop during a switch. Cancel the previous server subscription
    // too, even if the updated roster arrives before the failed watch reply.
    if (watching && !activeScreen(watching))
        watchScreen(0);
    // Only actual viewers participate in codec negotiation on a watch-aware server.
    if (room) {
        const auto self = user(me);
        if (!deaf && self["room"].toInt() == room) {
            const auto before = roomMembers(old, room);
            const auto after = roomMembers(users, room);
            if (!(after - before).isEmpty())
                emit soundRequested(Media::Cue::Join);
            if (before.contains(me) && !(before - after).isEmpty())
                emit soundRequested(Media::Cue::Leave);
        }
        const auto group = screen::negotiate(users, old, self, room, screenWatch);
        const auto viewers = self["screenViewers"].toArray();
        const auto confirmed = group.confirmed;
        media.setScreenPeers(group.hd, confirmed, group.newViewer, group.vp8, group.watching, group.h264);
        media.shareAudio(confirmed && screenAudio && videoOn[2] && sendSound->isChecked() &&
                         self["screenAudio"].toBool() && !deaf && !viewers.isEmpty());
        if (confirmed && screenWatch) {
            audience->setText(viewers.isEmpty() ? "В эфире · Нет зрителей"
                                                : QString("В эфире · Смотрят %1").arg(viewers.size()));
            QStringList names;
            for (const auto& id : viewers)
                names << user(id.toInt())["name"].toString();
            audience->setToolTip(names.join(", ").toHtmlEscaped());
            if (group.firstViewer)
                screenStatus->setText("Начинаем передачу…");
        }
        drawCall();
    }
    bool changed = old.size() != users.size();
    for (auto v : old) {
        auto u = v.toObject();
        int id = u["id"].toInt();
        auto other = user(id);
        if (u["role"] != other["role"] || u["name"] != other["name"])
            changed = true;
        if (id == me)
            continue;
        if (u["room"].toInt() == room && other["room"].toInt() != room)
            media.removePeer(id);
        for (int kind : {1, 2}) {
            auto key = kind == 1 ? "camera" : "screen";
            if (!room || other["room"].toInt() != room || !other[key].toBool()) {
                if (u[key].toBool())
                    media.removePeer(id, kind);
                removeTile(id, kind);
            }
        }
    }
    if (changed || old.isEmpty())
        pane->setUsers(me, all);
    if (ring && !incoming->isHidden() && user(channel(ring)["peer"].toInt())["room"].toInt() != ring)
        incoming->hide();
    ownPic->setPixmap(avatar(user(me), 36, speaking.contains(me)));
    truncate(ownName, user(me)["name"].toString(), 117);
    inviteButton->setVisible(admin());
    drawMembers();
    drawChannels();
}

void Window::notification(QString title, QString body) {
    if (!notices || isActiveWindow())
        return;
    QApplication::alert(this, 5000);
#ifdef Q_OS_LINUX
    auto message =
        QDBusMessage::createMethodCall("org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                                       "org.freedesktop.Notifications", "Notify");
    QVariantMap hints{{"desktop-entry", "chat.krug.Krug"}};
    message << QString("Доскорд") << uint(0) << QString("chat.krug.Krug") << title
            << body.left(120).toHtmlEscaped() << QStringList{} << hints << int(4000);
    QDBusConnection::sessionBus().send(message);
#else
    if (tray.isVisible())
        tray.showMessage(title, body.left(120), QSystemTrayIcon::Information, 4000);
#endif
}

void Window::connectSignals() {
#ifdef Q_OS_MACOS
    // AppKit may cancel an animation without sending a state change to Qt.
    videoDeadline.setSingleShot(true);
    videoDeadline.setInterval(3000);
    connect(&videoDeadline, &QTimer::timeout, this, &Window::finishVideoTransition);
#endif
    connect(this, &Window::soundRequested, &media, &Media::playCue);
    connect(&media, &Media::chooseScreen, this, &Window::pickSource);
    connect(&net, &Transport::eventReceived, this, &Window::receive);
    connect(&net, &Transport::error, this, &Window::notice);
    connect(&net, &Transport::downloaded, this, [this](QString s) { notice("Сохранено в " + s); });
    connect(&net, &Transport::invitation, this, [this](QString url) {
        QApplication::clipboard()->setText(url);
        notice("Ссылка скопирована. Друг может вставить её в поле адреса при входе.");
    });
    connect(&net, &Transport::signedOut, this, [this] {
        online = mediaReady = false;
        leave();
        media.clearPeerVolumes();
        lastPeerVolumes.clear();
        current = me = 0;
        channels = users = Array{};
        ring = 0;
        incoming->hide();
        if (pane) {
            center->removeWidget(pane);
            pane->deleteLater();
            pane = nullptr;
        }
        pages->setCurrentIndex(0);
        setWindowTitle(QApplication::applicationDisplayName());
        submit->setEnabled(true);
        warning->clear();
    });
    connect(&net, &Transport::disconnected, this, [this] {
        online = mediaReady = false;
        leave();
        mainPage->setEnabled(false);
        status->setText("Нет связи");
        if (pages->currentIndex() == 0)
            notice("Нет связи. Пытаемся подключиться…");
        else {
            toastTimer.stop();
            toast->setText("Восстанавливаем соединение…");
            toast->show();
        }
    });
    connect(&net, &Transport::mediaReady, this, [this](bool on) {
        mediaReady = on;
        if (!on && room) {
            resetWatch();
            media.clearViewers();
            media.stopVideo(1);
            media.stopVideo(2);
            for (auto it = tiles.begin(); it != tiles.end(); ++it) {
                it.value()->hide();
                it.value()->deleteLater();
            }
            tiles.clear();
            arrange();
            notice("Видео отключено. Восстанавливаем соединение…");
        }
        drawCall();
        if (room)
            drawChannels();
    });
    connect(&media, &Media::shareAudioFailed, this, [this](const QString& issue) {
        sendSound->setChecked(false);
        notice(issue);
    });
    connect(&media, &Media::audioOut, &net, &Transport::sendAudio);
    media.setVideoBacklog([this] { return net.videoBacklog(); });
    connect(&net, &Transport::rtcChanged, &media, &Media::setRtc);
    connect(&media, &Media::rtcVideoOut, &net, &Transport::sendRtcVideo);
    connect(&net, &Transport::rtcVideoIn, this, &Window::display);
    connect(&net, &Transport::rtcAudioIn, this, [this](int id, bool share, QByteArray pcm) {
        const auto peer = user(id);
        if (room && id != me && peer["room"].toInt() == room &&
            (share ? id == watching && peer["screenAudio"].toBool() : !peer["muted"].toBool()))
            media.receiveRtcAudio(id, share, std::move(pcm));
    });
    connect(&media, &Media::videoOut, &net, &Transport::sendVideo);
    connect(&net, &Transport::videoCongested, &media, &Media::videoCongested);
    connect(&media, &Media::screenSize, this, [this](QSize size) {
        screenStatus->setText(QString("В эфире · %1 × %2").arg(size.width()).arg(size.height()));
    });
    connect(&media, &Media::screenRate, this,
            [this](QSize size, int fps, QString codec, int sourceFps, int encodeMs, bool congested) {
                screenStatus->setText(
                    QString("%1 × %2 · %3 к/с").arg(size.width()).arg(size.height()).arg(fps));
                auto info = QString("%1\nЗахват %2 к/с · Кодирование %3 к/с · %4 мс/кадр")
                                .arg(codec)
                                .arg(sourceFps)
                                .arg(fps)
                                .arg(encodeMs);
                if (codec == "WebRTC") {
                    const auto encoder = net.rtcScreenCodec();
                    info = encoder.isEmpty() ? codec : codec + " · " + encoder;
                    info += QString("\nЗахват %1 к/с · Подготовка %2 мс/кадр").arg(sourceFps).arg(encodeMs);
                }
                if (congested)
                    info += "\nОчередь отправки заполнена. Проверьте скорость отдачи.";
                if (codec == "JPEG")
                    info += "\nДля 60 к/с выберите Full HD в настройках звука и видео.";
                screenStatus->setToolTip(info);
            });
    connect(&net, &Transport::audioIn, this, [this](const QByteArray& data) {
        if (room && data.size() >= 4) {
            const int id = qFromLittleEndian<qint32>(data.constData());
            if (id > 0 && id != me && user(id)["room"].toInt() == room)
                media.receiveAudio(data);
        }
    });
    connect(&net, &Transport::videoIn, this, [this](const QByteArray& data) {
        if (!room || !mediaReady || data.size() < 5)
            return;
        const int id = qFromLittleEndian<qint32>(data.constData());
        if (data.at(4) == 2 && id != watching)
            return;
        const auto peer = user(id);
        if (id > 0 && id != me && peer["room"].toInt() == room &&
            peer[data.at(4) == 1 ? "camera" : "screen"].toBool())
            media.receiveVideo(data);
    });
    connect(&media, &Media::error, this, &Window::notice);
    connect(&media, &Media::started, this, [this] {
        room = std::exchange(pending, 0);
        muted = media.listeningOnly();
        if (!online || !room)
            return leave();
        syncVoice();
        drawChannels();
    });
    connect(&media, &Media::stopped, this, [this] {
        if (room || pending)
            leave();
    });
    connect(&media, &Media::videoState, this, [this](int kind, bool on) {
        waiting[kind] = false;
        videoOn[kind] = on;
        if (kind == 2) {
            QSignalBlocker block(sendSound);
            sendSound->setChecked(false);
            if (on)
                screenStatus->setText("Вы показываете экран");
        }
        if (!on)
            removeTile(me, kind);
        syncVoice();
    });
    connect(&media, &Media::needKeyframe, this, [this](int sender, bool h264Failed) {
        if (screenRepair && room && watching == sender)
            net.send({{"type", "screenRepair"}, {"id", sender}, {"h264Failed", h264Failed}});
    });
    connect(&media, &Media::viewerRate, this, [this](int sender, int received, int decoded, QString codec) {
        if (watching != sender)
            return;
        const auto info =
            QString("%1 · Получено %2 к/с · Декодировано %3 к/с").arg(codec).arg(received).arg(decoded);
        watchTitle->setToolTip(info);
        if (auto* tile = tiles.value(qint64(sender) * 3 + 2))
            tile->setStreamInfo(info);
    });
    connect(&media, &Media::frame, this, &Window::display);
    connect(&media, &Media::screenPreview, this, [this](QImage image) {
        // Ignore a preview job that finished after the show was stopped or hidden.
        if (room && videoOn[2] && showPreview)
            screenPreview->setImage(std::move(image));
    });
    connect(&media, &Media::speaking, this, [this](int id, bool on) {
        if (!id)
            id = me;
        if (on)
            speaking.insert(id);
        else
            speaking.remove(id);
        if (auto pic = voiceFaces.value(id))
            pic->setPixmap(avatar(user(id), 25, on, false));
        if (id == me)
            ownPic->setPixmap(avatar(user(me), 36, on));
    });
    connect(&tray, &QSystemTrayIcon::activated, this, [this] {
        showNormal();
        raise();
        activateWindow();
    });
    connect(&tray, &QSystemTrayIcon::messageClicked, this, [this] {
        showNormal();
        raise();
        activateWindow();
    });
}

} // namespace ui
