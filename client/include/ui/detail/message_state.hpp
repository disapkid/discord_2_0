#pragma once

#include "ui/messages.hpp"

#include <QDateTime>
#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSet>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

// Only the message pane implementation shares this state. Its public API
// remains the signals and operations declared by MessagePane.
class MessagePane::State : public QObject {
    using Messages = QMap<int, QJsonObject>;
    enum class View { Chat, Search, Pins };
    struct Draft {
        QString body, file, editBody, nonce;
        int reply = 0, edit = 0;
        bool sending = false;
    };
    class Editor;

    MessagePane* pane;
    QJsonObject channel;
    int me = 0;
    QMap<int, QString> names;
    bool moderator = false;

    QScrollArea* scroll = new QScrollArea;
    QVBoxLayout* list = new QVBoxLayout;
    QMap<int, QWidget*> rows;
    QMap<int, QDate> days;
    QWidget* empty = new QWidget;
    QLabel* emptyIcon = label({});
    QLabel* emptyTitle = label({}, "font-weight:700;font-size:20px");
    QLabel* emptyText = label({}, "color:#a4a6b3");
    QPushButton* older = button("Ранее");
    QPushButton* newer = button({});
    int unread = 0;
    bool loading = false, more = false, stayDown = true;
    bool moving = false;
    int anchor = 0, offset = 0;
    QTimer settle;
    QTimer wait;

    View mode = View::Chat;
    Messages history, results;
    QWidget* bar = new QWidget;
    QLabel* title = label({}, "font-weight:600");
    QLineEdit* query = new QLineEdit;
    QTimer debounce;

    QWidget* composer = new QWidget;
    QWidget* banner = new QWidget;
    QLabel* hint = label({}, "color:#ded9f7");
    QPlainTextEdit* input = nullptr;
    QToolButton* clip = tool("paperclip", "Прикрепить файл", 34);
    QToolButton* smile = tool("smile", "Вставить эмодзи", 34);
    QToolButton* send = tool("send", "Отправить · Enter", 34, "#211d2b");
    QLabel* typing = label({}, "font-size:12px;color:#a4a6b3");
    QMap<int, qint64> typists;
    QTimer typingTimer;
    qint64 lastTyping = 0;
    QHash<int, Draft> drafts;
    QTemporaryDir images;

    int current() const { return channel["id"].toInt(); }
    bool dm() const { return channel["peer"].toInt() > 0; }
    QString name(int id) const { return names.value(id, "Участник"); }
    const Messages& items() const { return mode == View::Chat ? history : results; }
    Draft& draft() { return drafts[current()]; }

    static QString preview(const QJsonObject& item);
    static QDateTime sentAt(const QJsonObject& item);
    static QLabel* label(QString text, QString style = {});
    static QToolButton* tool(QString name, QString title, int size = 28, QString color = "#b7bac8");
    static QPushButton* button(QString text);

    void receiveMessage(const QJsonObject& message);
    void receiveBatch(const QString& type, const QJsonObject& event);

    void setupList();
    void showView(View next);
    void load(int before);
    void scrollBottom();
    void rememberPosition();
    void refresh(QSet<int> changed = {});
    void showEmpty();

    QWidget* makeRow(QJsonObject item, bool day);
    QWidget* makeBody(const QJsonObject& item);
    QPushButton* fileButton(const QJsonObject& file);
    QGridLayout* reactionButtons(int id, const QJsonObject& votes);
    QWidget* actionTray(QJsonObject item, QWidget* parent);
    void actions(QJsonObject item, QPoint pos, QString selected = {});
    void act(QString action, QJsonObject item, QPoint pos = {});
    void emojis(QPoint pos, int message = 0);

    void setupComposer();
    void pickFile(QString path);
    void attachMime(const QMimeData* data);
    void releaseImage(const QString& file);
    void updateComposer(bool reset = false);
    void cancelDraft();
    void submit();
    void showTyping();

  public:
    explicit State(MessagePane* parent);
    void setUsers(int user, const QJsonArray& all);
    void open(QJsonObject next);
    void handle(QJsonObject event);
    void finish(QString nonce, bool ok);
    void search() { showView(View::Search); }
    void pins() { showView(mode == View::Pins ? View::Chat : View::Pins); }
};
