#include "ui/detail/message_state.hpp"
#include "ui/icons.hpp"

#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QKeyEvent>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QTextBlock>
#include <QUuid>

namespace {
void fit(QPlainTextEdit* input) {
    int lines = 0;
    for (auto block = input->document()->begin(); block.isValid(); block = block.next())
        lines += block.lineCount();
    input->setFixedHeight(input->fontMetrics().lineSpacing() * qBound(1, lines, 6) + 12);
}
} // namespace

class MessagePane::State::Editor final : public QPlainTextEdit {
    State& state;

  public:
    explicit Editor(State& owner) : state(owner) {}

  protected:
    void resizeEvent(QResizeEvent* event) override {
        QPlainTextEdit::resizeEvent(event);
        fit(this);
    }
    void keyPressEvent(QKeyEvent* event) override {
        if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) &&
            !(event->modifiers() & Qt::ShiftModifier))
            state.submit();
        else if (event->key() == Qt::Key_Escape)
            state.cancelDraft();
        else
            QPlainTextEdit::keyPressEvent(event);
    }
    bool canInsertFromMimeData(const QMimeData* data) const override {
        return data->hasImage() || data->hasUrls() || QPlainTextEdit::canInsertFromMimeData(data);
    }
    void insertFromMimeData(const QMimeData* data) override {
        if (data->hasImage() ||
            (data->hasUrls() && !data->urls().isEmpty() && data->urls().first().isLocalFile()))
            state.attachMime(data);
        else
            QPlainTextEdit::insertFromMimeData(data);
    }
};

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
    input = new Editor(*this);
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
        fit(input);
        updateComposer();
        const auto now = QDateTime::currentMSecsSinceEpoch();
        if (current() && now - lastTyping > 2000 && !d.edit && !d.body.isEmpty()) {
            lastTyping = now;
            emit pane->request({{"type", "typing"}, {"channel", current()}});
        }
    });
    connect(&typingTimer, &QTimer::timeout, this, [this] { showTyping(); });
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
        fit(input);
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
            emit pane->messageSent(it.key());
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
