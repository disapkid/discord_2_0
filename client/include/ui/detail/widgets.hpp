#pragma once
#include <QtWidgets>
#include <functional>
namespace ui {

using Object = QJsonObject;
using Array = QJsonArray;
inline const QString accent = "#ad9bff", weak = "#a5a7b5", green = "#53d9a1", red = "#ff828e";
QString color(int id);
QString roleName(Object user);
QString letter(QString s);
QWidget* box(QString name = "");
template <class T> T* buildLayout(QWidget* w, int x, int y, int spacing) {
    auto l = new T(w);
    l->setContentsMargins(x, y, x, y);
    l->setSpacing(spacing);
    return l;
}
QHBoxLayout* row(QWidget* w, int x = 0, int y = 0, int spacing = 0);
QVBoxLayout* col(QWidget* w, int x = 0, int y = 0, int spacing = 0);
QLabel* label(QString s, int size = 14, QString ink = "#f1f1f5", int weight = 400);
void truncate(QLabel* l, QString value, int width);
QToolButton* tool(QString iconName, QString title, QString ink = weak, int width = 34, int size = 19);
QPushButton* action(QString title, QString style = "primary");
QScrollArea* makeScroll(QWidget* w);
void clear(QLayout* l);
QPixmap avatar(Object user, int size = 34, bool speaking = false, bool onlineDot = true);
QLabel* face(Object user, int size = 34, bool talking = false, bool dot = true);
// Draw the landing illustration at the current display scale.
class Night : public QWidget {
  public:
    void paintEvent(QPaintEvent*) override;
};

class Tile : public QWidget {
    QImage frame;
    QString title;
    QPointer<Tile> big;
    QElapsedTimer stats;
    int count = 0, displayedRate = -1;
    bool newImage = false;
    bool stream = false;
    bool fullscreen = false;
    bool audioAvailable = false;
    bool audioMuted = false;
    QString streamInfo;
    QString audioHint;
    std::function<void()> onMuteToggle;
    std::function<void(Tile*)> showVideo;
    QWidget* controlPill = nullptr;
    QToolButton* muteButton = nullptr;
    QToolButton* fullscreenButton = nullptr;
    QTimer hideTimer;

    void layoutControls();
    void updateAudioButton();
    void showControls();
    void openFullscreen();

  public:
    explicit Tile(QString title, bool stream = false, bool fullscreen = false);
    ~Tile() override;
    void setStreamInfo(const QString& info);
    void setAudioState(bool available, bool muted, const QString& hint);
    void setMuteHandler(std::function<void()> handler);
    void setFullscreenHandler(std::function<void(Tile*)> handler) { showVideo = std::move(handler); }
    void setImage(QImage image);
    Tile* fullscreenTile() const { return big.data(); }
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
};

// The presenter's own reduced copy of the shared screen or window.
class Preview : public QWidget {
    QImage frame;

  public:
    Preview();
    void setImage(QImage image);
    void clear();
    void paintEvent(QPaintEvent*) override;
};

} // namespace ui
