#pragma once
#include "ui/detail/widgets.hpp"
#include "application/media.hpp"
#include "network/transport.hpp"
#include "ui/messages.hpp"
#include "updates/updater.hpp"
namespace ui {
class Window : public QWidget {
    Q_OBJECT
    friend struct WatchTest;
    Transport net;
    Media media;
    QStackedLayout* pages;
    QLineEdit *address, *nickname, *password, *code;
    QLabel *warning, *chatTitle, *chatIcon, *memberCount, *ownName, *ownPic, *status, *voiceTitle,
        *voiceSubtitle, *screenStatus, *toast, *incomingText;
    QToolButton *inviteButton, *peopleButton, *callButton, *mic, *deafen, *camera, *share, *hang;
    QPushButton *submit, *mode;
    QWidget *mainPage, *sidebar, *members = nullptr, *voicePanel, *videoBox, *incoming;
    QVBoxLayout *channelList, *memberList;
    QGridLayout* videos;
    MessagePane* pane = nullptr;
    QVBoxLayout* center;
    QMap<qint64, Tile*> tiles;
    QMap<int, QLabel*> voiceFaces;
    QHash<int, int> lastPeerVolumes;
    QSet<int> speaking;
    QSet<int> unread;
    QTimer toastTimer, ringTimer, watchTimer;
    QWidget *watchBar, *privateWatch;
    QLabel *watchTitle, *audience;
    QWidget* broadcastInfo;
    Preview* screenPreview;
    QToolButton* previewToggle;
    bool showPreview = true;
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
    Object find(const Array& array, int id) const;
    Object user(int id) const;
    Object channel(int id) const;
    QString roomName(int id) const;
    int firstPublic(int skip = 0) const;
    void readChannels(const Object& event);
    bool admin() const;
    QString readKey(int id) const;
    QString peerVolumeGroup() const;
    QString lastPeerVolumeGroup() const;
    int lastPeerVolume(int id) const;
    void loadPeerVolumes();
    void setPeerVolume(int id, int percent);
    void notice(QString text);
    void setMode(bool signup);
    QWidget* loginPage();
    void buildSidebar(QHBoxLayout* root);
    void buildCenter(QHBoxLayout* root);
    void buildChat();
    void chooseBan();
    void resizeMembers();
    void resizeEvent(QResizeEvent* e) override;
    bool confirmRemoval(QString title, QString text, QString verb);
    bool canBan(int id) const;
    void changeBan(int id, bool ban);
    void profileMenu(int id, QPoint pos);
    void drawMembers();
    bool editableChannel(int id) const;
    bool deletableChannel(int id) const;
    void channelEditor(bool voice, int id = 0);
    void channelMenu(QPushButton* button, int id);
    void section(QString title, QWidget* extra = nullptr);
    QPushButton* nav(QString title, QIcon mark, bool selected, bool hot = false);
    bool activeScreen(int id) const;

    void updateStreamSound();
    void toggleStreamMute();
    // Stop painting immediately, even if a packet or decoder job is still in flight.
    void resetWatch();

    void watchScreen(int id);

    QPushButton* watchAction(const Object& peer, bool direct = false);

    void drawChannels();
    void select(int id);

    void updatePeople(Array all);
    void notification(QString title, QString body);
    void receive(Object event);
    void join(int id);
    void leave();
    void syncVoice();
    void drawCall();
    void pickSource(int profile);
    void mediaSettings();
    void toggleVideo(int kind);
    void arrange();
    void removeTile(int id, int kind);
    void display(int id, int kind, QImage image);
#ifdef Q_OS_MACOS
    enum class VideoTransition { Idle, Entering, Leaving };
    QPointer<Tile> fullscreenVideo;
    Qt::WindowStates beforeVideo;
    VideoTransition videoTransition = VideoTransition::Idle;
    QTimer videoDeadline;
    void showVideoPage(Tile* page);
    void syncVideoWindow();
    void finishVideoTransition();
    bool eventFilter(QObject* watched, QEvent* event) override;
#endif
    void connectSignals();

  public:
    Window();
    ~Window() override;

  signals:
    void soundRequested(Media::Cue cue);
};
} // namespace ui
