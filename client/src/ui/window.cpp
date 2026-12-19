#include "ui/window.hpp"
#include "ui/detail/window.hpp"
#include "ui/icons.hpp"
#include "app/version.hpp"
#include <QtEndian>
namespace ui {
Object Window::find(const Array& array, int id) const {
    for (auto v : array)
        if (v.toObject()["id"].toInt() == id)
            return v.toObject();
    return {};
}

Object Window::user(int id) const {
    return find(users, id);
}

Object Window::channel(int id) const {
    return find(channels, id);
}

QString Window::roomName(int id) const {
    return (id < 0 ? find(voiceRooms, id) : channel(id))["name"].toString();
}

int Window::firstPublic(int skip) const {
    for (auto v : channels) {
        const auto c = v.toObject();
        const int id = c["id"].toInt();
        if (id > 0 && id != skip && !c.contains("peer"))
            return id;
    }
    return 0;
}

void Window::readChannels(const Object& event) {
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

bool Window::admin() const {
    return user(me)["role"] == "owner" || user(me)["role"] == "admin";
}

QString Window::readKey(int id) const {
    return "read/" +
           QString::fromLatin1(
               QCryptographicHash::hash(net.origin().toUtf8(), QCryptographicHash::Sha256).toHex()) +
           "/" + QString::number(me) + "/" + QString::number(id);
}

QString Window::peerVolumeGroup() const {
    return "peerVolume/" +
           QString::fromLatin1(
               QCryptographicHash::hash(net.origin().toUtf8(), QCryptographicHash::Sha256).toHex()) +
           "/" + QString::number(me);
}

QString Window::lastPeerVolumeGroup() const {
    return "peerVolumeLast/" +
           QString::fromLatin1(
               QCryptographicHash::hash(net.origin().toUtf8(), QCryptographicHash::Sha256).toHex()) +
           "/" + QString::number(me);
}

int Window::lastPeerVolume(int id) const {
    return std::clamp(lastPeerVolumes.value(id, 100), 1, 200);
}

void Window::loadPeerVolumes() {
    media.clearPeerVolumes();
    lastPeerVolumes.clear();
    if (!online || !me || net.origin().isEmpty())
        return;
    QSettings settings;
    settings.beginGroup(peerVolumeGroup());
    for (const auto& key : settings.childKeys()) {
        bool ok = false;
        const int id = key.toInt(&ok);
        if (ok && id > 0 && id != me) {
            const int value = std::clamp(settings.value(key, 100).toInt(), 0, 200);
            media.setPeerVolume(id, value);
            if (value > 0 && value != 100)
                lastPeerVolumes[id] = value;
        }
    }
    settings.endGroup();
    settings.beginGroup(lastPeerVolumeGroup());
    for (const auto& key : settings.childKeys()) {
        bool ok = false;
        const int id = key.toInt(&ok);
        if (ok && id > 0 && id != me) {
            const int value = settings.value(key, 100).toInt();
            if (value > 0) {
                const int clamped = std::clamp(value, 1, 200);
                if (clamped == 100)
                    lastPeerVolumes.remove(id);
                else
                    lastPeerVolumes[id] = clamped;
            }
        }
    }
    settings.endGroup();
}

void Window::setPeerVolume(int id, int percent) {
    if (!online || !me || net.origin().isEmpty() || id <= 0 || id == me)
        return;
    percent = std::clamp(percent, 0, 200);
    media.setPeerVolume(id, percent);
    QSettings settings;
    const QString key = peerVolumeGroup() + "/" + QString::number(id);
    if (percent == 100)
        settings.remove(key);
    else
        settings.setValue(key, percent);
    if (percent > 0) {
        const QString lastKey = lastPeerVolumeGroup() + "/" + QString::number(id);
        if (percent == 100) {
            lastPeerVolumes.remove(id);
            settings.remove(lastKey);
        } else {
            lastPeerVolumes[id] = percent;
            settings.setValue(lastKey, percent);
        }
    }
}

void Window::notice(QString text) {
    if (pages->currentIndex() == 0) {
        warning->setText(text);
        submit->setEnabled(true);
        return;
    }
    toast->setText(text);
    toast->show();
    toastTimer.start(4500);
}

Window::Window() {
    setObjectName("app");
    setWindowTitle(QApplication::applicationDisplayName());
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
            #streamControlPill {background:rgba(18, 19, 26, 220); border:1px solid rgba(255, 255, 255, 26); border-radius:11px;}
            #streamTileMute,#streamTileFullscreen {border:none; border-radius:8px; background:transparent;}
            #streamTileMute:hover,#streamTileFullscreen:hover {background:rgba(255, 255, 255, 28);}
            #streamTileMute:pressed,#streamTileFullscreen:pressed {background:rgba(255, 255, 255, 42);}
            #streamTileMute:disabled {background:transparent;}
            #streamTileMute[muted="true"] {background:rgba(255, 130, 142, 42);}
            #streamTileMute[muted="true"]:hover {background:rgba(255, 130, 142, 66);}
            #systemSound {font-size:12px; color:#d5e8e5; spacing:6px; padding:3px 0;}
            #systemSound:disabled {color:#839490;}
            #streamVolume::groove:horizontal,#peerVolume::groove:horizontal {height:4px; background:#494855; border-radius:2px;}
            #streamVolume::sub-page:horizontal,#peerVolume::sub-page:horizontal {background:#ad9bff; border-radius:2px;}
            #streamVolume::handle:horizontal,#peerVolume::handle:horizontal {background:#e2dbff; width:12px; margin:-4px 0; border-radius:6px;}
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

Window::~Window() {
    media.disconnect(this);
    net.disconnect(this);
    media.stop();
}

} // namespace ui
QWidget* createWindow() {
    return new ui::Window;
}
