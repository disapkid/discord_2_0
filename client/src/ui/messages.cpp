#include "ui/detail/message_state.hpp"
#include "ui/icons.hpp"

QString MessagePane::State::preview(const QJsonObject& item) {
    QString text = item["body"].toString().simplified();
    if (text.isEmpty())
        text = item["file"].toObject()["name"].toString();
    return text.size() > 80 ? text.left(79) + "…" : text;
}

QDateTime MessagePane::State::sentAt(const QJsonObject& item) {
    return QDateTime::fromMSecsSinceEpoch(item["time"].toInteger());
}

QLabel* MessagePane::State::label(QString text, QString style) {
    auto l = new QLabel;
    l->setTextFormat(Qt::PlainText);
    l->setText(text);
    if (!style.isEmpty())
        l->setStyleSheet(style);
    return l;
}

QToolButton* MessagePane::State::tool(QString name, QString title, int size, QString color) {
    auto b = new QToolButton;
    b->setIcon(icon(name, color));
    b->setIconSize(QSize(size - 12, size - 12));
    b->setFixedSize(size, size);
    b->setToolTip(title);
    b->setAccessibleName(title);
    b->setCursor(Qt::PointingHandCursor);
    return b;
}

QPushButton* MessagePane::State::button(QString text) {
    auto b = new QPushButton(text);
    b->setCursor(Qt::PointingHandCursor);
    return b;
}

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

void MessagePane::State::receiveMessage(const QJsonObject& m) {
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
}

void MessagePane::State::receiveBatch(const QString& type, const QJsonObject& event) {
    if (type == "search" && (mode != View::Search || event["query"].toString() != query->text().trimmed()))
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
    if (type == "message")
        return receiveMessage(event["message"].toObject());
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
        receiveBatch(type, event);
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
