#include "ui/detail/window.hpp"
#include "ui/icons.hpp"
#include "app/version.hpp"
#include <QtEndian>
namespace ui {
bool Window::editableChannel(int id) const {
    if (!channelManagement || !admin() || !id)
        return false;
    const auto c = id < 0 ? find(voiceRooms, id) : channel(id);
    return !c.isEmpty() && !c.contains("peer");
}

bool Window::deletableChannel(int id) const {
    return editableChannel(id) && (id < 0 || firstPublic(id));
}

void Window::channelEditor(bool voice, int id) {
    const auto origin = net.origin();
    const int account = me;
    const QString before = id ? roomName(id) : QString();
    QInputDialog dialog(this);
    dialog.setInputMode(QInputDialog::TextInput);
    dialog.setWindowTitle(id      ? "Переименовать канал"
                          : voice ? "Новый голосовой канал"
                                  : "Новый текстовый канал");
    dialog.setLabelText("Название канала · до 24 символов");
    dialog.setTextValue(before);
    dialog.setOkButtonText(id ? "Сохранить" : "Создать");
    dialog.setCancelButtonText("Отмена");
    dialog.setMinimumWidth(330);
    while (dialog.exec() == QDialog::Accepted) {
        if (!online || me != account || net.origin() != origin || !admin() || (voice && !channelManagement) ||
            (id && (!editableChannel(id) || roomName(id) != before)))
            return notice("Канал или права доступа изменились. Откройте меню заново.");
        const auto title = dialog.textValue().trimmed();
        if (title.isEmpty() || title.toUcs4().size() > 24) {
            dialog.setLabelText("Введите название от 1 до 24 символов.");
            continue;
        }
        if (title == before)
            return;
        Object cmd{{"type", id ? "renameChannel" : voice ? "createVoice" : "create"}, {"name", title}};
        if (id)
            cmd["id"] = id;
        if (!net.send(cmd))
            notice("Нет связи с сервером. Повторите после подключения.");
        return;
    }
}

void Window::channelMenu(QPushButton* button, int id) {
    if (!editableChannel(id))
        return;
    button->setToolTip(button->toolTip() + "\nПравая кнопка для управления каналом");
    button->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(button, &QWidget::customContextMenuRequested, this, [this, button, id](QPoint point) {
        const auto origin = net.origin();
        const int account = me;
        const auto name = roomName(id);
        QMenu menu(this);
        auto rename = menu.addAction(icon("pencil"), "Переименовать канал");
        auto remove = menu.addAction(icon("trash-2", red), "Удалить канал");
        remove->setEnabled(deletableChannel(id));
        auto picked = menu.exec(button->mapToGlobal(point));
        if (!picked || !online || me != account || origin != net.origin() || !editableChannel(id))
            return;
        if (picked == rename)
            return channelEditor(id < 0, id);
        if (!deletableChannel(id) || roomName(id) != name)
            return;
        const auto prompt =
            id < 0 ? QString("Удалить голосовой канал «%1»? Звонок завершится для всех участников.")
                   : QString("Удалить канал «%1» вместе со всеми сообщениями и вложениями? "
                             "Восстановить их не получится.");
        if (confirmRemoval("Удалить канал?", prompt.arg(name), "Удалить") && deletableChannel(id) &&
            roomName(id) == name && !net.send({{"type", "deleteChannel"}, {"id", id}}))
            notice("Нет связи с сервером. Повторите после подключения.");
    });
}

void Window::section(QString title, QWidget* extra) {
    auto w = box();
    auto r = row(w, 8, 2, 0);
    w->setFixedHeight(31);
    r->addWidget(label(title, 11, "#9799a9", 650), 1);
    if (extra)
        r->addWidget(extra);
    channelList->addWidget(w);
}

QPushButton* Window::nav(QString title, QIcon mark, bool selected, bool hot) {
    auto b = new QPushButton;
    b->setObjectName(selected ? "selected" : hot ? "hot" : "nav");
    b->setFixedHeight(37);
    b->setCursor(Qt::PointingHandCursor);
    b->setIcon(mark);
    b->setIconSize(QSize(21, 21));
    b->setText("  " + b->fontMetrics().elidedText(title, Qt::ElideRight, 148).replace("&", "&&"));
    b->setToolTip(title.toHtmlEscaped());
    b->setAccessibleName(title);
    channelList->addWidget(b);
    if (hot) {
        auto dot = label("●", 10, accent);
        dot->setParent(b);
        dot->move(187, 11);
        dot->setAttribute(Qt::WA_TransparentForMouseEvents);
    }
    return b;
}

void Window::drawChannels() {
    clear(privateWatch->layout());
    privateWatch->hide();
    if (room > 0) {
        const int uid = channel(room)["peer"].toInt();
        if (activeScreen(uid)) {
            privateWatch->layout()->addWidget(watchAction(user(uid), true));
            privateWatch->show();
        }
    }
    clear(channelList);
    voiceFaces.clear();
    QToolButton* addButton = nullptr;
    if (admin()) {
        addButton = tool("plus", "Создать текстовый канал", weak, 26, 17);
        connect(addButton, &QToolButton::clicked, this, [this] { channelEditor(false); });
    }
    section("ТЕКСТОВЫЕ КАНАЛЫ", addButton);
    for (auto v : channels) {
        auto ch = v.toObject();
        if (ch.contains("peer"))
            continue;
        int id = ch["id"].toInt();
        auto b = nav(ch["name"].toString(), icon("hash", current == id ? accent : weak), current == id,
                     unread.contains(id));
        channelMenu(b, id);
        connect(b, &QPushButton::clicked, this, [this, id] { select(id); });
    }
    channelList->addSpacing(13);
    QToolButton* addVoice = nullptr;
    if (channelManagement && admin()) {
        addVoice = tool("plus", "Создать голосовой канал", weak, 26, 17);
        connect(addVoice, &QToolButton::clicked, this, [this] { channelEditor(true); });
    }
    section("ГОЛОСОВЫЕ КАНАЛЫ", addVoice);
    if (voiceRooms.isEmpty())
        channelList->addWidget(label("   Пока нет каналов", 13, "#848798"));
    for (auto v : voiceRooms) {
        const int id = v.toObject()["id"].toInt();
        if (id >= 0)
            continue;
        auto b = nav(roomName(id), icon("volume-2", room == id ? green : weak), room == id);
        channelMenu(b, id);
        connect(b, &QPushButton::clicked, this, [this, id] { join(id); });
        for (auto v : users) {
            auto u = v.toObject();
            if (u["room"].toInt() != id)
                continue;
            int uid = u["id"].toInt();
            auto item = box();
            item->setContextMenuPolicy(Qt::CustomContextMenu);
            if (uid != me) {
                const int vol = media.peerVolume(uid);
                item->setToolTip(vol == 100 ? "Правая кнопка — громкость и меню"
                                            : QString("Громкость: %1% · Правая кнопка для меню").arg(vol));
            }
            connect(item, &QWidget::customContextMenuRequested, this,
                    [this, item, uid](QPoint p) { profileMenu(uid, item->mapToGlobal(p)); });
            const bool live = u["screen"].toBool();
            auto r = row(item, 6, 1, live ? 5 : 7);
            r->addSpacing(live ? 9 : 22);
            auto pic = face(u, 25, speaking.contains(uid), false);
            voiceFaces[uid] = pic;
            r->addWidget(pic);
            auto name = label("", 13, "#d4d5e0");
            truncate(name, u["name"].toString(), 98);
            name->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
            r->addWidget(name, 1);
            if (uid != me && media.peerVolume(uid) == 0) {
                auto i = label("");
                i->setPixmap(icon("headphone-off", red, 14).pixmap(14, 14));
                i->setToolTip("Вы заглушили этого участника");
                r->addWidget(i);
            }
            for (auto key : {"camera", "muted"})
                if (u[key].toBool()) {
                    auto i = label("");
                    auto type = QString(key);
                    i->setPixmap(
                        icon(type == "camera" ? "video" : "mic-off", type == "muted" ? red : accent, 14)
                            .pixmap(14, 14));
                    r->addWidget(i);
                }
            if (live) {
                if (activeScreen(uid)) {
                    r->addWidget(watchAction(u));
                } else {
                    auto badge = label("В ЭФИРЕ", 10, "#ff879c", 700);
                    badge->setToolTip(uid == me ? "Вы показываете экран"
                                                : "Войдите в голосовой канал, чтобы посмотреть экран");
                    r->addWidget(badge);
                }
            }
            channelList->addWidget(item);
        }
    }
    channelList->addSpacing(13);
    auto more = tool("plus", "Написать лично", weak, 26, 17);
    connect(more, &QToolButton::clicked, this, [this, more] {
        QMenu menu(this);
        for (auto v : users) {
            auto u = v.toObject();
            int id = u["id"].toInt();
            if (id == me || u["banned"].toBool())
                continue;
            auto a = menu.addAction(QIcon(avatar(u)), u["name"].toString().replace("&", "&&"));
            connect(a, &QAction::triggered, this, [this, id] { net.send({{"type", "dm"}, {"id", id}}); });
        }
        if (menu.isEmpty())
            return notice("Пригласите друзей, чтобы начать диалог.");
        menu.exec(more->mapToGlobal(QPoint(0, 24)));
    });
    section("ЛИЧНЫЕ СООБЩЕНИЯ", more);
    int n = 0;
    for (auto v : channels) {
        auto ch = v.toObject();
        if (!ch.contains("peer"))
            continue;
        int id = ch["id"].toInt();
        n++;
        const int peerId = ch["peer"].toInt();
        auto b =
            nav(ch["name"].toString(), QIcon(avatar(user(peerId), 22)), current == id, unread.contains(id));
        if (peerId > 0 && peerId != me) {
            b->setContextMenuPolicy(Qt::CustomContextMenu);
            connect(b, &QWidget::customContextMenuRequested, this,
                    [this, b, peerId](QPoint p) { profileMenu(peerId, b->mapToGlobal(p)); });
        }
        connect(b, &QPushButton::clicked, this, [this, id] { select(id); });
    }
    if (!n) {
        auto hint = label("   Выберите участника", 13, "#848798");
        hint->setMinimumHeight(28);
        channelList->addWidget(hint);
    }
    // The member panel is hidden on narrow windows. Keep unbanning reachable there too.
    QList<int> blocked;
    for (auto v : users) {
        const auto u = v.toObject();
        if (u["banned"].toBool() && canBan(u["id"].toInt()))
            blocked.append(u["id"].toInt());
    }
    if (!blocked.isEmpty()) {
        channelList->addSpacing(13);
        auto b = nav(QString("Заблокированы · %1").arg(blocked.size()), icon("lock", weak), false);
        connect(b, &QPushButton::clicked, this, [this, b, blocked] {
            QMenu menu(this);
            menu.addAction("Снять блокировку")->setEnabled(false);
            for (int id : blocked) {
                const auto u = user(id);
                auto item = menu.addAction(QIcon(avatar(u)), u["name"].toString().replace("&", "&&"));
                item->setData(id);
            }
            const auto origin = net.origin();
            const int account = me;
            auto picked = menu.exec(b->mapToGlobal(QPoint(0, b->height())));
            if (picked && online && net.origin() == origin && me == account)
                changeBan(picked->data().toInt(), false);
        });
    }
    channelList->addStretch();
}

void Window::select(int id) {
    auto ch = channel(id);
    if (ch.isEmpty())
        return;
    current = id;
    unread.remove(id);
    QSettings().setValue(readKey(id), ch["last"].toInt());
    const bool dm = ch.contains("peer");
    chatIcon->setPixmap(icon(dm ? "at-sign" : "hash", weak, 22).pixmap(22, 22));
    chatTitle->setText(ch["name"].toString());
    callButton->setVisible(dm);
    setWindowTitle(chatTitle->text() + "  ·  " + QApplication::applicationDisplayName());
    pane->openChannel(ch);
    drawChannels();
}

} // namespace ui
