#include "ui/detail/widgets.hpp"
#include "ui/icons.hpp"
#include <QSvgRenderer>
#include <cmath>
namespace ui {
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
QWidget* box(QString name) {
    auto w = new QFrame;
    w->setObjectName(name);
    w->setFrameShape(QFrame::NoFrame);
    return w;
}
QHBoxLayout* row(QWidget* w, int x, int y, int spacing) {
    return buildLayout<QHBoxLayout>(w, x, y, spacing);
}
QVBoxLayout* col(QWidget* w, int x, int y, int spacing) {
    return buildLayout<QVBoxLayout>(w, x, y, spacing);
}
QLabel* label(QString s, int size, QString ink, int weight) {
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
QToolButton* tool(QString iconName, QString title, QString ink, int width, int size) {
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
QPushButton* action(QString title, QString style) {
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
QPixmap avatar(Object user, int size, bool speaking, bool onlineDot) {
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
QLabel* face(Object user, int size, bool talking, bool dot) {
    auto l = label("");
    l->setPixmap(avatar(user, size, talking, dot));
    l->setFixedSize(size, size);
    return l;
}

void Night::paintEvent(QPaintEvent*) {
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

Tile::Tile(QString title, bool stream, bool fullscreen)
    : title(std::move(title)), stream(stream), fullscreen(fullscreen) {
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setMinimumSize(44, 40);

    controlPill = box("streamControlPill");
    controlPill->setParent(this);
    auto* bar = row(controlPill, fullscreen ? 8 : 5, fullscreen ? 6 : 4, fullscreen ? 6 : 4);
    const int buttonSize = fullscreen ? 38 : 30;
    const int iconSize = fullscreen ? 19 : 16;

    if (stream) {
        muteButton = tool("headphone-off", "Показ без звука", weak, buttonSize, iconSize);
        muteButton->setObjectName("streamTileMute");
        muteButton->setEnabled(false);
        connect(muteButton, &QToolButton::clicked, this, [this] {
            if (onMuteToggle)
                onMuteToggle();
        });
        bar->addWidget(muteButton);
    }

    const QString fsTitle = fullscreen ? "Выйти из полноэкранного режима" : "Войти в полноэкранный режим";
    fullscreenButton = tool(fullscreen ? "minimize" : "maximize", fsTitle, "#f1f1f5", buttonSize, iconSize);
    fullscreenButton->setObjectName("streamTileFullscreen");
    connect(fullscreenButton, &QToolButton::clicked, this, [this] {
        if (this->fullscreen)
            close();
        else
            openFullscreen();
    });
    bar->addWidget(fullscreenButton);

    if (fullscreen) {
        setMouseTracking(true);
        controlPill->setMouseTracking(true);
        controlPill->installEventFilter(this);
        if (muteButton) {
            muteButton->setMouseTracking(true);
            muteButton->installEventFilter(this);
        }
        fullscreenButton->setMouseTracking(true);
        fullscreenButton->installEventFilter(this);
        hideTimer.setSingleShot(true);
        connect(&hideTimer, &QTimer::timeout, this, [this] {
            if (controlPill && !controlPill->underMouse()) {
                controlPill->hide();
                update();
            }
        });
        hideTimer.start(2500);
        new QShortcut(QKeySequence(Qt::Key_Escape), this, [this] { close(); });
    }

    updateAudioButton();
    controlPill->show();
    controlPill->raise();
    layoutControls();
}

Tile::~Tile() {
    if (big)
        big->close();
}

void Tile::layoutControls() {
    if (!controlPill)
        return;
    controlPill->adjustSize();
    const int margin = fullscreen ? 18 : 8;
    const QSize size = controlPill->sizeHint();
    controlPill->setGeometry(qMax(margin, width() - size.width() - margin),
                             qMax(margin, height() - size.height() - margin), size.width(), size.height());
}

void Tile::updateAudioButton() {
    if (!muteButton)
        return;
    const QString hint = audioHint.isEmpty() ? QString("Показ без звука") : audioHint;
    const bool activeMuted = audioAvailable && audioMuted;
    const QString iconName = (audioAvailable && !audioMuted) ? "volume-2" : "headphone-off";
    const QString ink = !audioAvailable ? "#7c7e8d" : activeMuted ? red : "#f1f1f5";
    const int iconSize = fullscreen ? 19 : 16;
    muteButton->setEnabled(audioAvailable);
    muteButton->setIcon(icon(iconName, ink, iconSize));
    muteButton->setToolTip(hint);
    muteButton->setAccessibleName(hint);
    if (muteButton->property("muted").toBool() != activeMuted) {
        muteButton->setProperty("muted", activeMuted);
        muteButton->style()->unpolish(muteButton);
        muteButton->style()->polish(muteButton);
    }
}

void Tile::showControls() {
    if (controlPill && !controlPill->isVisible()) {
        controlPill->show();
        layoutControls();
        update();
    }
    if (fullscreen)
        hideTimer.start(2500);
}

void Tile::setStreamInfo(const QString& info) {
    streamInfo = info;
    if (big)
        big->setStreamInfo(info);
    if (stats.isValid() && stats.elapsed() >= 2000 && !newImage) {
        displayedRate = count = 0;
        stats.restart();
        update();
    }
    QString tip = info + "\nОтрисовка " + QString::number(qMax(0, displayedRate)) + " к/с";
    if (fullscreen)
        tip += "\nEsc — выйти из полноэкранного режима";
    setToolTip(tip);
}

void Tile::setAudioState(bool available, bool muted, const QString& hint) {
    audioAvailable = available;
    audioMuted = muted;
    audioHint = hint;
    updateAudioButton();
    if (big)
        big->setAudioState(available, muted, hint);
}

void Tile::setMuteHandler(std::function<void()> handler) {
    onMuteToggle = std::move(handler);
    if (big)
        big->setMuteHandler(onMuteToggle);
}

void Tile::setImage(QImage image) {
    frame = image;
    newImage = true;
    if (big && big->isVisible()) {
        big->setImage(image);
        return;
    }
    update();
}

void Tile::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const int radius = fullscreen ? 0 : 8;
    if (radius > 0) {
        QPainterPath clip;
        clip.addRoundedRect(rect(), radius, radius);
        p.setClipPath(clip);
    }
    p.setBrush(QColor("#101116"));
    p.setPen(Qt::NoPen);
    p.drawRect(rect());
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
    if (!controlPill || !controlPill->isVisible())
        return;

    const int scrimHeight = qMin(height(), fullscreen ? 96 : 68);
    QLinearGradient scrim(0, height() - scrimHeight, 0, height());
    scrim.setColorAt(0.0, QColor(12, 13, 18, 0));
    scrim.setColorAt(1.0, QColor(12, 13, 18, 200));
    p.fillRect(0, height() - scrimHeight, width(), scrimHeight, scrim);

    const int margin = fullscreen ? 18 : 8;
    const int maxBadgeWidth = controlPill->x() - margin - 10;
    if (maxBadgeWidth < 48)
        return;

    QString caption = title;
    if (displayedRate >= 0 && width() >= 370)
        caption += QString("  ·  %1×%2  ·  %3 к/с").arg(frame.width()).arg(frame.height()).arg(displayedRate);
    const int dotSpace = stream ? 14 : 0;
    const int padX = fullscreen ? 12 : 9;
    const QString elided =
        fontMetrics().elidedText(caption, Qt::ElideRight, qMax(10, maxBadgeWidth - padX * 2 - dotSpace));
    const int badgeHeight = fullscreen ? 34 : 26;
    const int badgeWidth =
        qMin(maxBadgeWidth, fontMetrics().horizontalAdvance(elided) + padX * 2 + dotSpace);
    const int badgeY = qMax(margin, controlPill->y() + (controlPill->height() - badgeHeight) / 2);
    const QRect badge(margin, badgeY, badgeWidth, badgeHeight);

    p.setBrush(QColor(18, 19, 26, 215));
    p.setPen(QPen(QColor(255, 255, 255, 26), 1));
    p.drawRoundedRect(badge, 8, 8);
    p.setPen(Qt::NoPen);
    if (stream) {
        p.setBrush(QColor("#e54865"));
        p.drawEllipse(QPointF(badge.left() + padX + 3.5, badge.center().y() + 0.5), 3.5, 3.5);
    }
    p.setPen(QColor("#f1f1f5"));
    const QRect textRect(badge.left() + padX + dotSpace, badge.top(), badge.width() - padX * 2 - dotSpace,
                         badge.height());
    p.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft, elided);
}

void Tile::resizeEvent(QResizeEvent* e) {
    QWidget::resizeEvent(e);
    layoutControls();
}

void Tile::mouseMoveEvent(QMouseEvent* e) {
    QWidget::mouseMoveEvent(e);
    if (fullscreen)
        showControls();
}

bool Tile::eventFilter(QObject* watched, QEvent* event) {
    if (fullscreen && (watched == controlPill || watched == muteButton || watched == fullscreenButton)) {
        if (event->type() == QEvent::Enter || event->type() == QEvent::MouseMove)
            showControls();
        else if (event->type() == QEvent::Leave && watched == controlPill)
            hideTimer.start(2500);
    }
    return QWidget::eventFilter(watched, event);
}

void Tile::openFullscreen() {
    if (!big) {
        big = new Tile(title, stream, true);
        big->setAttribute(Qt::WA_DeleteOnClose);
        connect(big, &QObject::destroyed, this, [this] {
            stats.invalidate();
            count = 0;
            update();
        });
        big->setMuteHandler(onMuteToggle);
        big->setAudioState(audioAvailable, audioMuted, audioHint);
        big->setImage(frame);
        big->setWindowTitle(title);
        if (!streamInfo.isEmpty())
            big->setStreamInfo(streamInfo);
    }
    if (showVideo)
        return showVideo(big);
    big->showFullScreen();
    big->raise();
    big->activateWindow();
}

Preview::Preview() {
    setFixedHeight(122);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setAccessibleName("Предпросмотр вашего показа");
    setToolTip("Уменьшенная копия того, что вы показываете. Зрители получают изображение в выбранном качестве.");
}

void Preview::setImage(QImage image) {
    frame = std::move(image);
    update();
}

void Preview::clear() {
    if (frame.isNull())
        return;
    frame = {};
    update();
}

void Preview::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    QPainterPath clip;
    clip.addRoundedRect(QRectF(rect()), 7, 7);
    p.setClipPath(clip);
    p.fillRect(rect(), QColor("#101116"));
    if (frame.isNull()) {
        p.setPen(QColor(weak));
        p.drawText(rect(), Qt::AlignCenter, "Ожидаем изображение…");
        return;
    }
    QRect target(QPoint(), frame.size().scaled(size(), Qt::KeepAspectRatio));
    target.moveCenter(rect().center());
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    p.drawImage(target, frame);
}

} // namespace ui
