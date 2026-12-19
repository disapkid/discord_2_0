#include "ui/detail/window.hpp"
#include "ui/icons.hpp"
#include "app/version.hpp"
#include <QtEndian>
namespace ui {
void Window::setMode(bool signup) {
    registration = signup;
    code->setVisible(signup);
    submit->setText(signup ? "Создать аккаунт" : "Войти");
    mode->setText(signup ? "Уже есть аккаунт? Войти" : "У меня есть приглашение");
    password->setPlaceholderText(signup ? "Пароль от 8 символов" : "Пароль");
    warning->clear();
}

QWidget* Window::loginPage() {
    auto w = box("landing");
    auto split = row(w);
    auto art = new Night;
    auto left = col(art, 44, 48, 14);
    auto brand = box();
    auto line = row(brand, 0, 0, 11);
    auto logo = label("");
    logo->setPixmap(QIcon(":/logo.svg").pixmap(46, 46));
    line->addWidget(logo);
    line->addWidget(label(QApplication::applicationDisplayName(), 29, "#ffffff", 750));
    line->addStretch();
    left->addWidget(brand);
    left->addStretch();
    left->addWidget(label("Вечер в сборе", 31, "#fbf8ff", 700));
    auto desc = label("Своя компания, общие игры\nи разговоры до утра.", 16, "#bbb8d6");
    left->addWidget(desc);
    split->addWidget(art, 10);
    auto side = box();
    auto middle = row(side, 38, 12);
    middle->addStretch();
    auto form = box();
    form->setMaximumWidth(360);
    form->setMinimumWidth(300);
    auto stack = col(form, 0, 0, 12);
    stack->addStretch();
    stack->addWidget(label("Добро пожаловать", 26, "#ffffff", 700));
    auto help = label("Укажите адрес сервера или вставьте ссылку с приглашением.", 14, weak);
    help->setWordWrap(true);
    stack->addWidget(help);
    stack->addSpacing(12);
    auto input = [&](QString objectName, QString hint) {
        auto e = new QLineEdit;
        e->setPlaceholderText(hint);
        e->setObjectName(objectName);
        e->setAccessibleName(hint);
        e->setFixedHeight(45);
        stack->addWidget(e);
        connect(e, &QLineEdit::returnPressed, this, [this] { submit->click(); });
        return e;
    };
    address = input("server", "Адрес сервера");
    connect(address, &QLineEdit::textEdited, this, [this] {
        code->clear();
        password->clear();
    });
    address->setText(QSettings().value("lastServer", "http://127.0.0.1:8787").toString());
    nickname = input("nickname", "Имя");
    nickname->setMaxLength(48);
    password = input("password", "Пароль");
    password->setEchoMode(QLineEdit::Password);
    password->setMaxLength(256);
    code = input("invite", "Код приглашения");
    code->setMaxLength(128);
    connect(address, &QLineEdit::textChanged, this, [this](QString s) {
        QUrl url(s.trimmed());
        if (url.fragment().startsWith("invite=")) {
            code->setText(url.fragment().mid(7));
            setMode(true);
            url.setFragment({});
            address->setText(url.toString(QUrl::StripTrailingSlash));
        }
    });
    auto remember = new QCheckBox("Запомнить вход на этом устройстве");
    remember->setToolTip("Ключ сессии будет храниться в настройках без дополнительного шифрования. "
                         "Только для личного компьютера.");
    stack->addWidget(remember);
    warning = label("", 13, red);
    warning->setWordWrap(true);
    warning->setMinimumHeight(20);
    stack->addWidget(warning);
    submit = action("");
    submit->setFixedHeight(46);
    stack->addWidget(submit);
    mode = action("", "link");
    stack->addWidget(mode);
    auto version = action(QString("Доскорд %1  ·  Обновления").arg(krugVersion), "link");
    connect(version, &QPushButton::clicked, this, [this] { updates->showSettings(); });
    stack->addWidget(version);
    stack->addStretch();
    connect(mode, &QPushButton::clicked, this, [this] { setMode(!registration); });
    connect(submit, &QPushButton::clicked, this, [this, remember] {
        if (nickname->text().trimmed().isEmpty() || password->text().isEmpty() ||
            (registration && code->text().trimmed().isEmpty()))
            return notice("Заполните все поля.");
        if (registration && password->text().toUcs4().size() < 8)
            return notice("Введите пароль от 8 символов.");
        submit->setEnabled(false);
        warning->clear();
        net.login(address->text(), nickname->text(), password->text(),
                  registration ? code->text().trimmed() : QString{}, remember->isChecked());
        remember->setChecked(false);
    });
    setMode(false);
    middle->addWidget(form, 8);
    middle->addStretch();
    split->addWidget(side, 10);
    return w;
}

void Window::buildSidebar(QHBoxLayout* root) {
    sidebar = box("side");
    sidebar->setFixedWidth(238);
    root->addWidget(sidebar);
    auto side = col(sidebar);
    auto head = box("head");
    head->setFixedHeight(64);
    auto h = row(head, 14, 0, 9);
    auto mark = label("");
    mark->setPixmap(QIcon(":/logo.svg").pixmap(34, 34));
    h->addWidget(mark);
    h->addWidget(label(QApplication::applicationDisplayName(), 16, "#ffffff", 700), 1);
    inviteButton = tool("user-plus", "Пригласить друзей", accent);
    h->addWidget(inviteButton);
    side->addWidget(head);
    connect(inviteButton, &QToolButton::clicked, &net, &Transport::invite);
    auto list = box("side");
    channelList = col(list, 10, 14, 3);
    side->addWidget(makeScroll(list), 1);

    voicePanel = box("voice");
    auto v = col(voicePanel, 12, 10, 6);
    auto state = box();
    auto line = row(state, 0, 0, 6);
    auto s = label("");
    s->setPixmap(icon("signal", green, 19).pixmap(19, 19));
    line->addWidget(s);
    voiceTitle = label("В эфире", 13, green, 600);
    line->addWidget(voiceTitle, 1);
    hang = tool("phone-off", "Завершить звонок", red);
    line->addWidget(hang);
    v->addWidget(state);
    voiceSubtitle = label("", 13, weak);
    v->addWidget(voiceSubtitle);
    privateWatch = box();
    col(privateWatch);
    privateWatch->hide();
    v->addWidget(privateWatch);
    broadcastInfo = box();
    auto infoRow = row(broadcastInfo, 0, 0, 6);
    auto infoText = box();
    auto infoLines = col(infoText, 0, 0, 6);
    audience = label("", 12, green, 600);
    audience->hide();
    infoLines->addWidget(audience);
    screenStatus = label("Вы показываете экран", 12, green, 600);
    screenStatus->setToolTip("Качество можно изменить в настройках «Звук и видео». Чтобы завершить "
                             "показ, нажмите на значок монитора.");
    screenStatus->hide();
    infoLines->addWidget(screenStatus);
    infoRow->addWidget(infoText, 1);
    previewToggle = tool("eye-off", "Скрыть предпросмотр", weak, 26, 15);
    infoRow->addWidget(previewToggle, 0, Qt::AlignTop);
    broadcastInfo->hide();
    v->addWidget(broadcastInfo);
    screenPreview = new Preview;
    screenPreview->hide();
    v->addWidget(screenPreview);
    showPreview = QSettings().value("screen/preview", true).toBool();
    media.setScreenPreview(showPreview);
    connect(previewToggle, &QToolButton::clicked, this, [this] {
        showPreview = !showPreview;
        QSettings().setValue("screen/preview", showPreview);
        media.setScreenPreview(showPreview);
        if (!showPreview)
            screenPreview->clear();
        drawCall();
    });
    sendSound = new QCheckBox("Звук всех приложений");
    sendSound->setObjectName("systemSound");
    sendSound->setToolTip("Зрители услышат звук других приложений, включая уведомления, даже если вы "
                          "показываете одно окно. Звук самого Доскорда исключён.");
    sendSound->hide();
    v->addWidget(sendSound);
    connect(sendSound, &QCheckBox::toggled, this, [this](bool on) {
        if (!on)
            media.shareAudio(false);
        syncVoice();
    });
    auto tools = box();
    auto controls = row(tools, 0, 0, 7);
    mic = tool("mic", "Микрофон", weak, 42);
    deafen = tool("headphones", "Звук", weak, 42);
    camera = tool("video", "Камера", weak, 42);
    share = tool("monitor-up", "Демонстрация экрана", weak, 42);
    for (auto b : {mic, deafen, camera, share})
        controls->addWidget(b);
    v->addWidget(tools);
    side->addWidget(voicePanel);
    voicePanel->hide();
    connect(hang, &QToolButton::clicked, this, [this] { leave(); });
    connect(mic, &QToolButton::clicked, this, [this] {
        if (deaf) {
            deaf = muted = false;
            media.setDeaf(false);
        } else
            muted = !muted;
        media.setMuted(muted);
        syncVoice();
    });
    connect(deafen, &QToolButton::clicked, this, [this] {
        deaf = !deaf;
        media.setDeaf(deaf);
        syncVoice();
    });
    connect(camera, &QToolButton::clicked, this, [this] { toggleVideo(1); });
    connect(share, &QToolButton::clicked, this, [this] { toggleVideo(2); });

    auto self = box("self");
    auto profile = row(self, 13, 12, 8);
    ownPic = label("");
    profile->addWidget(ownPic);
    auto meta = box();
    auto fields = col(meta, 0, 0, 2);
    ownName = label("", 14, "#f1f1f5", 600);
    status = label("В сети", 12, green);
    fields->addWidget(ownName);
    fields->addWidget(status);
    profile->addWidget(meta, 1);
    auto prefs = tool("settings", "Настройки");
    profile->addWidget(prefs);
    side->addWidget(self);
    connect(prefs, &QToolButton::clicked, this, [this, prefs] {
        QMenu menu(this);
        auto devices = menu.addAction(icon("headphones"), "Звук и видео");
        auto toggle = menu.addAction(icon(notices ? "bell-off" : "bell"),
                                     notices ? "Отключить уведомления" : "Включить уведомления");
        auto update = menu.addAction(icon("download"), "Обновления Доскорда");
        auto copy = menu.addAction(icon("copy"), "Скопировать адрес сервера");
        menu.addSeparator();
        auto out = menu.addAction(icon("log-out", red), "Выйти из аккаунта");
        auto picked = menu.exec(prefs->mapToGlobal(QPoint(0, 0)));
        if (picked == update)
            updates->showSettings();
        if (picked == devices)
            mediaSettings();
        if (picked == toggle) {
            notices = !notices;
            QSettings().setValue("notices", notices);
        }
        if (picked == copy) {
            QApplication::clipboard()->setText(net.origin());
            notice("Адрес скопирован");
        }
        if (picked == out) {
            leave();
            net.logout();
        }
    });
}

void Window::buildCenter(QHBoxLayout* root) {
    auto body = box("center");
    center = col(body);
    root->addWidget(body, 1);
    auto head = box("head");
    head->setFixedHeight(64);
    auto bar = row(head, 15, 0, 6);
    chatIcon = label("");
    chatIcon->setFixedWidth(26);
    chatTitle = label("", 17, "#f2f1f8", 650);
    chatTitle->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    bar->addWidget(chatIcon);
    bar->addWidget(chatTitle, 1);
    callButton = tool("phone", "Позвонить", green);
    auto pins = tool("pin", "Закреплённые сообщения");
    auto search = tool("search", "Поиск по сообщениям");
    peopleButton = tool("users", "Список участников", accent);
    for (auto b : {callButton, pins, search, peopleButton})
        bar->addWidget(b);
    connect(pins, &QToolButton::clicked, this, [this] {
        if (pane)
            pane->pins();
    });
    connect(search, &QToolButton::clicked, this, [this] {
        if (pane)
            pane->search();
    });
    connect(callButton, &QToolButton::clicked, this, [this] { join(current); });
    connect(peopleButton, &QToolButton::clicked, this, [this] {
        memberPanel = !memberPanel;
        resizeMembers();
    });
    center->addWidget(head);
    incoming = box("ring");
    auto inc = row(incoming, 14, 7, 9);
    incomingText = label("Входящий звонок", 14, green, 600);
    incomingText->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    inc->addWidget(incomingText, 1);
    auto accept = tool("phone", "Ответить", green);
    auto decline = tool("phone-off", "Отклонить", red);
    inc->addWidget(accept);
    inc->addWidget(decline);
    connect(accept, &QToolButton::clicked, this, [this] {
        select(ring);
        join(ring);
        incoming->hide();
    });
    connect(decline, &QToolButton::clicked, incoming, &QWidget::hide);
    ringTimer.setSingleShot(true);
    connect(&ringTimer, &QTimer::timeout, incoming, &QWidget::hide);
    center->addWidget(incoming);
    incoming->hide();
    toast = label("", 13, "#e6dcff");
    toast->setAlignment(Qt::AlignCenter);
    toast->setWordWrap(true);
    toast->setStyleSheet("background:#3a334c; color:#e6dcff; padding:8px;");
    center->addWidget(toast);
    toast->hide();
    toastTimer.setSingleShot(true);
    connect(&toastTimer, &QTimer::timeout, toast, &QWidget::hide);
    watchBar = box("watchBar");
    auto watch = row(watchBar, 14, 6, 8);
    auto live = label("В ЭФИРЕ", 10, "#ffffff", 700);
    live->setStyleSheet("font-size:10px; font-weight:700; color:white; background:#b33855;"
                        "border-radius:5px; padding:3px 6px;");
    watch->addWidget(live);
    watchTitle = label("", 13, "#eae8fa", 600);
    watchTitle->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    watch->addWidget(watchTitle, 1);
    streamMute = tool("volume-2", "Звук демонстрации", weak, 28, 17);
    watch->addWidget(streamMute);
    streamVolume = new QSlider(Qt::Horizontal);
    streamVolume->setObjectName("streamVolume");
    streamVolume->setRange(0, 100);
    streamVolume->setFixedWidth(84);
    streamVolume->setAccessibleName("Громкость демонстрации");
    watch->addWidget(streamVolume);
    connect(streamVolume, &QSlider::valueChanged, this, [this](int value) {
        media.setStreamVolume(value);
        QSettings().setValue("devices/streamVolume", value);
        if (value > 0)
            previousVolume = value;
        updateStreamSound();
    });
    connect(streamMute, &QToolButton::clicked, this,
            [this] { streamVolume->setValue(streamVolume->value() ? 0 : previousVolume); });
    streamVolume->setValue(QSettings().value("devices/streamVolume", 80).toInt());
    media.setStreamVolume(streamVolume->value());
    auto close = action("Выйти из просмотра", "stopWatching");
    close->setIcon(icon("x", "#ebebf4", 15));
    close->setFixedHeight(29);
    watch->addWidget(close);
    connect(close, &QPushButton::clicked, this, [this] { watchScreen(0); });
    watchTimer.setSingleShot(true);
    connect(&watchTimer, &QTimer::timeout, this, [this] {
        watchScreen(0);
        notice("Нет кадров с экрана. Попробуйте открыть показ ещё раз.");
    });
    center->addWidget(watchBar);
    watchBar->hide();
    videoBox = box("video");
    videos = buildLayout<QGridLayout>(videoBox, 6, 6, 5);
    center->addWidget(videoBox, 5);
    videoBox->hide();
    members = box("side");
    members->setFixedWidth(211);
    root->addWidget(members);
    auto aside = col(members);
    auto title = box("head");
    title->setFixedHeight(64);
    memberCount = label("", 13, weak, 600);
    row(title, 17)->addWidget(memberCount);
    aside->addWidget(title);
    auto list = box("side");
    memberList = col(list, 9, 12, 3);
    aside->addWidget(makeScroll(list), 1);
}

void Window::buildChat() {
    if (pane) {
        center->removeWidget(pane);
        pane->hide();
        delete pane;
    }
    pane = new MessagePane;
    center->addWidget(pane, 6);
    connect(pane, &MessagePane::request, this, [this](Object cmd) {
        if (net.send(cmd))
            return;
        pane->handle({{"type", "error"}, {"op", cmd["type"]}, {"nonce", cmd["nonce"]}});
        notice("Соединение прервано. Повторите после подключения.");
    });
    connect(pane, &MessagePane::notice, this, [this](QString s) { notice(s); });
    connect(pane, &MessagePane::messageSent, this, [this](int id) {
        const auto destination = channel(id);
        if (!deaf && !destination.isEmpty() && !destination.contains("peer"))
            emit soundRequested(Media::Cue::Sent);
    });
    connect(pane, &MessagePane::banRequested, this, &Window::chooseBan);
    connect(pane, &MessagePane::download, &net, &Transport::download);
    connect(pane, &MessagePane::upload, &net, &Transport::upload);
    connect(&net, &Transport::uploaded, pane, &MessagePane::uploaded);
}

void Window::resizeMembers() {
    if (!members)
        return;
    members->setVisible(memberPanel && width() >= 955);
    peopleButton->setIcon(icon("users", members->isHidden() ? weak : accent));
    peopleButton->setVisible(width() >= 955);
}

void Window::resizeEvent(QResizeEvent* e) {
    QWidget::resizeEvent(e);
    resizeMembers();
}

} // namespace ui
