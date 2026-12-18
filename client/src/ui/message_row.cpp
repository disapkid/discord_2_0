#include "ui/detail/message_state.hpp"
#include "ui/detail/widgets.hpp"
#include "ui/icons.hpp"

#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QFileDialog>
#include <QKeyEvent>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QRegularExpression>
#include <QScreen>
#include <QTextBrowser>
#include <QTextDocumentFragment>
#include <utility>

namespace {

const QStringList reactions = {"👍", "❤️", "😂", "🔥", "🎉", "👀", "😢", "👎", "🚀", "✅"};

QString dayTitle(const QDate& day) {
    if (day == QDate::currentDate())
        return "Сегодня";
    if (day == QDate::currentDate().addDays(-1))
        return "Вчера";
    return QLocale(QLocale::Russian).toString(day, "d MMMM yyyy");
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
    auto avatar = label(ui::letter(name(user)),
                        "border-radius:15px;color:#211d2b;font-size:17px;font-weight:700;background:" +
                            ui::color(user));
    avatar->setFixedSize(40, 40);
    avatar->setAlignment(Qt::AlignCenter);
    line->addWidget(avatar, 0, Qt::AlignTop);
    auto col = new QVBoxLayout;
    col->setSpacing(3);
    line->addLayout(col, 1);
    auto header = new QHBoxLayout;
    header->setSpacing(8);
    auto author = label(name(user), "font-weight:600;color:" + ui::color(user));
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

    if (!item["body"].toString().isEmpty())
        col->addWidget(makeBody(item));
    if (item["file"].isObject())
        col->addWidget(fileButton(item["file"].toObject()));
    const auto votes = item["reactions"].toObject();
    if (!votes.isEmpty())
        col->addLayout(reactionButtons(id, votes));
    return root;
}

QWidget* MessagePane::State::makeBody(const QJsonObject& item) {
    auto body = new Body(item["body"].toString());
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
    return body;
}

QPushButton* MessagePane::State::fileButton(const QJsonObject& file) {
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
    return b;
}

QGridLayout* MessagePane::State::reactionButtons(int id, const QJsonObject& votes) {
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
    return grid;
}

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
