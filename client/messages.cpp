#include "messages.hpp"
#include "icons.hpp"

#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QDesktopServices>
#include <QFileDialog>
#include <QGridLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QTemporaryDir>
#include <QTextBoundaryFinder>
#include <QTextBrowser>
#include <QTextBlock>
#include <QTextDocumentFragment>
#include <QScreen>
#include <QShortcut>
#include <QFileInfo>
#include <QSignalBlocker>
#include <QTimer>
#include <QToolButton>
#include <QUuid>

namespace {

using Messages = QMap<int, QJsonObject>;
enum class View { Chat, Search, Pins };

const QStringList reactions = {"👍", "❤️", "😂", "🔥", "🎉", "👀", "😢", "👎", "🚀", "✅"};

QString userColor(int id) {
    static const QStringList colors = {"#b19cf9", "#83d4bd", "#f3a784", "#90b8fa", "#ef95b8", "#e6ca82"};
    return colors.at(id > 0 ? (id - 1) % colors.size() : 0);
}

QString firstLetter(const QString& name) {
    QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme, name);
    return name.left(finder.toNextBoundary()).toUpper();
}

QString preview(QJsonObject item) {
    QString text = item["body"].toString().simplified();
    if (text.isEmpty())
        text = item["file"].toObject()["name"].toString();
    return text.size() > 80 ? text.left(79) + "…" : text;
}

QString dayTitle(const QDate& day) {
    if (day == QDate::currentDate())
        return "Сегодня";
    if (day == QDate::currentDate().addDays(-1))
        return "Вчера";
    return QLocale(QLocale::Russian).toString(day, "d MMMM yyyy");
}

QDateTime sentAt(const QJsonObject& item) {
    return QDateTime::fromMSecsSinceEpoch(item["time"].toInteger());
}

QLabel* label(QString text, QString style = {}) {
    auto l = new QLabel;
    l->setTextFormat(Qt::PlainText);
    l->setText(text);
    if (!style.isEmpty())
        l->setStyleSheet(style);
    return l;
}

QToolButton* tool(QString name, QString title, int size = 28, QString color = "#b7bac8") {
    auto b = new QToolButton;
    b->setIcon(icon(name, color));
    b->setIconSize(QSize(size - 12, size - 12));
    b->setFixedSize(size, size);
    b->setToolTip(title);
    b->setAccessibleName(title);
    b->setCursor(Qt::PointingHandCursor);
    return b;
}

QPushButton* button(QString text) {
    auto b = new QPushButton(text);
    b->setCursor(Qt::PointingHandCursor);
    return b;
}

// Keep untrusted text plain. Only our own validated HTTP(S) anchors become HTML.
bool isWebLink(const QUrl& link) {
    return link.isValid() && !link.host().isEmpty() && link.userInfo().isEmpty() &&
           (link.scheme() == "https" || link.scheme() == "http");
}

QString formatted(QString text) {
    static const QRegularExpression linkPattern(R"(\bhttps?://[^\s<>"']+)",
                                                QRegularExpression::CaseInsensitiveOption);
    QString html = "<div style=\"white-space:pre-wrap\">";
    auto matches = linkPattern.globalMatch(text);
    qsizetype start = 0;
    while (matches.hasNext()) {
        const auto match = matches.next();
        auto word = match.captured();
        while (!word.isEmpty() && QString(".,;:!?)]}").contains(word.back()))
            word.chop(1);
        const QUrl url(word, QUrl::StrictMode);
        if (!isWebLink(url))
            continue;
        html += text.mid(start, match.capturedStart() - start).toHtmlEscaped();
        html += QString("<a style=\"color:#ad9bff\" href=\"%1\">%2</a>")
                    .arg(url.toString(QUrl::FullyEncoded).toHtmlEscaped(), word.toHtmlEscaped());
        start = match.capturedStart() + word.size();
    }
    return html + text.mid(start).toHtmlEscaped() + "</div>";
}

class Body : public QTextBrowser {
  public:
    explicit Body(const QString& text) {
        setFrameStyle(QFrame::NoFrame);
        setOpenExternalLinks(false);
        setOpenLinks(false);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        document()->setDocumentMargin(0);
        setHtml(formatted(text));
        setFixedHeight(fontMetrics().height() + 2);
    }

  protected:
    void resizeEvent(QResizeEvent* event) override {
        QTextBrowser::resizeEvent(event);
        document()->setTextWidth(viewport()->width());
        setFixedHeight(qCeil(document()->size().height()) + 1);
    }
    void wheelEvent(QWheelEvent* event) override { event->ignore(); }
    void keyPressEvent(QKeyEvent* event) override {
        if (event->matches(QKeySequence::Copy)) {
            if (textCursor().hasSelection())
                QApplication::clipboard()->setText(textCursor().selection().toPlainText());
            return;
        }
        QTextBrowser::keyPressEvent(event);
    }
};

class Quote : public QPushButton {
    QString preview;

  public:
    explicit Quote(QString text) : preview(std::move(text)) {
        setCursor(Qt::PointingHandCursor);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        setObjectName("reply");
        setIcon(::icon("reply", "#ad9bff"));
    }

  protected:
    void resizeEvent(QResizeEvent* event) override {
        QPushButton::resizeEvent(event);
        setText(fontMetrics().elidedText(preview, Qt::ElideRight, qMax(0, width() - 36)).replace("&", "&&"));
    }
};

class Row : public QFrame {
  public:
    QWidget* controls = nullptr;

  protected:
    void enterEvent(QEnterEvent* e) override {
        if (controls)
            controls->show();
        QFrame::enterEvent(e);
    }
    void leaveEvent(QEvent* e) override {
        if (controls)
            controls->hide();
        QFrame::leaveEvent(e);
    }
};

class Editor : public QPlainTextEdit {
  public:
    std::function<void()> submit, cancel;
    std::function<void(const QMimeData*)> attach;
    void fit() {
        int lines = 0;
        for (auto block = document()->begin(); block.isValid(); block = block.next())
            lines += block.lineCount();
        setFixedHeight(fontMetrics().lineSpacing() * qBound(1, lines, 6) + 12);
    }

  protected:
    void resizeEvent(QResizeEvent* event) override {
        QPlainTextEdit::resizeEvent(event);
        fit();
    }
    void keyPressEvent(QKeyEvent* event) override {
        if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) &&
            !(event->modifiers() & Qt::ShiftModifier))
            submit();
        else if (event->key() == Qt::Key_Escape)
            cancel();
        else
            QPlainTextEdit::keyPressEvent(event);
    }
    bool canInsertFromMimeData(const QMimeData* data) const override {
        return data->hasImage() || data->hasUrls() || QPlainTextEdit::canInsertFromMimeData(data);
    }
    void insertFromMimeData(const QMimeData* data) override {
        if (data->hasImage() ||
            (data->hasUrls() && !data->urls().isEmpty() && data->urls().first().isLocalFile()))
            attach(data);
        else
            QPlainTextEdit::insertFromMimeData(data);
    }
};

struct Draft {
    QString body, file, editBody, nonce;
    int reply = 0, edit = 0;
    bool sending = false;
};

} // namespace

class MessagePane::State : public QObject {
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
    Editor* input = new Editor;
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

    void setupList();
    void setupComposer();
    void showView(View next);
    void load(int before);
    void scrollBottom();
    void rememberPosition();
    void refresh(QSet<int> changed = {});
    void showEmpty();
    QWidget* makeRow(QJsonObject item, bool day);
    QWidget* actionTray(QJsonObject item, QWidget* parent);
    void actions(QJsonObject item, QPoint pos, QString selected = {});
    void act(QString action, QJsonObject item, QPoint pos = {});
    void emojis(QPoint pos, int message = 0);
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

MessagePane::State::State(MessagePane* parent) : QObject(parent), pane(parent) {
    pane->setObjectName("messagePane");
    pane->setAttribute(Qt::WA_StyledBackground);
    pane->setStyleSheet(R"(
        #messagePane { background:#202127; color:#f1f1f5 }
        #messagePane QLabel { background:transparent; color:#f1f1f5 }
        #messagePane QToolButton, #messagePane QPushButton {
            background:transparent; color:#c2c4d2; border:none; border-radius:7px;
        }
        #messagePane QToolButton:hover, #messagePane QPushButton:hover { background:#3a3b46 }
        #messagePane #messageScroll, #messagePane #messages {
            background:#202127; border:none;
        }
        #messagePane #messageScroll QScrollBar:vertical {
            background:transparent; width:8px; margin:4px 1px;
        }
        #messagePane #messageScroll QScrollBar::handle:vertical {
            background:#454651; border-radius:3px; min-height:28px;
        }
        #messagePane #messageScroll QScrollBar::add-line:vertical,
        #messagePane #messageScroll QScrollBar::sub-line:vertical { height:0 }
        #messagePane #messageScroll QScrollBar::add-page:vertical,
        #messagePane #messageScroll QScrollBar::sub-page:vertical { background:none }
        #messagePane #messageRow:hover { background:#26272e }
        #messagePane QTextBrowser, #messagePane QPlainTextEdit {
            background:transparent; color:#f1f1f5; border:none; selection-background-color:#625991;
        }
        #messagePane #searchBar { border-bottom:1px solid #34353d }
        #messagePane QLineEdit, #messagePane #inputBox {
            background:#2b2c34; border:1px solid #373841; border-radius:12px;
        }
        #messagePane QLineEdit { padding:7px 12px; color:#f1f1f5 }
        #messagePane QLineEdit:focus { border-color:#ad9bff }
        #messagePane #send { background:#ad9bff; border-radius:10px }
        #messagePane #send:hover { background:#c2b5ff }
        #messagePane #send:disabled { background:#646171 }
        #messagePane #newer { background:#ad9bff; color:#211d2b; padding:6px 12px; font-size:12px }
        #messagePane #older { font-size:12px; color:#ad9bff; padding:5px 12px }
        #messagePane #fileButton { background:#31323c; padding:8px 12px; text-align:left }
        #messagePane #fileButton:hover { background:#393a44 }
        #messagePane #reaction { background:#30313a; padding:3px 7px; color:#e4e6f4 }
        #messagePane #reaction:checked { background:#423859; border:1px solid #ad9bff }
        #messagePane #reaction:hover { background:#454753 }
        #messagePane #reply { color:#b6b8c5; text-align:left; font-size:12px; padding:3px }
    )");
    auto layout = new QVBoxLayout(pane);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    setupList();
    setupComposer();
    layout->addWidget(bar);
    layout->addWidget(scroll, 1);
    layout->addWidget(newer, 0, Qt::AlignHCenter);
    layout->addWidget(composer);
    updateComposer();
    showEmpty();
}

void MessagePane::State::setupList() {
    bar->setObjectName("searchBar");
    auto line = new QHBoxLayout(bar);
    line->setContentsMargins(18, 8, 14, 8);
    line->addWidget(title);
    query->setPlaceholderText("Найти сообщение");
    query->setClearButtonEnabled(true);
    line->addWidget(query, 1);
    line->addStretch(0);
    auto close = tool("x", "Вернуться к переписке");
    line->addWidget(close);
    connect(close, &QToolButton::clicked, this, [this] { showView(View::Chat); });
    auto escape = new QShortcut(QKeySequence(Qt::Key_Escape), bar);
    connect(escape, &QShortcut::activated, this, [this] { showView(View::Chat); });
    bar->hide();
    debounce.setSingleShot(true);
    connect(query, &QLineEdit::textChanged, this, [this] {
        if (mode != View::Search)
            return;
        debounce.stop();
        results.clear();
        loading = !query->text().trimmed().isEmpty();
        refresh();
        if (loading)
            debounce.start(300);
    });
    connect(query, &QLineEdit::returnPressed, this, [this] {
        if (!query->text().trimmed().isEmpty())
            debounce.start(0);
    });
    connect(&debounce, &QTimer::timeout, this, [this] {
        wait.start(15000);
        emit pane->request({{"type", "search"}, {"channel", current()}, {"query", query->text().trimmed()}});
    });

    auto canvas = new QWidget;
    canvas->setObjectName("messages");
    scroll->setObjectName("messageScroll");
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(canvas);
    canvas->setLayout(list);
    list->setSizeConstraint(QLayout::SetMinimumSize);
    list->setContentsMargins(0, 8, 0, 8);
    list->setSpacing(0);
    list->addStretch(1);
    older->setObjectName("older");
    older->setIcon(icon("chevron-up"));
    older->hide();
    list->addWidget(older, 0, Qt::AlignHCenter);
    auto zero = new QVBoxLayout(empty);
    zero->setContentsMargins(20, 12, 20, 12);
    zero->setSpacing(8);
    zero->addStretch();
    emptyIcon->setFixedSize(64, 64);
    emptyIcon->setAlignment(Qt::AlignCenter);
    emptyIcon->setStyleSheet("background:#39334e;border-radius:22px");
    zero->addWidget(emptyIcon, 0, Qt::AlignHCenter);
    emptyTitle->setWordWrap(true);
    emptyTitle->setAlignment(Qt::AlignCenter);
    emptyText->setWordWrap(true);
    emptyText->setAlignment(Qt::AlignCenter);
    zero->addWidget(emptyTitle);
    zero->addWidget(emptyText);
    zero->addStretch();
    list->addWidget(empty, 1);
    list->addStretch(0);
    newer->setObjectName("newer");
    newer->setIcon(icon("chevron-down", "#211d2b"));
    newer->hide();
    connect(older, &QPushButton::clicked, this, [this] {
        if (more && !loading && !history.isEmpty())
            load(history.firstKey());
    });
    connect(newer, &QPushButton::clicked, this, [this] { scrollBottom(); });

    auto sb = scroll->verticalScrollBar();
    connect(sb, &QScrollBar::valueChanged, this, [this, sb](int y) {
        if (moving)
            return;
        stayDown = sb->maximum() - y <= 16;
        if (stayDown)
            unread = 0;
        if (unread == 0)
            newer->setText("Вниз");
        newer->setVisible(!stayDown);
        if (y == 0 && !stayDown && mode == View::Chat && more && !loading && !history.isEmpty())
            load(history.firstKey());
    });
    auto reposition = [this, sb] {
        moving = true;
        if (stayDown)
            sb->setValue(sb->maximum());
        else if (auto row = rows.value(anchor))
            sb->setValue(row->y() - offset);
        moving = false;
    };
    connect(sb, &QScrollBar::rangeChanged, this, [reposition] { reposition(); });
    settle.setSingleShot(true);
    connect(&settle, &QTimer::timeout, this, [this, reposition] {
        reposition();
        anchor = 0;
    });
    wait.setSingleShot(true);
    connect(&wait, &QTimer::timeout, this, [this] {
        loading = false;
        showEmpty();
        emit pane->notice("Сервер не ответил. Откройте канал ещё раз.");
    });
}

void MessagePane::State::setupComposer() {
    auto root = new QVBoxLayout(composer);
    root->setContentsMargins(16, 5, 16, 4);
    root->setSpacing(2);
    auto box = new QWidget;
    box->setObjectName("inputBox");
    auto fields = new QVBoxLayout(box);
    fields->setContentsMargins(8, 7, 8, 7);
    fields->setSpacing(2);
    auto info = new QHBoxLayout(banner);
    info->setContentsMargins(8, 0, 0, 0);
    hint->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    info->addWidget(hint, 1);
    auto cancel = tool("x", "Отменить · Esc", 28);
    info->addWidget(cancel);
    connect(cancel, &QToolButton::clicked, this, [this] { cancelDraft(); });
    fields->addWidget(banner);
    auto line = new QHBoxLayout;
    line->setSpacing(4);
    input->setObjectName("messageInput");
    input->setFrameStyle(QFrame::NoFrame);
    input->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    input->setTabChangesFocus(true);
    input->setAccessibleName("Текст сообщения");
    input->setToolTip("Enter отправляет сообщение, Shift+Enter добавляет строку");
    send->setObjectName("send");
    auto arrow = icon("send", "#211d2b");
    arrow.addPixmap(icon("send", "#e0dcef").pixmap(22, 22), QIcon::Disabled);
    send->setIcon(arrow);
    line->addWidget(clip, 0, Qt::AlignBottom);
    line->addWidget(input, 1);
    line->addWidget(smile, 0, Qt::AlignBottom);
    line->addSpacing(2);
    line->addWidget(send, 0, Qt::AlignBottom);
    fields->addLayout(line);
    root->addWidget(box);
    typing->setFixedHeight(18);
    typing->setContentsMargins(6, 0, 6, 0);
    typing->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    root->addWidget(typing);

    input->submit = [this] { submit(); };
    input->cancel = [this] { cancelDraft(); };
    input->attach = [this](const QMimeData* mime) { attachMime(mime); };
    connect(send, &QToolButton::clicked, this, [this] { submit(); });
    connect(clip, &QToolButton::clicked, this, [this] {
        auto id = current();
        auto dialog = new QFileDialog(pane, "Прикрепить файл");
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setFileMode(QFileDialog::ExistingFile);
        connect(dialog, &QFileDialog::fileSelected, this, [this, id](QString path) {
            if (current() == id && !path.isEmpty())
                pickFile(path);
        });
        dialog->open();
    });
    connect(smile, &QToolButton::clicked, this, [this] { emojis(smile->mapToGlobal(QPoint(0, 0))); });
    connect(input, &QPlainTextEdit::textChanged, this, [this] {
        auto& d = draft();
        (d.edit ? d.editBody : d.body) = input->toPlainText();
        d.nonce.clear();
        input->fit();
        updateComposer();
        const auto now = QDateTime::currentMSecsSinceEpoch();
        if (current() && now - lastTyping > 2000 && !d.edit && !d.body.isEmpty()) {
            lastTyping = now;
            emit pane->request({{"type", "typing"}, {"channel", current()}});
        }
    });
    connect(&typingTimer, &QTimer::timeout, this, [this] { showTyping(); });
}

void MessagePane::State::setUsers(int user, const QJsonArray& all) {
    auto previous = names;
    const bool wasModerator = moderator;
    if (me && me != user) {
        drafts.clear();
        open({});
    }
    me = user;
    moderator = false;
    names.clear();
    for (const auto& entry : all) {
        const auto u = entry.toObject();
        int id = u["id"].toInt();
        names[id] = u["name"].toString();
        QString role = u["role"].toString();
        if (me == id)
            moderator = role == "admin" || role == "owner";
    }
    if (previous != names || wasModerator != moderator)
        refresh(QSet<int>(rows.keyBegin(), rows.keyEnd()));
}

void MessagePane::State::open(QJsonObject next) {
    channel = next;
    history.clear();
    more = false;
    typists.clear();
    lastTyping = 0;
    showTyping();
    showView(View::Chat);
    updateComposer(true);
    if (current())
        load(0);
}

void MessagePane::State::showView(View next) {
    mode = next;
    results.clear();
    debounce.stop();
    wait.stop();
    loading = false;
    bar->setVisible(next != View::Chat);
    title->setText(next == View::Pins ? "Закреплённые сообщения" : "Поиск");
    query->setVisible(next == View::Search);
    composer->setVisible(next == View::Chat);
    scrollBottom();
    if (next == View::Search) {
        query->clear();
        query->setFocus();
    } else if (next == View::Pins) {
        loading = true;
        wait.start(15000);
        emit pane->request({{"type", "pins"}, {"channel", current()}});
    } else {
        input->setFocus();
    }
    refresh(QSet<int>(rows.keyBegin(), rows.keyEnd()));
}

void MessagePane::State::load(int before) {
    loading = true;
    showEmpty();
    wait.start(15000);
    emit pane->request({{"type", "history"}, {"channel", current()}, {"before", before}});
}

void MessagePane::State::scrollBottom() {
    unread = 0;
    newer->hide();
    stayDown = true;
    anchor = 0;
    scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());
}

void MessagePane::State::rememberPosition() {
    if (stayDown || anchor)
        return;
    auto y = scroll->verticalScrollBar()->value();
    for (auto it = rows.cbegin(); it != rows.cend(); ++it) {
        const auto* row = it.value();
        if (row->geometry().bottom() >= y) {
            anchor = it.key();
            offset = row->y() - y;
            break;
        }
    }
}

void MessagePane::State::refresh(QSet<int> changed) {
    rememberPosition();
    for (auto it = rows.begin(); it != rows.end();) {
        if (items().contains(it.key())) {
            ++it;
            continue;
        }
        auto* row = it.value();
        list->removeWidget(row);
        row->hide();
        row->deleteLater();
        days.remove(it.key());
        it = rows.erase(it);
    }
    showEmpty();
    int index = 3;
    QDate previous;
    for (auto it = items().cbegin(); it != items().cend(); ++it, ++index) {
        const auto id = it.key();
        const auto date = sentAt(it.value()).date();
        const auto divider = date == previous ? QDate() : date;
        previous = date;
        if (auto* old = rows.value(id)) {
            if (!changed.contains(id) && !changed.contains(it.value()["reply"].toInt()) &&
                days.value(id) == divider)
                continue;
            list->removeWidget(old);
            old->hide();
            old->deleteLater();
        }
        auto* row = makeRow(it.value(), divider.isValid());
        rows[id] = row;
        days[id] = divider;
        list->insertWidget(index, row);
    }
    settle.start(40);
}

void MessagePane::State::showEmpty() {
    older->setVisible(mode == View::Chat && more && !history.isEmpty());
    older->setEnabled(!loading);
    older->setText(loading ? "Загрузка…" : "Показать предыдущие сообщения");
    const bool zero = items().isEmpty();
    list->setStretch(0, !zero && mode == View::Chat ? 1 : 0);
    list->setStretch(list->count() - 1, !zero && mode != View::Chat ? 1 : 0);
    empty->setVisible(zero);
    if (!zero)
        return;
    QString symbol = dm() ? "circle-user-round" : "hash";
    QString text = dm() ? "Личная переписка" : "Здесь пока тихо";
    QString help =
        dm() ? "Здесь только вы и " + channel["name"].toString() : "Напишите первое сообщение в этом канале";
    if (mode == View::Pins) {
        symbol = "pin";
        text = "Нет закреплённых сообщений";
        help = "Здесь появятся важные сообщения из чата";
    } else if (mode == View::Search) {
        symbol = "search";
        text = query->text().trimmed().isEmpty() ? "Поиск по переписке" : "Совпадений нет";
        help = "Введите фрагмент сообщения в строке поиска";
    } else if (!current()) {
        text = "Выберите канал";
        help.clear();
    }
    emptyIcon->setPixmap(icon(symbol, "#bbaaff", 32).pixmap(32, 32));
    emptyTitle->setText(loading ? "Загрузка…" : text);
    emptyText->setText(loading ? "" : help);
}

QWidget* MessagePane::State::makeRow(QJsonObject item, bool day) {
    auto root = new QWidget;
    auto layout = new QVBoxLayout(root);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    const auto time = sentAt(item);
    if (day) {
        auto divider = new QHBoxLayout;
        divider->setContentsMargins(18, 14, 18, 10);
        divider->setSpacing(10);
        auto rule = [] {
            auto line = new QFrame;
            line->setFixedHeight(1);
            line->setStyleSheet("background:#363740");
            return line;
        };
        divider->addWidget(rule(), 1);
        divider->addWidget(label(dayTitle(time.date()), "font-size:12px;color:#a4a6b3"));
        divider->addWidget(rule(), 1);
        layout->addLayout(divider);
    }
    const int user = item["user"].toInt(), id = item["id"].toInt();
    auto row = new Row;
    row->setObjectName("messageRow");
    row->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(row, &QWidget::customContextMenuRequested, this,
            [this, item, row](QPoint p) { actions(item, row->mapToGlobal(p)); });
    layout->addWidget(row);
    auto line = new QHBoxLayout(row);
    line->setContentsMargins(18, 6, 14, 6);
    line->setSpacing(12);
    auto avatar = label(firstLetter(name(user)),
                        "border-radius:15px;color:#211d2b;font-size:17px;font-weight:700;background:" +
                            userColor(user));
    avatar->setFixedSize(40, 40);
    avatar->setAlignment(Qt::AlignCenter);
    line->addWidget(avatar, 0, Qt::AlignTop);
    auto col = new QVBoxLayout;
    col->setSpacing(3);
    line->addLayout(col, 1);
    auto header = new QHBoxLayout;
    header->setSpacing(8);
    auto author = label(name(user), "font-weight:600;color:" + userColor(user));
    author->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    author->setMinimumWidth(12);
    header->addWidget(author);
    auto when = label(time.toString("HH:mm") + (item["edited"].toBool() ? " · изм." : ""),
                      "font-size:11px;color:#a4a6b3");
    when->setToolTip(time.toString("dd.MM.yyyy HH:mm:ss"));
    header->addWidget(when);
    if (item["pinned"].toBool()) {
        auto pin = label({});
        pin->setPixmap(icon("pin", "#ad9bff", 14).pixmap(14, 14));
        pin->setToolTip("Закреплено");
        header->addWidget(pin);
    }
    header->addStretch();
    row->controls = actionTray(item, row);
    header->addWidget(row->controls);
    row->controls->hide();
    auto head = new QWidget;
    header->setContentsMargins(0, 0, 0, 0);
    head->setFixedHeight(26);
    head->setLayout(header);
    col->addWidget(head);

    if (const int reply = item["reply"].toInt()) {
        const auto quoted = history.value(reply, results.value(reply));
        auto text = quoted.isEmpty() ? QString("Сообщение #%1").arg(reply)
                                     : name(quoted["user"].toInt()) + "   " + preview(quoted);
        auto b = new Quote(text);
        connect(b, &QPushButton::clicked, this, [this, reply] {
            if (auto* target = rows.value(reply))
                scroll->ensureWidgetVisible(target, 0, 40);
            else
                emit pane->notice("Исходное сообщение удалено или находится в более ранней переписке.");
        });
        col->addWidget(b);
    }

    if (!item["body"].toString().isEmpty()) {
        auto body = new Body(item["body"].toString());
        col->addWidget(body);
        body->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(body, &QTextBrowser::customContextMenuRequested, this, [this, item, body](QPoint p) {
            actions(item, body->mapToGlobal(p), body->textCursor().selection().toPlainText());
        });
        connect(body, &QTextBrowser::anchorClicked, this, [this](const QUrl& link) {
            if (!isWebLink(link))
                return;
            auto box = new QMessageBox(QMessageBox::Question, "Открыть ссылку?", "",
                                       QMessageBox::Open | QMessageBox::Cancel, pane);
            box->setAttribute(Qt::WA_DeleteOnClose);
            box->setTextFormat(Qt::PlainText);
            box->setText(link.toString(QUrl::FullyEncoded));
            box->setDefaultButton(QMessageBox::Cancel);
            connect(box, &QMessageBox::finished, this, [this, link](int result) {
                if (result == QMessageBox::Open && !QDesktopServices::openUrl(link))
                    emit pane->notice("Не удалось открыть ссылку.");
            });
            box->open();
        });
    }
    if (item["file"].isObject()) {
        const auto file = item["file"].toObject();
        auto name = file["name"].toString();
        name.replace(QRegularExpression(R"([\\/:*?"<>|\x00-\x1f])"), "_");
        if (name.isEmpty() || name.startsWith('.'))
            name.prepend("file");
        QString text = pane->fontMetrics().elidedText(name, Qt::ElideMiddle, 220);
        text += "   " + QLocale(QLocale::Russian).formattedDataSize(file["size"].toInteger());
        auto b = button(text.replace("&", "&&"));
        b->setObjectName("fileButton");
        b->setIcon(icon("download", "#ad9bff"));
        b->setToolTip("Скачать файл");
        b->setMinimumWidth(50);
        b->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
        connect(b, &QPushButton::clicked, this, [this, file, name] {
            auto dialog = new QFileDialog(pane, "Скачать файл");
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            dialog->setAcceptMode(QFileDialog::AcceptSave);
            dialog->selectFile(name);
            connect(dialog, &QFileDialog::fileSelected, this, [this, file](QString path) {
                if (!path.isEmpty())
                    emit pane->download(file["id"].toString(), path);
            });
            dialog->open();
        });
        col->addWidget(b);
    }
    const auto votes = item["reactions"].toObject();
    if (!votes.isEmpty()) {
        auto grid = new QGridLayout;
        grid->setSpacing(5);
        int n = 0;
        for (auto emoji : reactions) {
            const auto ids = votes[emoji].toArray();
            if (ids.isEmpty())
                continue;
            auto b = button(emoji + " " + QString::number(ids.size()));
            b->setObjectName("reaction");
            b->setCheckable(true);
            b->setChecked(ids.contains(me));
            QStringList users;
            for (const auto& uid : ids)
                users << name(uid.toInt()).toHtmlEscaped();
            b->setToolTip("<qt>" + users.join(", ") + "</qt>");
            connect(b, &QPushButton::clicked, this, [this, id, emoji, b] {
                b->setChecked(!b->isChecked());
                emit pane->request({{"type", "react"}, {"id", id}, {"emoji", emoji}});
            });
            grid->addWidget(b, n / 4, n % 4);
            ++n;
        }
        grid->setColumnStretch(4, 1);
        col->addLayout(grid);
    }
    return root;
}

namespace {
QList<QPair<QString, QString>> commands(const QJsonObject& item, bool own, bool mod, bool dm) {
    QList<QPair<QString, QString>> list = {{"reply", "Ответить"}, {"smile", "Реакция"}};
    if (mod || dm) {
        if (item["pinned"].toBool())
            list.push_back({"pin-off", "Открепить"});
        else
            list.push_back({"pin", "Закрепить"});
    }
    if (own)
        list.push_back({"pencil", "Изменить"});
    if (own || (mod && !dm))
        list.push_back({"trash-2", "Удалить"});
    return list;
}
} // namespace

QWidget* MessagePane::State::actionTray(QJsonObject item, QWidget* parent) {
    auto tray = new QWidget(parent);
    auto line = new QHBoxLayout(tray);
    line->setContentsMargins(0, 0, 0, 0);
    line->setSpacing(2);
    const auto choices = commands(item, item["user"].toInt() == me, moderator, dm());
    for (auto [key, text] : choices) {
        auto b = tool(key, text, 26, key == "trash-2" ? "#ef95a2" : "#b7bac8");
        line->addWidget(b);
        connect(b, &QToolButton::clicked, this,
                [this, key = key, item, b] { act(key, item, b->mapToGlobal(QPoint(0, b->height()))); });
    }
    return tray;
}

void MessagePane::State::actions(QJsonObject item, QPoint pos, QString selected) {
    auto menu = new QMenu(pane);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    const auto choices = commands(item, item["user"].toInt() == me, moderator, dm());
    for (auto [key, text] : choices)
        menu->addAction(icon(key), text, this, [this, key = key, item, pos] { act(key, item, pos); });
    if (!item["body"].toString().isEmpty()) {
        menu->addSeparator();
        menu->addAction(icon("copy"), selected.isEmpty() ? "Скопировать" : "Скопировать выделенное", this,
                        [selected, item] {
                            QApplication::clipboard()->setText(selected.isEmpty() ? item["body"].toString()
                                                                                  : selected);
                        });
    }
    menu->popup(pos);
}

void MessagePane::State::act(QString action, QJsonObject item, QPoint pos) {
    if (item["channel"].toInt() != current())
        return;
    const int id = item["id"].toInt();
    if (action == "smile")
        return emojis(pos, id);
    if (action == "pin" || action == "pin-off") {
        emit pane->request({{"type", "pin"}, {"id", id}});
    } else if (action == "trash-2") {
        auto box = new QMessageBox(QMessageBox::Question, "Удалить сообщение?",
                                   "Сообщение исчезнет у всех участников.",
                                   QMessageBox::Yes | QMessageBox::Cancel, pane);
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->setDefaultButton(QMessageBox::Cancel);
        connect(box, &QMessageBox::finished, this, [this, id](int result) {
            if (result == QMessageBox::Yes)
                emit pane->request({{"type", "delete"}, {"id", id}});
        });
        box->open();
    } else {
        if (draft().sending)
            return;
        auto& d = draft();
        d.nonce.clear();
        if (action == "reply") {
            d.edit = 0;
            d.reply = id;
        } else {
            d.edit = id;
            d.editBody = item["body"].toString();
        }
        if (mode != View::Chat)
            showView(View::Chat);
        updateComposer(true);
        input->setFocus();
    }
}

void MessagePane::State::emojis(QPoint pos, int message) {
    auto popup = new QWidget(pane, Qt::Popup);
    popup->setObjectName("emojiPicker");
    popup->setAttribute(Qt::WA_DeleteOnClose);
    popup->setStyleSheet("#emojiPicker{background:#30313a;border:1px solid #494b58}"
                         "#emojiPicker QPushButton{font-size:20px;border:none;border-radius:6px}"
                         "#emojiPicker QPushButton:hover{background:#474955}");
    auto grid = new QGridLayout(popup);
    grid->setContentsMargins(8, 8, 8, 8);
    grid->setSpacing(1);
    auto icons = reactions;
    if (!message)
        icons << "😊" << "😅" << "🙃" << "🤔" << "🥲" << "🤝" << "😎" << "💜"
              << "🙏" << "🙌" << "🐈" << "👋" << "💡" << "✨" << "💯";
    for (int i = 0; i < icons.size(); ++i) {
        auto b = button(icons[i]);
        b->setFixedSize(36, 36);
        grid->addWidget(b, i / 5, i % 5);
        connect(b, &QPushButton::clicked, this, [this, message, popup, emoji = icons[i]] {
            popup->close();
            if (message)
                emit pane->request({{"type", "react"}, {"id", message}, {"emoji", emoji}});
            else {
                input->insertPlainText(emoji);
                input->setFocus();
            }
        });
    }
    popup->adjustSize();
    auto area = pane->screen()->availableGeometry();
    popup->move(qBound(area.left(), pos.x() - popup->width(), area.right() - popup->width()),
                qBound(area.top(), pos.y() - popup->height() - 3, area.bottom() - popup->height()));
    popup->show();
}

void MessagePane::State::releaseImage(const QString& file) {
    if (images.isValid() && QFileInfo(file).absolutePath() == images.path())
        QFile::remove(file);
}

void MessagePane::State::pickFile(QString path) {
    const QFileInfo info(path);
    if (!info.isFile() || !info.isReadable() || info.size() <= 0 || info.size() > 25 * 1024 * 1024) {
        releaseImage(path);
        emit pane->notice("Выберите непустой файл размером до 25 МБ.");
        return;
    }
    auto& d = draft();
    if (d.edit || d.sending)
        return;
    if (d.file != path)
        releaseImage(d.file);
    d.file = path;
    d.nonce.clear();
    updateComposer();
    input->setFocus();
}

void MessagePane::State::attachMime(const QMimeData* data) {
    if (draft().edit || draft().sending)
        return;
    if (!data->urls().isEmpty() && data->urls().first().isLocalFile())
        return pickFile(data->urls().first().toLocalFile());
    const auto image = qvariant_cast<QImage>(data->imageData());
    const auto path =
        images.filePath("Снимок-" + QUuid::createUuid().toString(QUuid::Id128).left(8) + ".png");
    if (images.isValid() && image.save(path, "PNG"))
        pickFile(path);
    else
        emit pane->notice("Не удалось вставить изображение.");
}

void MessagePane::State::updateComposer(bool reset) {
    const auto& d = draft();
    const auto text = d.edit ? d.editBody : d.body;
    if (reset) {
        QSignalBlocker guard(input);
        input->setPlainText(text);
        input->moveCursor(QTextCursor::End);
        input->fit();
        input->setPlaceholderText(dm() ? "Напишите сообщение" : "Сообщение в #" + channel["name"].toString());
    }
    const bool ready = current() && !d.sending;
    input->setReadOnly(!ready);
    smile->setEnabled(ready);
    clip->setEnabled(ready && !d.edit);
    send->setEnabled(ready && (!text.trimmed().isEmpty() || d.edit || !d.file.isEmpty()));
    banner->setVisible(d.sending || d.edit || d.reply || !d.file.isEmpty());
    banner->setEnabled(!d.sending);
    QStringList details;
    if (d.sending)
        details << "Отправка…";
    else if (d.edit)
        details << "Редактирование сообщения";
    else {
        if (d.reply) {
            const auto original = history.value(d.reply);
            details << (original.isEmpty()
                            ? QString("Ответ на сообщение #%1").arg(d.reply)
                            : "Ответ · " + name(original["user"].toInt()) + "   " + preview(original));
        }
        if (!d.file.isEmpty())
            details.prepend(QFileInfo(d.file).fileName());
    }
    hint->setText(details.join("   ·   "));
}

void MessagePane::State::cancelDraft() {
    auto& d = draft();
    if (d.sending)
        return;
    if (d.edit) {
        d.edit = 0;
        d.editBody.clear();
    } else if (!d.file.isEmpty()) {
        releaseImage(d.file);
        d.file.clear();
    } else
        d.reply = 0;
    d.nonce.clear();
    updateComposer(true);
    input->setFocus();
}

void MessagePane::State::submit() {
    if (!send->isEnabled())
        return;
    auto& d = draft();
    const auto body = (d.edit ? d.editBody : d.body).trimmed();
    // Only local submissions can invoke moderation. Never parse received messages.
    static const QRegularExpression banCommand(
        QStringLiteral(R"(^керсер\s*,?\s+забань нахуй этого долб[ао][её]ба[.!?]*$)"),
        QRegularExpression::CaseInsensitiveOption);
    if (!d.edit && banCommand.match(body.simplified()).hasMatch()) {
        d.body.clear();
        d.nonce.clear();
        updateComposer(true);
        if (moderator)
            emit pane->banRequested();
        else
            emit pane->notice("Эта команда доступна владельцу и администраторам.");
        return;
    }
    if (body.toUcs4().size() > 2000) {
        emit pane->notice("В сообщении может быть до 2000 символов.");
        return;
    }
    if (d.nonce.isEmpty())
        d.nonce = QUuid::createUuid().toString(QUuid::WithoutBraces);
    d.sending = true;
    updateComposer();
    const bool upload = !d.edit && !d.file.isEmpty();
    QTimer::singleShot(upload ? 120000 : 15000, this, [this, nonce = d.nonce, id = current()] {
        if (drafts.value(id).nonce == nonce && drafts.value(id).sending) {
            finish(nonce, false);
            emit pane->notice("Нет подтверждения от сервера. Повторите отправку.");
        }
    });
    if (d.edit)
        emit pane->request({{"type", "edit"}, {"id", d.edit}, {"body", body}, {"nonce", d.nonce}});
    else if (upload)
        emit pane->upload(current(), d.file, body, d.nonce, d.reply);
    else
        emit pane->request({{"type", "post"},
                            {"channel", current()},
                            {"body", body},
                            {"nonce", d.nonce},
                            {"reply", d.reply}});
}

void MessagePane::State::finish(QString nonce, bool ok) {
    if (nonce.isEmpty())
        return;
    for (auto it = drafts.begin(); it != drafts.end(); ++it) {
        auto& d = it.value();
        if (d.nonce != nonce)
            continue;
        d.sending = false;
        if (ok && d.edit) {
            d.edit = 0;
            d.editBody.clear();
            d.nonce.clear();
        } else if (ok) {
            releaseImage(d.file);
            d = Draft{};
        }
        if (it.key() == current()) {
            updateComposer(true);
            if (mode == View::Chat)
                input->setFocus();
        }
        break;
    }
}

void MessagePane::State::showTyping() {
    const auto now = QDateTime::currentMSecsSinceEpoch();
    QStringList active;
    for (auto it = typists.begin(); it != typists.end();) {
        if (it.value() <= now)
            it = typists.erase(it);
        else {
            active << name(it.key());
            ++it;
        }
    }
    typing->setText(
        active.isEmpty() ? "" : active.join(", ") + (active.size() == 1 ? " печатает…" : " печатают…"));
    if (active.isEmpty())
        typingTimer.stop();
    else if (!typingTimer.isActive())
        typingTimer.start(500);
}

void MessagePane::State::handle(QJsonObject event) {
    const auto type = event["type"].toString();
    if (type == "error") {
        finish(event["nonce"].toString(), false);
        const auto op = event["op"].toString();
        if (op == "search" || op == "pins" || op == "history") {
            loading = false;
            wait.stop();
            showEmpty();
        }
        return;
    }
    if (type == "message") {
        const auto m = event["message"].toObject();
        const int room = m["channel"].toInt(), id = m["id"].toInt(), user = m["user"].toInt();
        if (user == me) {
            const Draft d = drafts.value(room);
            if (d.edit == id && d.sending && m["body"].toString() == d.editBody.trimmed())
                finish(d.nonce, true);
            else if (!d.edit && d.nonce == m["nonce"].toString())
                finish(d.nonce, true);
        }
        if (room != current())
            return;
        const bool latest = history.isEmpty() || id > history.lastKey();
        if (latest || history.contains(id))
            history.insert(id, m);
        if (mode == View::Pins) {
            if (m["pinned"].toBool())
                results.insert(id, m);
            else
                results.remove(id);
        } else if (mode == View::Search && !query->text().trimmed().isEmpty()) {
            if (m["body"].toString().contains(query->text().trimmed(), Qt::CaseInsensitive))
                results.insert(id, m);
            else
                results.remove(id);
        }
        if (latest && mode == View::Chat) {
            typists.remove(user);
            showTyping();
            if (user == me)
                scrollBottom();
            else if (!stayDown) {
                newer->setText(QString("Новых сообщений · %1").arg(++unread));
                newer->show();
            }
        }
        refresh({id});
        return;
    }
    const int room = event["channel"].toInt();
    if (type == "deleted" && drafts.contains(room)) {
        auto& d = drafts[room];
        const int id = event["id"].toInt();
        if (d.reply == id)
            d.reply = 0;
        if (d.edit == id) {
            d.edit = 0;
            d.editBody.clear();
        }
    }
    if (!current() || room != current())
        return;
    if (type == "typing") {
        int user = event["user"].toInt();
        if (user != me)
            typists[user] = QDateTime::currentMSecsSinceEpoch() + 4500;
        showTyping();
    } else if (type == "deleted") {
        int id = event["id"].toInt();
        history.remove(id);
        results.remove(id);
        refresh({id});
        updateComposer(true);
    } else if (type == "history" || type == "search" || type == "pins") {
        if (type == "search" &&
            (mode != View::Search || event["query"].toString() != query->text().trimmed()))
            return;
        if (type == "pins" && mode != View::Pins)
            return;
        const auto batch = event["messages"].toArray();
        if (type != "history")
            results.clear();
        else
            more = batch.size() == 50;
        QSet<int> changed;
        for (const auto& entry : batch) {
            auto m = entry.toObject();
            int id = m["id"].toInt();
            changed.insert(id);
            if (type == "history")
                history[id] = m;
            else
                results[id] = m;
        }
        if (type != "history" || mode == View::Chat) {
            loading = false;
            wait.stop();
            refresh(changed);
            updateComposer();
        }
    }
}

MessagePane::MessagePane(QWidget* parent) : QWidget(parent), d(new State(this)) {}
void MessagePane::setUsers(int me, QJsonArray users) {
    d->setUsers(me, users);
}
void MessagePane::openChannel(QJsonObject channel) {
    d->open(channel);
}
void MessagePane::handle(QJsonObject event) {
    d->handle(event);
}
void MessagePane::search() {
    d->search();
}
void MessagePane::pins() {
    d->pins();
}
void MessagePane::uploaded(QString nonce, bool ok) {
    d->finish(nonce, ok);
}
