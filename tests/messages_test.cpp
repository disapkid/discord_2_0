#include "ui/messages.hpp"
#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QStyleFactory>
#include <QTest>
#include <QTextBrowser>
#include <QToolButton>
#include <iostream>

#define CHECK(condition)                                                                                     \
    if (!(condition)) {                                                                                      \
        std::cerr << "Failed at " << __LINE__ << ": " #condition << std::endl;                               \
        return 1;                                                                                            \
    }
QJsonObject item(int id, int user, QString text) {
    return {{"id", id},
            {"user", user},
            {"body", text},
            {"nonce", QString::number(id)},
            {"time", QDateTime::currentMSecsSinceEpoch() - (55 - id) * 1500000},
            {"channel", 1}};
}

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setStyle(QStyleFactory::create("Fusion"));
    auto font = app.font();
    font.setPixelSize(14);
    app.setFont(font);
    MessagePane pane;
    pane.resize(640, 680);
    pane.show();
    QJsonObject command;
    QString uploaded, uploadNonce;
    QObject::connect(&pane, &MessagePane::request, &pane, [&](QJsonObject obj) { command = obj; });
    QObject::connect(&pane, &MessagePane::notice, &pane, [](const QString& msg) { qInfo() << msg; });
    QObject::connect(&pane, &MessagePane::upload, &pane, [&](int, QString path, QString, QString nonce, int) {
        uploaded = path;
        uploadNonce = nonce;
    });
    pane.setUsers(1, QJsonArray{QJsonObject{{"id", 1}, {"name", "Михаил"}, {"role", "owner"}},
                                QJsonObject{{"id", 2}, {"name", "Лиза"}, {"role", "member"}}});
    QJsonObject room = {{"id", 1}, {"name", "общий"}};
    pane.openChannel(room);
    CHECK(command["type"] == "history");
    pane.handle({{"type", "history"}, {"channel", 1}, {"messages", QJsonArray{}}});
    QTest::qWait(100);
    QJsonArray batch;
    for (int i = 6; i <= 55; i++) {
        auto m = item(i, 1 + i % 2, "Сообщение " + QString::number(i));
        if (i == 52) {
            m["body"] = "Всем привет! Сегодня собираемся в 8 часов?\nhttps://example.org/ "
                        "<script>alert('123')</script>";
            m["reactions"] = QJsonObject{{"❤️", QJsonArray{1}}, {"👍", QJsonArray{1, 2}}};
        }
        if (i == 53) {
            m["body"] = "Да, я за!";
            m["reply"] = 52;
        }
        if (i == 54) {
            m["body"] = "Держи ссылку на документ, я его закрепил в чате.";
            m["pinned"] = true;
            m["file"] = QJsonObject{{"name", "Обзор.pdf"}, {"id", "x"}, {"size", 1500}};
        }
        if (i == 55)
            m["body"] = "Ура!";
        batch.append(m);
    }
    pane.handle({{"type", "history"}, {"channel", 1}, {"messages", batch}});
    QTest::qWait(250);
    auto scroll = pane.findChild<QScrollArea*>("messageScroll");
    CHECK(scroll);
    auto sb = scroll->verticalScrollBar();
    qInfo() << sb->value() << sb->maximum();
    CHECK(sb->value() == sb->maximum() && sb->maximum() > 0);
    for (auto* body : pane.findChildren<QTextBrowser*>()) {
        CHECK(body->document()->size().height() <= body->viewport()->height() &&
              body->verticalScrollBar()->value() == 0);
        CHECK(body->document()->size().width() <= body->viewport()->width() &&
              body->horizontalScrollBar()->value() == 0);
    }
    sb->setValue(0);
    CHECK(command["before"] == 6);
    QJsonArray older;
    for (int id = 1; id <= 5; ++id)
        older.append(item(id, 2, "История"));
    pane.handle({{"type", "history"}, {"channel", 1}, {"messages", older}, {"before", 6}});
    QTest::qWait(100);
    CHECK(sb->value() > 0 && sb->value() < sb->maximum());
    const int position = sb->value();
    pane.handle({{"type", "message"}, {"message", item(56, 2, "Привет")}});
    QTest::qWait(100);
    CHECK(qAbs(sb->value() - position) <= 2);
    auto down = pane.findChild<QPushButton*>("newer");
    CHECK(down->isVisible());
    down->click();
    QTest::qWait(100);
    CHECK(sb->value() == sb->maximum());
    const auto input = pane.findChild<QPlainTextEdit*>("messageInput");
    CHECK(input);
    int commands = 0;
    QObject::connect(&pane, &MessagePane::banRequested, &pane, [&] { ++commands; });
    for (auto phrase : {"Керсер, забань нахуй этого долбаеба", "КЕРСЕР,   забань нахуй этого долбаёба!"}) {
        input->setPlainText(phrase);
        command = {};
        QTest::keyClick(input, Qt::Key_Return);
        CHECK(command.isEmpty() && input->toPlainText().isEmpty());
    }
    CHECK(commands == 2);
    pane.setUsers(1, QJsonArray{QJsonObject{{"id", 1}, {"name", "Михаил"}, {"role", "member"}},
                                QJsonObject{{"id", 2}, {"name", "Лиза"}, {"role", "member"}}});
    input->setPlainText("Керсер, забань нахуй этого долбаеба");
    command = {};
    QTest::keyClick(input, Qt::Key_Return);
    CHECK(commands == 2 && command.isEmpty() && input->toPlainText().isEmpty());
    pane.setUsers(1, QJsonArray{QJsonObject{{"id", 1}, {"name", "Михаил"}, {"role", "owner"}},
                                QJsonObject{{"id", 2}, {"name", "Лиза"}, {"role", "member"}}});
    input->insertPlainText("привет");
    QTest::keyClick(input, Qt::Key_Return, Qt::ShiftModifier);
    input->insertPlainText("друг");
    CHECK(input->toPlainText() == "привет\nдруг");
    QTest::keyClick(input, Qt::Key_Return);
    CHECK(command["type"] == "post" && command["body"] == "привет\nдруг");
    const auto nonce = command["nonce"];
    pane.handle({{"type", "error"}, {"nonce", nonce}, {"op", "post"}});
    CHECK(!input->isReadOnly() && !input->toPlainText().isEmpty());
    QTest::keyClick(input, Qt::Key_Return);
    CHECK(command["nonce"] == nonce);
    auto sent = item(57, 1, command["body"].toString());
    sent["nonce"] = nonce;
    pane.handle({{"type", "message"}, {"message", sent}});
    CHECK(!input->isReadOnly() && input->toPlainText().isEmpty());
    QImage snap(10, 10, QImage::Format_RGB32);
    snap.fill(Qt::red);
    QApplication::clipboard()->setImage(snap);
    input->paste();
    QTest::keyClick(input, Qt::Key_Return);
    CHECK(!uploaded.isEmpty() && QFileInfo::exists(uploaded));
    pane.uploaded(uploadNonce, true);
    CHECK(!QFileInfo::exists(uploaded));
    auto longBody = item(58, 2, QString(900, 'a'));
    pane.handle({{"type", "message"}, {"message", longBody}});
    pane.resize(420, 550);
    QTest::qWait(250);
    for (auto* body : pane.findChildren<QTextBrowser*>()) {
        if (body->verticalScrollBar()->maximum())
            qInfo() << body->size() << body->isVisible() << body->viewport()->size()
                    << body->toPlainText().left(60) << body->document()->size()
                    << body->verticalScrollBar()->maximum();
        CHECK(body->document()->size().height() <= body->viewport()->height() &&
              body->verticalScrollBar()->value() == 0);
        CHECK(body->document()->size().width() <= body->viewport()->width() &&
              body->horizontalScrollBar()->value() == 0);
    }
    pane.search();
    auto query = pane.findChild<QLineEdit*>();
    CHECK(query && query->isVisible());
    query->setText("Ура");
    QTest::qWait(400);
    CHECK(command["type"] == "search");
    pane.handle(
        {{"type", "search"}, {"channel", 1}, {"query", "Ура"}, {"messages", QJsonArray{batch.last()}}});
    QTest::qWait(100);
    pane.pins();
    CHECK(command["type"] == "pins");
    pane.handle({{"type", "pins"}, {"channel", 1}, {"messages", QJsonArray{batch[48]}}});
    QTest::qWait(100);
    pane.pins();
    input->insertPlainText("мой черновик");
    pane.openChannel({{"id", 2}, {"name", "другой"}});
    CHECK(input->toPlainText().isEmpty());
    pane.openChannel(room);
    CHECK(input->toPlainText() == "мой черновик");
    auto one = item(61, 1, "Мой текст");
    auto two = item(62, 2, "Текст собеседника");
    pane.handle({{"type", "history"}, {"channel", 1}, {"messages", QJsonArray{one, two}}});
    QTest::qWait(100);
    auto rows = pane.findChildren<QFrame*>("messageRow");
    CHECK(rows.size() == 2);
    auto findCommand = [](QWidget* row, QString cmd) -> QToolButton* {
        for (auto* btn : row->findChildren<QToolButton*>())
            if (btn->toolTip() == cmd)
                return btn;
        return nullptr;
    };
    auto enter = [](QWidget* row) {
        QEnterEvent ev(QPoint(2, 2), QPoint(2, 2), row->mapToGlobal(QPoint(2, 2)));
        QApplication::sendEvent(row, &ev);
        QTest::qWait(60);
    };
    enter(rows[0]);
    auto edit = findCommand(rows[0], "Изменить");
    CHECK(edit && edit->isVisible());
    edit->click();
    CHECK(input->toPlainText() == "Мой текст");
    input->insertPlainText(" после правки");
    QTest::keyClick(input, Qt::Key_Return);
    CHECK(command["type"] == "edit" && command["id"] == 61);
    one["body"] = command["body"];
    one["edited"] = true;
    pane.handle({{"type", "message"}, {"message", one}});
    CHECK(input->toPlainText() == "мой черновик");
    enter(rows[1]);
    CHECK(!findCommand(rows[1], "Изменить"));
    auto pin = findCommand(rows[1], "Закрепить");
    CHECK(pin && pin->isVisible());
    pin->click();
    CHECK(command["type"] == "pin" && command["id"] == 62);
    auto answer = findCommand(rows[1], "Ответить");
    CHECK(answer && answer->isVisible());
    answer->click();
    QTest::keyClick(input, Qt::Key_Return);
    CHECK(command["type"] == "post" && command["reply"] == 62);
    auto msg = item(63, 1, "мой черновик");
    msg["nonce"] = command["nonce"];
    pane.handle({{"type", "message"}, {"message", msg}});
    CHECK(input->toPlainText().isEmpty());
    auto react = findCommand(rows[1], "Реакция");
    CHECK(react && react->isVisible());
    react->click();
    QTest::qWait(50);
    auto picker = pane.findChild<QWidget*>("emojiPicker");
    CHECK(picker && picker->isVisible());
    picker->findChildren<QPushButton*>().first()->click();
    CHECK(command["type"] == "react" && command["emoji"] == "👍" && command["id"] == 62);
    auto remove = findCommand(rows[1], "Удалить");
    CHECK(remove);
    remove->click();
    QTest::qWait(50);
    auto dialog = pane.findChild<QMessageBox*>();
    CHECK(dialog && dialog->isVisible());
    dialog->button(QMessageBox::Yes)->click();
    CHECK(command["type"] == "delete" && command["id"] == 62);
    pane.handle({{"type", "deleted"}, {"channel", 1}, {"id", 62}});
    QTest::qWait(100);
    CHECK(pane.findChildren<QFrame*>("messageRow").size() == 2);
    qInfo() << "MessagePane tests passed";
}
