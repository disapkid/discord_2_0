#include "icons.hpp"
#include "updater.hpp"
#include "version.hpp"
#include <QtEndian>
#include "media.hpp"
#include "screen_h264.hpp"
#include "messages.hpp"
#include "transport.hpp"
#include <QtWidgets>
#ifdef Q_OS_LINUX
#include <QtDBus/QDBusConnection>
#include <QtDBus/QDBusMessage>
#endif
#include <QSvgRenderer>
#include <cmath>

namespace {
using Object = QJsonObject;
using Array = QJsonArray;
const QString accent = "#ad9bff", weak = "#a5a7b5", green = "#53d9a1", red = "#ff828e";
QString color(int id) {
    static const QStringList colors = {"#b19cf9", "#83d4bd", "#f3a784", "#90b8fa", "#ef95b8", "#e6ca82"};
    return colors.at(qMax(0, id - 1) % colors.size());
}
QString roleName(Object user) {
    const auto role = user["role"].toString();
    return role == "owner" ? "Владелец" : role == "admin" ? "Администратор" : "Участник";
}
QString letter(QString s) {
    QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme, s);
    return s.left(finder.toNextBoundary()).toUpper();
}
QWidget* box(QString name = "") {
    auto w = new QFrame;
    w->setObjectName(name);
    w->setFrameShape(QFrame::NoFrame);
    return w;
}
template <class T> T* buildLayout(QWidget* w, int x = 0, int y = 0, int spacing = 0) {
    auto l = new T(w);
    l->setContentsMargins(x, y, x, y);
    l->setSpacing(spacing);
    return l;
}
auto row(QWidget* w, int x = 0, int y = 0, int spacing = 0) {
    return buildLayout<QHBoxLayout>(w, x, y, spacing);
}
auto col(QWidget* w, int x = 0, int y = 0, int spacing = 0) {
    return buildLayout<QVBoxLayout>(w, x, y, spacing);
}
QLabel* label(QString s, int size = 14, QString ink = "#f1f1f5", int weight = 400) {
    auto l = new QLabel;
    l->setTextFormat(Qt::PlainText);
    l->setText(s);
    l->setStyleSheet(QString("color:%1; font-size:%2px; font-weight:%3; background:transparent; border:none;")
                         .arg(ink)
                         .arg(size)
                         .arg(weight));
    return l;
}
void truncate(QLabel* l, QString value, int width) {
    l->setText(l->fontMetrics().elidedText(value, Qt::ElideRight, width));
    l->setToolTip(value.toHtmlEscaped());
}
QToolButton* tool(QString iconName, QString title, QString ink = weak, int width = 34, int size = 19) {
    auto w = new QToolButton;
    w->setObjectName("tool");
    w->setAccessibleName(title);
    w->setToolTip(title);
    w->setFixedSize(width, width);
    w->setIconSize(QSize(size, size));
    w->setIcon(icon(iconName, ink, size));
    w->setCursor(Qt::PointingHandCursor);
    w->setFocusPolicy(Qt::NoFocus);
    return w;
}
QPushButton* action(QString title, QString style = "primary") {
    auto b = new QPushButton(title);
    b->setCursor(Qt::PointingHandCursor);
    b->setObjectName(style);
    b->setMinimumHeight(40);
    return b;
}
QScrollArea* makeScroll(QWidget* w) {
    auto area = new QScrollArea;
    area->setFrameStyle(QFrame::NoFrame);
    area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    area->setWidgetResizable(true);
    area->setWidget(w);
    return area;
}
void clear(QLayout* l) {
    while (auto item = l->takeAt(0)) {
        if (auto w = item->widget()) {
            w->hide();
            w->deleteLater();
        }
        delete item;
    }
}
QPixmap avatar(Object user, int size = 34, bool speaking = false, bool onlineDot = true) {
    int id = user["id"].toInt();
    QPixmap pm(size * 2, size * 2);
    pm.setDevicePixelRatio(2);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(speaking ? QPen(QColor(green), 2) : QPen(Qt::NoPen));
    p.setBrush(QColor(color(id)));
    p.drawEllipse(QRectF(1, 1, size - 2, size - 2));
    QFont f = qApp->font();
    f.setPixelSize(size * 0.43);
    f.setBold(true);
    p.setFont(f);
    p.setPen(QColor("#211d2b"));
    p.drawText(QRect(0, 0, size, size), Qt::AlignCenter, letter(user["name"].toString()));
    if (onlineDot) {
        p.setPen(QPen(QColor("#191a20"), 2.0));
        p.setBrush(QColor(user["online"].toBool() ? green : "#828492"));
        p.drawEllipse(QRectF(size * 0.64, size * 0.64, size * 0.33, size * 0.33));
    }
    return pm;
}
QLabel* face(Object user, int size = 34, bool talking = false, bool dot = true) {
    auto l = label("");
    l->setPixmap(avatar(user, size, talking, dot));
    l->setFixedSize(size, size);
    return l;
}

// Draw the landing illustration at the current display scale.
class Night : public QWidget {
  public:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const qreal scale = qMax(width() / 510., height() / 670.);
        p.translate((width() - 510 * scale) / 2., (height() - 670 * scale) / 2.);
        p.scale(scale, scale);
        p.setPen(Qt::NoPen);
        QLinearGradient sky(0, 0, 0, 520);
        sky.setColorAt(0, QColor("#171635"));
        sky.setColorAt(.42, QColor("#494086"));
        sky.setColorAt(.78, QColor("#b28ae3"));
        sky.setColorAt(1, QColor("#ffc4a5"));
        p.fillRect(0, 0, 510, 670, sky);
        QRandomGenerator rand(31);
        for (int i = 0; i < 180; i++) {
            double x = rand.bounded(510), y = rand.bounded(370), r = rand.generateDouble() * 1.25 + .25;
            p.setBrush(QColor(246, 236, 255, rand.bounded(80, 240)));
            p.drawEllipse(QPointF(x, y), r, r);
            if (i % 18 == 0 && y > 100) {
                p.setPen(QPen(QColor("#ffede5"), 1.1));
                p.drawLine(x - 5, y, x + 5, y);
                p.drawLine(x, y - 5, x, y + 5);
                p.setPen(Qt::NoPen);
            }
        }
        QRadialGradient halo(332, 265, 185);
        halo.setColorAt(0, QColor(255, 215, 179, 164));
        halo.setColorAt(1, QColor(255, 188, 171, 0));
        p.setBrush(halo);
        p.drawEllipse(QPoint(332, 265), 185, 185);
        p.setBrush(QColor("#ffe1c1"));
        p.drawEllipse(QPoint(332, 265), 60, 60);
        p.setPen(QPen(QColor(255, 255, 255, 135), 1));
        p.drawLine(87, 204, 182, 156);
        p.setPen(Qt::NoPen);
        auto poly = [&](QString c, QPolygonF points) {
            p.setBrush(QColor(c));
            p.drawPolygon(points);
        };
        poly("#645898", {{0, 341},
                         {90, 279},
                         {156, 351},
                         {189, 335},
                         {251, 391},
                         {366, 321},
                         {410, 348},
                         {510, 301},
                         {510, 490},
                         {0, 490}});
        poly("#393563",
             {{0, 368}, {86, 336}, {202, 402}, {266, 414}, {389, 355}, {510, 393}, {510, 522}, {0, 522}});
        QLinearGradient lake(0, 410, 0, 615);
        lake.setColorAt(0, QColor("#b993dc"));
        lake.setColorAt(1, QColor("#393460"));
        p.fillRect(0, 419, 510, 251, lake);
        for (int i = 0; i < 83; i++) {
            int y = rand.bounded(422, 595), x = rand.bounded(250, 416);
            p.fillRect(x, y, rand.bounded(4, 44), 2, QColor(255, 218, 188, rand.bounded(10, 110)));
        }
        poly("#272449", {{0, 342}, {89, 382}, {141, 425}, {239, 465}, {0, 473}});
        poly("#201e3a", {{510, 340}, {437, 390}, {384, 434}, {312, 444}, {510, 458}});
        poly("#161728", {{0, 464}, {127, 486}, {243, 523}, {371, 551}, {510, 493}, {510, 670}, {0, 670}});
        auto tree = [&](int x, int y, int h, QString ink) {
            p.save();
            p.translate(x, y);
            p.scale(h / 100., h / 100.);
            poly(ink, {{0, -100},
                       {-18, -57},
                       {-9, -60},
                       {-26, -27},
                       {-15, -31},
                       {-32, -4},
                       {-3, -7},
                       {-3, 4},
                       {3, 4},
                       {3, -7},
                       {32, -4},
                       {15, -31},
                       {26, -27},
                       {9, -60},
                       {18, -57}});
            p.restore();
        };
        for (int i = 0; i < 17; i++)
            tree(512 - i * 7, 405 + i * 2, rand.bounded(20, 54), "#201e3a");
        for (int i = 0; i < 16; i++)
            tree(i * 9, 427 + i * 1.6, rand.bounded(24, 78), "#272449");
        tree(68, 520, 155, "#161728");
        tree(15, 524, 228, "#161728");
        tree(475, 555, 166, "#161728");
        tree(410, 563, 91, "#161728");
        poly("#524265", {{149, 503}, {149, 462}, {181, 435}, {222, 472}, {222, 527}});
        poly("#201c36", {{195, 469}, {252, 469}, {252, 530}, {195, 530}});
        poly("#302844", {{134, 473}, {174, 430}, {229, 430}, {265, 474}, {198, 474}, {174, 447}, {149, 473}});
        p.fillRect(160, 470, 21, 24, QColor("#ffd6a2"));
        p.fillRect(211, 485, 26, 13, QColor("#f4ac89"));
        p.fillRect(169, 470, 2, 24, QColor("#6b4457"));
        p.fillRect(160, 481, 21, 2, QColor("#6b4457"));
        poly("#12131e", {{0, 498}, {134, 493}, {265, 521}, {369, 578}, {510, 529}, {510, 670}, {0, 670}});
    }
};

class Tile : public QWidget {
    QImage frame;
    QString title;
    QPointer<Tile> big;
    QElapsedTimer stats;
    int count = 0, displayedRate = -1;
    bool newImage = false;
    QString streamInfo;

  public:
    explicit Tile(QString title) : title(title) {
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        setMinimumSize(44, 40);
        setCursor(Qt::PointingHandCursor);
        setToolTip("Нажмите, чтобы развернуть");
    }
    ~Tile() override {
        if (big)
            big->close();
    }
    void setStreamInfo(const QString& info) {
        streamInfo = info;
        if (big)
            big->setStreamInfo(info);
        if (stats.isValid() && stats.elapsed() >= 2000 && !newImage) {
            displayedRate = count = 0;
            stats.restart();
            update();
        }
        const auto hint = isWindow() ? "Нажмите на видео или Esc для выхода" : "Нажмите, чтобы развернуть";
        setToolTip(info + "\nОтрисовка " + QString::number(qMax(0, displayedRate)) + " к/с\n" + hint);
    }
    void setImage(QImage image) {
        frame = image;
        newImage = true;
        if (big && big->isVisible()) {
            big->setImage(image);
            return;
        }
        update();
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setBrush(QColor("#101116"));
        p.setPen(Qt::NoPen);
        p.drawRoundedRect(rect(), 8, 8);
        if (!frame.isNull()) {
            QRect target(QPoint(), frame.size().scaled(size(), Qt::KeepAspectRatio));
            target.moveCenter(rect().center());
            p.setRenderHint(QPainter::SmoothPixmapTransform, true);
            p.drawImage(target, frame);
        }
        if (newImage) {
            newImage = false;
            if (!stats.isValid())
                stats.start();
            else
                ++count;
            if (stats.elapsed() >= 1000) {
                displayedRate = qRound(count * 1000.0 / stats.restart());
                count = 0;
            }
        }
        QString caption = title;
        if (displayedRate >= 0 && width() >= 370)
            caption +=
                QString("  ·  %1×%2  ·  %3 к/с").arg(frame.width()).arg(frame.height()).arg(displayedRate);
        QString s = fontMetrics().elidedText(caption, Qt::ElideRight, qMax(10, width() - 44));
        QRect name(6, height() - 29, fontMetrics().horizontalAdvance(s) + 16, 23);
        p.setBrush(QColor(14, 15, 20, 180));
        p.drawRoundedRect(name, 5, 5);
        p.setPen(Qt::white);
        p.drawText(name, Qt::AlignCenter, s);
        icon("maximize", "#ffffff", 16).paint(&p, width() - 23, height() - 24, 16, 16);
    }
    void mousePressEvent(QMouseEvent*) override {
        if (isWindow()) {
            close();
            return;
        }
        if (!big) {
            big = new Tile(title);
            big->setAttribute(Qt::WA_DeleteOnClose);
            connect(big, &QObject::destroyed, this, [this] {
                stats.invalidate();
                count = 0;
                update();
            });
            big->setImage(frame);
            big->setWindowTitle(title);
            big->setToolTip("Нажмите на видео или Esc для выхода");
            if (!streamInfo.isEmpty())
                big->setStreamInfo(streamInfo);
            new QShortcut(QKeySequence(Qt::Key_Escape), big.data(), [w = big.data()] { w->close(); });
        }
        big->showFullScreen();
        big->raise();
    }
};

class Window : public QWidget {
    friend struct WatchTest;
    Transport net;
    Media media;
    QStackedLayout* pages;
    QLineEdit *address, *nickname, *password, *code;
    QLabel *warning, *serverTitle, *chatTitle, *chatIcon, *memberCount, *ownName, *ownPic, *status,
        *voiceTitle, *voiceSubtitle, *screenStatus, *toast, *incomingText;
    QToolButton *inviteButton, *addButton, *peopleButton, *callButton, *mic, *deafen, *camera, *share, *hang;
    QPushButton *submit, *mode;
    QWidget *mainPage, *sidebar, *members = nullptr, *voicePanel, *videoBox, *incoming;
    QVBoxLayout *channelList, *memberList;
    QGridLayout* videos;
    MessagePane* pane = nullptr;
    QVBoxLayout* center;
    QMap<qint64, Tile*> tiles;
    QMap<int, QLabel*> voiceFaces;
    QSet<int> speaking;
    QSet<int> unread;
    QTimer toastTimer, ringTimer, watchTimer;
    QWidget *watchBar, *privateWatch;
    QLabel *watchTitle, *audience;
    int watching = 0;
    bool screenWatch = false, screenAudio = false, screenRepair = false;
    QCheckBox* sendSound;
    QToolButton* streamMute;
    QSlider* streamVolume;
    int previousVolume = 80;
    QString watchNonce;
    QSystemTrayIcon tray;
    Updater* updates = nullptr;
    Array users, channels, voiceRooms;
    bool channelManagement = false;
    int me = 0, current = 0, room = 0, pending = 0, ring = 0;
    bool registration = false, online = false, muted = false, deaf = false, mediaReady = false,
         notices = true;
    bool memberPanel = true, videoOn[3]{}, waiting[3]{};
    QString serverName;
    Object find(const Array& array, int id) const {
        for (auto v : array)
            if (v.toObject()["id"].toInt() == id)
                return v.toObject();
        return {};
    }
    Object user(int id) const { return find(users, id); }
    Object channel(int id) const { return find(channels, id); }
    QString roomName(int id) const {
        return (id < 0 ? find(voiceRooms, id) : channel(id))["name"].toString();
    }
    int firstPublic(int skip = 0) const {
        for (auto v : channels) {
            const auto c = v.toObject();
            const int id = c["id"].toInt();
            if (id > 0 && id != skip && !c.contains("peer"))
                return id;
        }
        return 0;
    }
    void readChannels(const Object& event) {
        channels = event["channels"].toArray();
        // An empty array means all rooms were deleted. Only legacy servers omit the field.
        channelManagement = event["voiceRooms"].isArray();
        voiceRooms = channelManagement ? event["voiceRooms"].toArray()
                                       : Array{Object{{"id", -1}, {"name", "Гостиная"}},
                                               Object{{"id", -2}, {"name", "В игре"}}};
        const int call = room ? room : pending;
        if (call < 0 && find(voiceRooms, call).isEmpty()) {
            leave();
            notice("Голосовой канал удалён. Звонок завершён.");
        } else if (call) {
            drawCall();
        }
    }
    bool admin() const { return user(me)["role"] == "owner" || user(me)["role"] == "admin"; }
    QString readKey(int id) const {
        return "read/" +
               QString::fromLatin1(
                   QCryptographicHash::hash(net.origin().toUtf8(), QCryptographicHash::Sha256).toHex()) +
               "/" + QString::number(me) + "/" + QString::number(id);
    }
    void notice(QString text) {
        if (pages->currentIndex() == 0) {
            warning->setText(text);
            submit->setEnabled(true);
            return;
        }
        toast->setText(text);
        toast->show();
        toastTimer.start(4500);
    }
    void setMode(bool signup) {
        registration = signup;
        code->setVisible(signup);
        submit->setText(signup ? "Создать аккаунт" : "Войти");
        mode->setText(signup ? "Уже есть аккаунт? Войти" : "У меня есть приглашение");
        password->setPlaceholderText(signup ? "Пароль от 8 символов" : "Пароль");
        warning->clear();
    }
    QWidget* loginPage() {
        auto w = box("landing");
        auto split = row(w);
        auto art = new Night;
        auto left = col(art, 44, 48, 14);
        auto brand = box();
        auto line = row(brand, 0, 0, 11);
        auto logo = label("");
        logo->setPixmap(QIcon(":/logo.svg").pixmap(46, 46));
        line->addWidget(logo);
        line->addWidget(label("Доскорд", 29, "#ffffff", 750));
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
    void buildSidebar(QHBoxLayout* root) {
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
        serverTitle = label("", 16, "#ffffff", 700);
        h->addWidget(serverTitle, 1);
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
        audience = label("", 12, green, 600);
        audience->hide();
        v->addWidget(audience);
        screenStatus = label("Вы показываете экран", 12, green, 600);
        screenStatus->setToolTip("Качество можно изменить в настройках «Звук и видео». Чтобы завершить "
                                 "показ, нажмите на значок монитора.");
        screenStatus->hide();
        v->addWidget(screenStatus);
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
                media.settings(this);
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
    void buildCenter(QHBoxLayout* root) {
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
    void buildChat() {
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
        connect(pane, &MessagePane::banRequested, this, &Window::chooseBan);
        connect(pane, &MessagePane::download, &net, &Transport::download);
        connect(pane, &MessagePane::upload, &net, &Transport::upload);
        connect(&net, &Transport::uploaded, pane, &MessagePane::uploaded);
    }
    void chooseBan() {
        if (!online || !admin())
            return;
        if (!channelManagement)
            return notice("Для блокировки участников обновите сервер.");
        auto dialog = new QDialog(this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setObjectName("banPicker");
        dialog->setWindowTitle("Керсер · Модерация");
        dialog->setFixedWidth(410);
        dialog->setStyleSheet(R"(
            #banPicker {background:#202127;}
            #banPicker QListWidget {background:#18191f; border:1px solid #363640; border-radius:9px; padding:4px;}
            #banPicker QListWidget::item {padding:6px; border-radius:6px;}
            #banPicker QListWidget::item:hover {background:#2c2d37;}
            #banPicker QListWidget::item:selected {background:#403856; color:white;}
            #banConfirm {background:#b43451; color:white; border:0; border-radius:8px; padding:0 16px; font-weight:600;}
            #banConfirm:disabled {background:#42343f; color:#aa939c;}
            #banConfirm:hover:enabled {background:#c73b5a;}
        )");
        auto layout = col(dialog, 20, 20, 12);
        auto heading = box();
        auto title = row(heading, 0, 0, 8);
        auto mark = label("");
        mark->setPixmap(icon("shield", accent, 22).pixmap(22, 22));
        title->addWidget(mark);
        title->addWidget(label("Керсер", 16, accent, 700), 1);
        layout->addWidget(heading);
        layout->addWidget(label("Кого заблокировать?", 21, "#ffffff", 700));
        layout->addWidget(label("Выберите участника сервера", 13, weak));
        auto list = new QListWidget;
        list->setIconSize(QSize(30, 30));
        for (auto v : users) {
            const auto u = v.toObject();
            const auto id = u["id"].toInt();
            if (!canBan(id) || u["banned"].toBool())
                continue;
            auto item =
                new QListWidgetItem(QIcon(avatar(u, 30)), u["name"].toString() + "  ·  " + roleName(u), list);
            item->setData(Qt::UserRole, id);
            item->setSizeHint(QSize(300, 47));
        }
        list->setFixedHeight(12 + 47 * std::clamp(list->count(), 1, 6));
        layout->addWidget(list);
        if (!list->count()) {
            list->hide();
            layout->addWidget(label("Нет доступных участников", 14, weak));
        }
        auto bottom = box();
        auto buttons = row(bottom, 0, 0, 16);
        auto cancel = action("Отмена", "link");
        auto next = action("Продолжить", "banConfirm");
        next->setEnabled(false);
        next->setAutoDefault(false);
        cancel->setDefault(true);
        buttons->addStretch();
        buttons->addWidget(cancel);
        buttons->addWidget(next);
        layout->addWidget(bottom);
        connect(list, &QListWidget::itemSelectionChanged, dialog,
                [list, next] { next->setEnabled(!list->selectedItems().isEmpty()); });
        connect(cancel, &QPushButton::clicked, dialog, &QDialog::reject);
        connect(&net, &Transport::signedOut, dialog, &QDialog::reject);
        connect(&net, &Transport::disconnected, dialog, &QDialog::reject);
        connect(next, &QPushButton::clicked, dialog, [this, dialog, list] {
            if (list->selectedItems().isEmpty())
                return;
            const int id = list->selectedItems().first()->data(Qt::UserRole).toInt();
            dialog->accept();
            if (online && canBan(id) && !user(id)["banned"].toBool())
                changeBan(id, true);
            else
                notice("Участник больше недоступен для блокировки.");
        });
        dialog->open();
    }
    void resizeMembers() {
        if (!members)
            return;
        members->setVisible(memberPanel && width() >= 955);
        peopleButton->setIcon(icon("users", members->isHidden() ? weak : accent));
        peopleButton->setVisible(width() >= 955);
    }
    void resizeEvent(QResizeEvent* e) override {
        QWidget::resizeEvent(e);
        resizeMembers();
    }
    bool confirmRemoval(QString title, QString text, QString verb) {
        QMessageBox dialog(this);
        dialog.setWindowTitle(title);
        dialog.setTextFormat(Qt::PlainText);
        dialog.setText(text);
        auto cancel = dialog.addButton("Отмена", QMessageBox::RejectRole);
        auto accept = dialog.addButton(verb, QMessageBox::DestructiveRole);
        dialog.setDefaultButton(cancel);
        dialog.setEscapeButton(cancel);
        const auto origin = net.origin();
        const int account = me;
        dialog.exec();
        return dialog.clickedButton() == accept && online && me == account && net.origin() == origin;
    }
    bool canBan(int id) const {
        const auto other = user(id);
        return channelManagement && id != me && !other.isEmpty() &&
               (user(me)["role"] == "owner" || (user(me)["role"] == "admin" && other["role"] == "member"));
    }
    void changeBan(int id, bool ban) {
        const auto other = user(id);
        if (!canBan(id) || other["banned"].toBool() == ban)
            return;
        if (ban && !confirmRemoval("Заблокировать участника?",
                                   QString("«%1» потеряет доступ к серверу. Вы сможете снять блокировку "
                                           "в списке участников.")
                                       .arg(other["name"].toString()),
                                   "Заблокировать"))
            return;
        if (canBan(id) && user(id)["banned"].toBool() != ban &&
            !net.send({{"type", "ban"}, {"id", id}, {"banned", ban}}))
            notice("Нет связи с сервером. Повторите после подключения.");
    }
    void profileMenu(int id, QPoint pos) {
        const auto other = user(id);
        if (other.isEmpty())
            return;
        const bool banned = other["banned"].toBool();
        const bool promote = other["role"] != "admin";
        const auto origin = net.origin();
        const int account = me;
        QMenu menu(this);
        menu.addAction(roleName(other))->setEnabled(false);
        QAction *dm = nullptr, *role = nullptr, *block = nullptr;
        if (id != me && !banned) {
            dm = menu.addAction(icon("message-circle"), "Написать лично");
            if (user(me)["role"] == "owner") {
                menu.addSeparator();
                role = menu.addAction(icon("shield"),
                                      promote ? "Назначить администратором" : "Снять роль администратора");
            }
        }
        if (canBan(id)) {
            menu.addSeparator();
            block = menu.addAction(icon(banned ? "shield-check" : "lock", banned ? green : red),
                                   banned ? "Разблокировать" : "Заблокировать на сервере");
        }
        auto picked = menu.exec(pos);
        if (!picked || !online || me != account || net.origin() != origin || user(id).isEmpty())
            return;
        if (picked == block)
            changeBan(id, !banned);
        else if (picked == dm && !user(id)["banned"].toBool())
            net.send({{"type", "dm"}, {"id", id}});
        else if (picked == role && user(me)["role"] == "owner" && !user(id)["banned"].toBool() &&
                 user(id)["role"] == other["role"])
            net.send({{"type", "role"}, {"id", id}, {"role", promote ? "admin" : "member"}});
    }
    void drawMembers() {
        clear(memberList);
        Array present, absent, blocked;
        for (auto v : users) {
            const auto u = v.toObject();
            if (u["banned"].toBool()) {
                if (admin())
                    blocked.append(u);
            } else {
                (u["online"].toBool() ? present : absent).append(u);
            }
        }
        memberCount->setText(
            QString("В сети  %1 из %2").arg(present.size()).arg(present.size() + absent.size()));
        for (auto group : {&present, &absent, &blocked}) {
            if (group->isEmpty())
                continue;
            const bool active = group == &present, banned = group == &blocked;
            if (!active) {
                memberList->addSpacing(13);
                memberList->addWidget(label(banned ? "   ЗАБЛОКИРОВАНЫ" : "   НЕ В СЕТИ", 11, weak, 600));
            }
            for (auto v : *group) {
                auto u = v.toObject();
                int id = u["id"].toInt();
                auto b = new QPushButton;
                b->setObjectName("person");
                b->setFixedHeight(51);
                b->setCursor(Qt::PointingHandCursor);
                auto l = row(b, 7, 3, 8);
                l->addWidget(face(u, 35));
                auto text = box();
                auto stack = col(text, 0, 0, 2);
                auto name = label("", 14, active ? "#f2f1f8" : "#9395a5", 550);
                truncate(name, u["name"].toString(), 117);
                stack->addWidget(name);
                auto what = banned                 ? "Заблокирован"
                            : u["screen"].toBool() ? "Показывает экран"
                            : u["voice"].toBool()  ? "В разговоре"
                                                   : roleName(u);
                stack->addWidget(label(what, 11, banned ? red : u["voice"].toBool() ? green : weak));
                l->addWidget(text, 1);
                if (u["role"] != "member") {
                    auto badge = label("");
                    const bool owner = u["role"] == "owner";
                    badge->setPixmap(
                        icon(owner ? "crown" : "shield", owner ? "#eac880" : accent, 15).pixmap(15, 15));
                    l->addWidget(badge);
                }
                for (auto child : b->findChildren<QWidget*>())
                    child->setAttribute(Qt::WA_TransparentForMouseEvents);
                b->setAccessibleName(u["name"].toString());
                b->setToolTip(banned     ? "Открыть меню участника"
                              : id == me ? "Ваш профиль"
                                         : "Написать лично · Правая кнопка для меню");
                connect(b, &QPushButton::clicked, this, [this, b, id] {
                    if (id == me || user(id)["banned"].toBool())
                        profileMenu(id, b->mapToGlobal(QPoint(0, 35)));
                    else
                        net.send({{"type", "dm"}, {"id", id}});
                });
                b->setContextMenuPolicy(Qt::CustomContextMenu);
                connect(b, &QWidget::customContextMenuRequested, this,
                        [this, b, id](QPoint p) { profileMenu(id, b->mapToGlobal(p)); });
                memberList->addWidget(b);
            }
        }
        memberList->addStretch();
    }
    bool editableChannel(int id) const {
        if (!channelManagement || !admin() || !id)
            return false;
        const auto c = id < 0 ? find(voiceRooms, id) : channel(id);
        return !c.isEmpty() && !c.contains("peer");
    }
    bool deletableChannel(int id) const { return editableChannel(id) && (id < 0 || firstPublic(id)); }
    void channelEditor(bool voice, int id = 0) {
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
            if (!online || me != account || net.origin() != origin || !admin() ||
                (voice && !channelManagement) || (id && (!editableChannel(id) || roomName(id) != before)))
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
    void channelMenu(QPushButton* button, int id) {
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
    void section(QString title, QWidget* extra = nullptr) {
        auto w = box();
        auto r = row(w, 8, 2, 0);
        w->setFixedHeight(31);
        r->addWidget(label(title, 11, "#9799a9", 650), 1);
        if (extra)
            r->addWidget(extra);
        channelList->addWidget(w);
    }
    QPushButton* nav(QString title, QIcon mark, bool selected, bool hot = false) {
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
    bool activeScreen(int id) const {
        const auto peer = user(id);
        return room && id > 0 && id != me && peer["room"].toInt() == room && peer["screen"].toBool();
    }

    void updateStreamSound() {
        const bool available = watching && user(watching)["screenAudio"].toBool() && !deaf;
        media.setStreamSource(available ? watching : 0);
        const int volume = streamVolume->value();
        const auto hint = !available ? (deaf ? QString("Звук звонка отключён") : QString("Показ без звука"))
                          : volume   ? QString("Отключить звук демонстрации · %1%").arg(volume)
                                     : QString("Включить звук демонстрации");
        streamMute->setToolTip(hint);
        streamMute->setAccessibleName(hint);
        streamMute->setIcon(icon(available && volume ? "volume-2" : "headphone-off", weak, 17));
        streamMute->setEnabled(available);
        streamVolume->setVisible(available);
        streamVolume->setToolTip(QString("Громкость демонстрации · %1%").arg(volume));
    }
    // Stop painting immediately, even if a packet or decoder job is still in flight.
    void resetWatch() {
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

    void watchScreen(int id) {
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

    QPushButton* watchAction(const Object& peer, bool direct = false) {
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
        const auto title =
            (selected ? "Выйти из просмотра · " : "Смотреть экран · ") + peer["name"].toString();
        button->setAccessibleName(title);
        button->setToolTip(title.toHtmlEscaped());
        connect(button, &QPushButton::clicked, this, [this, id, selected] {
            if (selected == (watching == id))
                watchScreen(selected ? 0 : id);
        });
        return button;
    }

    void drawChannels() {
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
        addButton = tool("plus", "Создать текстовый канал", weak, 26, 17);
        addButton->setVisible(admin());
        connect(addButton, &QToolButton::clicked, this, [this] { channelEditor(false); });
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
            auto b = nav(ch["name"].toString(), QIcon(avatar(user(ch["peer"].toInt()), 22)), current == id,
                         unread.contains(id));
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
    void select(int id) {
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
        setWindowTitle(chatTitle->text() + "  ·  " + serverName + "  ·  Доскорд");
        pane->openChannel(ch);
        drawChannels();
    }

    void updatePeople(Array all) {
        const auto old = users;
        users = all;
        // A host can stop during a switch. Cancel the previous server subscription
        // too, even if the updated roster arrives before the failed watch reply.
        if (watching && !activeScreen(watching))
            watchScreen(0);
        // Only actual viewers participate in codec negotiation on a watch-aware server.
        if (room) {
            const auto self = user(me);
            bool hd = self["room"].toInt() == room && self["screenHD"].toBool();
            bool vp8 = self["screenVP8"].toBool();
            bool h264 = self["screenH264"].toBool();
            bool newViewer = false;
            const auto viewers = self["screenViewers"].toArray();
            const auto before = find(old, me)["screenViewers"].toArray();
            for (const auto& item : users) {
                const auto peer = item.toObject();
                if (peer["room"].toInt() != room || peer["id"].toInt() == me)
                    continue;
                if (screenWatch && !viewers.contains(peer["id"]))
                    continue;
                hd = hd && peer["screenHD"].toBool();
                vp8 = vp8 && peer["screenVP8"].toBool();
                h264 = h264 && peer["screenH264"].toBool();
                if (screenWatch ? !before.contains(peer["id"])
                                : find(old, peer["id"].toInt())["room"].toInt() != room)
                    newViewer = true;
            }
            const bool confirmed = self["room"].toInt() == room && self["screen"].toBool();
            media.setScreenPeers(hd, confirmed, newViewer, vp8, !screenWatch || !viewers.isEmpty(), h264);
            media.shareAudio(confirmed && screenAudio && videoOn[2] && sendSound->isChecked() &&
                             self["screenAudio"].toBool() && !deaf && !viewers.isEmpty());
            if (confirmed && screenWatch) {
                audience->setText(viewers.isEmpty() ? "В эфире · Нет зрителей"
                                                    : QString("В эфире · Смотрят %1").arg(viewers.size()));
                QStringList names;
                for (const auto& id : viewers)
                    names << user(id.toInt())["name"].toString();
                audience->setToolTip(names.join(", ").toHtmlEscaped());
                if (newViewer && before.isEmpty())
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
    void notification(QString title, QString body) {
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
    void receive(Object event) {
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
            screenWatch = event["screenWatch"].toBool();
            screenAudio = event["screenAudio"].toBool();
            serverName = event["name"].toString();
            truncate(serverTitle, serverName, 124);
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
        } else if (type == "users")
            updatePeople(event["users"].toArray());
        else if (type == "channels") {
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
    void join(int id) {
        if ((!online) || !id || id == room || pending)
            return;
        if (room)
            leave();
        pending = id;
        drawCall();
        media.start();
    }
    void leave() {
        resetWatch();
        bool wasInCall = room != 0;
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
    void syncVoice() {
        if (room && online) {
            if (!net.send({{"type", "voice"},
                           {"active", true},
                           {"room", room},
                           {"deaf", deaf},
                           {"muted", muted},
                           {"camera", videoOn[1]},
                           {"screenHD", true},
                           {"screenVP8", true},
                           {"screenH264", screen::canDecodeH264()},
                           {"screenAudio", screenAudio && videoOn[2] && sendSound->isChecked() && !deaf},
                           {"screen", videoOn[2]}})) {
                leave();
                notice("Не удалось подключиться к звонку.");
            }
        }
        drawCall();
    }
    void drawCall() {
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
        set(deafen, deaf ? "headphone-off" : "headphones",
            deaf ? "Включить звук" : "Отключить звук и микрофон", deaf ? red : weak, room);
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
    void toggleVideo(int kind) {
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
            media.startScreen(this);
    }
    void arrange() {
        while (auto it = videos->takeAt(0))
            delete it;
        int n = 0, columns = tiles.size() > 4 ? 3 : tiles.size() > 1 ? 2 : 1;
        for (auto t : tiles) {
            videos->addWidget(t, n / columns, n % columns);
            n++;
        }
        videoBox->setVisible(!tiles.isEmpty());
    }
    void removeTile(int id, int kind) {
        if (auto t = tiles.take(qint64(id) * 3 + kind)) {
            t->hide();
            t->deleteLater();
            arrange();
        }
    }
    void display(int id, int kind, QImage image) {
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
            if (kind == 2) {
                watchTimer.stop();
                watchTitle->setText("Экран · " + peer["name"].toString());
            }
            tile = new Tile(user(id)["name"].toString() + (kind == 2 ? " · Экран" : ""));
            arrange();
        }
        tile->setImage(image);
    }
    void connectSignals() {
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
            setWindowTitle("Доскорд");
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
        connect(&media, &Media::viewerRate, this,
                [this](int sender, int received, int decoded, QString codec) {
                    if (watching != sender)
                        return;
                    const auto info = QString("%1 · Получено %2 к/с · Декодировано %3 к/с")
                                          .arg(codec)
                                          .arg(received)
                                          .arg(decoded);
                    watchTitle->setToolTip(info);
                    if (auto* tile = tiles.value(qint64(sender) * 3 + 2))
                        tile->setStreamInfo(info);
                });
        connect(&media, &Media::frame, this, &Window::display);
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

  public:
    Window() {
        setObjectName("app");
        setWindowTitle("Доскорд");
        setMinimumSize(820, 570);
        resize(1180, 754);
        auto palette = qApp->palette();
        palette.setColor(QPalette::Window, QColor("#202127"));
        palette.setColor(QPalette::WindowText, QColor("#f1f1f5"));
        palette.setColor(QPalette::Text, QColor("#f1f1f5"));
        palette.setColor(QPalette::Button, QColor("#30313a"));
        palette.setColor(QPalette::ButtonText, QColor("#f1f1f5"));
        palette.setColor(QPalette::Base, QColor("#18191e"));
        palette.setColor(QPalette::PlaceholderText, QColor("#989aa9"));
        palette.setColor(QPalette::Highlight, QColor("#6b57ad"));
        palette.setColor(QPalette::HighlightedText, Qt::white);
        qApp->setPalette(palette);
        qApp->setStyleSheet(R"(
            QToolTip {color:#eeeeff; background:#14141b; padding:5px; border:1px solid #494859;}
            QMenu {background:#15161c; color:#f1f1f5; border:1px solid #393a45; padding:6px; border-radius:9px}
            QMenu::item{padding:9px 16px 9px 27px; border-radius:5px}
            QMenu::item:selected {background:#39344c}
            QMenu::item:disabled {color:#a7a5b7}
            QMenu::separator {height:1px; background:#393a44; margin:4px}
            QScrollBar:vertical {background:transparent; width:6px; margin:0;}
            QScrollBar::handle:vertical {background:#40414b; border-radius:3px; min-height:22px;}
            QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical {height:0;}
            QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical {background:none;}
            #landing {background:#1b1b23;}
            #landing QLineEdit {color:#f3f2ff; background:#262731; border:1px solid #3b3c49; border-radius:10px; padding:0 12px;}
            #landing QLineEdit:focus {border:1px solid #b29aff;}
            #primary {color:#221d31; background:#b19cff; border-radius:10px; font-size:15px; font-weight:650;}
            #primary:hover {background:#c2b1ff;} #primary:disabled {background:#74698e;}
            #link {color:#b6a4ff; border:none; background:none;} #link:hover {color:#d8cdff;}
            #side {background:#191a20;} #self {background:#15161c;}
            #head {border-bottom:1px solid #32333d;} #center {background:#202127;}
            #voice,#ring {background:#1e2c2d;} #video {background:#13141a;}
            #watchBar {background:#191920;}
            #systemSound {font-size:12px; color:#d5e8e5; spacing:6px; padding:3px 0;}
            #systemSound:disabled {color:#839490;}
            #streamVolume::groove:horizontal {height:4px; background:#494855; border-radius:2px;}
            #streamVolume::sub-page:horizontal {background:#ad9bff; border-radius:2px;}
            #streamVolume::handle:horizontal {background:#e2dbff; width:12px; margin:-4px 0; border-radius:6px;}
            #watchStream,#leaveStream,#stopWatching {border:none; border-radius:7px; padding:0 7px; font-weight:600; font-size:12px;}
            #watchStream {background:#ab3453; color:white;}
            #watchStream:hover {background:#c43b5f;}
            #watchStream:disabled {background:#49323d; color:#b5a3ab;}
            #leaveStream,#stopWatching {color:#ebebf4; background:#393748;}
            #leaveStream:hover,#stopWatching:hover {background:#544c65;}
            #tool {border:none; border-radius:8px; background:transparent;}
            #tool:hover {background:#393a46;}
            #voice #tool {background:#29393a;} #voice #tool:hover {background:#3c494b;}
            #person,#nav,#selected,#hot {border:none; border-radius:8px; background:transparent; text-align:left; color:#aeb0bf;}
            #nav,#selected,#hot {padding-left:10px; font-size:14px; font-weight:500;}
            #hot {color:#ffffff;font-weight:650;}
            #person:hover,#nav:hover,#hot:hover {background:#272831; color:#f1f1f5;}
            #selected {background:#383248; color:#e4daff; font-weight:650;}
        )");
        updates = new Updater(this, [this] { return room != 0 || pending != 0 || ring != 0; });
        pages = new QStackedLayout(this);
        pages->setContentsMargins(0, 0, 0, 0);
        pages->addWidget(loginPage());
        mainPage = box();
        auto root = row(mainPage);
        buildSidebar(root);
        buildCenter(root);
        pages->addWidget(mainPage);
        connectSignals();
        resizeMembers();
        notices = QSettings().value("notices", true).toBool();
        if (QSystemTrayIcon::isSystemTrayAvailable()) {
            tray.setIcon(qApp->windowIcon());
            tray.setToolTip("Доскорд");
            tray.show();
        }
        new QShortcut(QKeySequence::Find, this, [this] {
            if (pane)
                pane->search();
        });
        new QShortcut(QKeySequence("Ctrl+Shift+M"), this, [this] {
            if (room && mic->isEnabled())
                mic->click();
        });
        new QShortcut(QKeySequence("Ctrl+Shift+D"), this, [this] {
            if (room)
                deafen->click();
        });
        if (QSettings().contains("lastServer")) {
            submit->setEnabled(false);
            net.resume(address->text());
        }
    }
    ~Window() override {
        media.disconnect(this);
        net.disconnect(this);
        media.stop();
    }
};
} // namespace
QWidget* createWindow() {
    return new Window;
}
