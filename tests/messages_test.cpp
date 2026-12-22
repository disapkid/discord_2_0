#include <gtest/gtest.h>
#include "ui/messages.hpp"
#include "ui/detail/source_picker.hpp"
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
#include <QSignalSpy>
#include <QStyleFactory>
#include <QTest>
#include <QTextBrowser>
#include <QToolButton>
#include <iostream>

QJsonObject item(int id, int user, QString text) {
    return {{"id", id},
            {"user", user},
            {"body", text},
            {"nonce", QString::number(id)},
            {"time", QDateTime::currentMSecsSinceEpoch() - (55 - id) * 1500000},
            {"channel", 1}};
}

TEST(Messages, HistoryComposerAndRowActions) {
    MessagePane pane;
    QSignalSpy sentEvents(&pane, &MessagePane::messageSent);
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
    ASSERT_TRUE(command["type"] == "history");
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
    ASSERT_TRUE(scroll);
    auto sb = scroll->verticalScrollBar();
    qInfo() << sb->value() << sb->maximum();
    ASSERT_TRUE(sb->value() == sb->maximum() && sb->maximum() > 0);
    for (auto* body : pane.findChildren<QTextBrowser*>()) {
        ASSERT_TRUE(body->document()->size().height() <= body->viewport()->height() &&
                    body->verticalScrollBar()->value() == 0);
        ASSERT_TRUE(body->document()->size().width() <= body->viewport()->width() &&
                    body->horizontalScrollBar()->value() == 0);
    }
    sb->setValue(0);
    ASSERT_TRUE(command["before"] == 6);
    QJsonArray older;
    for (int id = 1; id <= 5; ++id)
        older.append(item(id, 2, "История"));
    pane.handle({{"type", "history"}, {"channel", 1}, {"messages", older}, {"before", 6}});
    QTest::qWait(100);
    ASSERT_TRUE(sb->value() > 0 && sb->value() < sb->maximum());
    const int position = sb->value();
    pane.handle({{"type", "message"}, {"message", item(56, 2, "Привет")}});
    QTest::qWait(100);
    ASSERT_TRUE(qAbs(sb->value() - position) <= 2);
    auto down = pane.findChild<QPushButton*>("newer");
    ASSERT_TRUE(down->isVisible());
    down->click();
    QTest::qWait(100);
    ASSERT_TRUE(sb->value() == sb->maximum());
    const auto input = pane.findChild<QPlainTextEdit*>("messageInput");
    ASSERT_TRUE(input);
    int commands = 0;
    QObject::connect(&pane, &MessagePane::banRequested, &pane, [&] { ++commands; });
    for (auto phrase : {"Керсер, забань нахуй этого долбаеба", "КЕРСЕР,   забань нахуй этого долбаёба!"}) {
        input->setPlainText(phrase);
        command = {};
        QTest::keyClick(input, Qt::Key_Return);
        ASSERT_TRUE(command.isEmpty() && input->toPlainText().isEmpty());
    }
    ASSERT_TRUE(commands == 2);
    pane.setUsers(1, QJsonArray{QJsonObject{{"id", 1}, {"name", "Михаил"}, {"role", "member"}},
                                QJsonObject{{"id", 2}, {"name", "Лиза"}, {"role", "member"}}});
    input->setPlainText("Керсер, забань нахуй этого долбаеба");
    command = {};
    QTest::keyClick(input, Qt::Key_Return);
    ASSERT_TRUE(commands == 2 && command.isEmpty() && input->toPlainText().isEmpty());
    pane.setUsers(1, QJsonArray{QJsonObject{{"id", 1}, {"name", "Михаил"}, {"role", "owner"}},
                                QJsonObject{{"id", 2}, {"name", "Лиза"}, {"role", "member"}}});
    input->insertPlainText("привет");
    QTest::keyClick(input, Qt::Key_Return, Qt::ShiftModifier);
    input->insertPlainText("друг");
    ASSERT_TRUE(input->toPlainText() == "привет\nдруг");
    QTest::keyClick(input, Qt::Key_Return);
    ASSERT_TRUE(command["type"] == "post" && command["body"] == "привет\nдруг");
    const auto nonce = command["nonce"];
    pane.handle({{"type", "error"}, {"nonce", nonce}, {"op", "post"}});
    ASSERT_TRUE(!input->isReadOnly() && !input->toPlainText().isEmpty());
    QTest::keyClick(input, Qt::Key_Return);
    ASSERT_TRUE(command["nonce"] == nonce);
    EXPECT_TRUE(sentEvents.isEmpty());
    auto sent = item(57, 1, command["body"].toString());
    sent["nonce"] = nonce;
    pane.handle({{"type", "message"}, {"message", sent}});
    pane.handle({{"type", "message"}, {"message", sent}});
    ASSERT_EQ(sentEvents.size(), 1);
    EXPECT_EQ(sentEvents.takeFirst().first().toInt(), 1);
    ASSERT_TRUE(!input->isReadOnly() && input->toPlainText().isEmpty());
    QImage snap(10, 10, QImage::Format_RGB32);
    snap.fill(Qt::red);
    QApplication::clipboard()->setImage(snap);
    input->paste();
    QTest::keyClick(input, Qt::Key_Return);
    ASSERT_TRUE(!uploaded.isEmpty() && QFileInfo::exists(uploaded));
    pane.uploaded(uploadNonce, true);
    pane.uploaded(uploadNonce, true);
    ASSERT_EQ(sentEvents.size(), 1);
    EXPECT_EQ(sentEvents.takeFirst().first().toInt(), 1);
    ASSERT_TRUE(!QFileInfo::exists(uploaded));
    auto longBody = item(58, 2, QString(900, 'a'));
    pane.handle({{"type", "message"}, {"message", longBody}});
    pane.resize(420, 550);
    QTest::qWait(250);
    for (auto* body : pane.findChildren<QTextBrowser*>()) {
        if (body->verticalScrollBar()->maximum())
            qInfo() << body->size() << body->isVisible() << body->viewport()->size()
                    << body->toPlainText().left(60) << body->document()->size()
                    << body->verticalScrollBar()->maximum();
        ASSERT_TRUE(body->document()->size().height() <= body->viewport()->height() &&
                    body->verticalScrollBar()->value() == 0);
        ASSERT_TRUE(body->document()->size().width() <= body->viewport()->width() &&
                    body->horizontalScrollBar()->value() == 0);
    }
    pane.search();
    auto query = pane.findChild<QLineEdit*>();
    ASSERT_TRUE(query && query->isVisible());
    query->setText("Ура");
    QTest::qWait(400);
    ASSERT_TRUE(command["type"] == "search");
    pane.handle(
        {{"type", "search"}, {"channel", 1}, {"query", "Ура"}, {"messages", QJsonArray{batch.last()}}});
    QTest::qWait(100);
    pane.pins();
    ASSERT_TRUE(command["type"] == "pins");
    pane.handle({{"type", "pins"}, {"channel", 1}, {"messages", QJsonArray{batch[48]}}});
    QTest::qWait(100);
    pane.pins();
    input->insertPlainText("мой черновик");
    pane.openChannel({{"id", 2}, {"name", "другой"}});
    ASSERT_TRUE(input->toPlainText().isEmpty());
    pane.openChannel(room);
    ASSERT_TRUE(input->toPlainText() == "мой черновик");
    auto one = item(61, 1, "Мой текст");
    auto two = item(62, 2, "Текст собеседника");
    pane.handle({{"type", "history"}, {"channel", 1}, {"messages", QJsonArray{one, two}}});
    QTest::qWait(100);
    auto rows = pane.findChildren<QFrame*>("messageRow");
    ASSERT_TRUE(rows.size() == 2);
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
    ASSERT_TRUE(edit && edit->isVisible());
    edit->click();
    ASSERT_TRUE(input->toPlainText() == "Мой текст");
    input->insertPlainText(" после правки");
    QTest::keyClick(input, Qt::Key_Return);
    ASSERT_TRUE(command["type"] == "edit" && command["id"] == 61);
    one["body"] = command["body"];
    one["edited"] = true;
    pane.handle({{"type", "message"}, {"message", one}});
    EXPECT_TRUE(sentEvents.isEmpty());
    ASSERT_TRUE(input->toPlainText() == "мой черновик");
    enter(rows[1]);
    ASSERT_TRUE(!findCommand(rows[1], "Изменить"));
    auto pin = findCommand(rows[1], "Закрепить");
    ASSERT_TRUE(pin && pin->isVisible());
    pin->click();
    ASSERT_TRUE(command["type"] == "pin" && command["id"] == 62);
    auto answer = findCommand(rows[1], "Ответить");
    ASSERT_TRUE(answer && answer->isVisible());
    answer->click();
    QTest::keyClick(input, Qt::Key_Return);
    ASSERT_TRUE(command["type"] == "post" && command["reply"] == 62);
    auto msg = item(63, 1, "мой черновик");
    msg["nonce"] = command["nonce"];
    pane.handle({{"type", "message"}, {"message", msg}});
    EXPECT_EQ(sentEvents.size(), 1);
    ASSERT_TRUE(input->toPlainText().isEmpty());
    auto react = findCommand(rows[1], "Реакция");
    ASSERT_TRUE(react && react->isVisible());
    react->click();
    QTest::qWait(50);
    auto picker = pane.findChild<QWidget*>("emojiPicker");
    ASSERT_TRUE(picker && picker->isVisible());
    picker->findChildren<QPushButton*>().first()->click();
    ASSERT_TRUE(command["type"] == "react" && command["emoji"] == "👍" && command["id"] == 62);
    auto remove = findCommand(rows[1], "Удалить");
    ASSERT_TRUE(remove);
    remove->click();
    QTest::qWait(50);
    auto dialog = pane.findChild<QMessageBox*>();
    ASSERT_TRUE(dialog && dialog->isVisible());
    dialog->button(QMessageBox::Yes)->click();
    ASSERT_TRUE(command["type"] == "delete" && command["id"] == 62);
    pane.handle({{"type", "deleted"}, {"channel", 1}, {"id", 62}});
    QTest::qWait(100);
    ASSERT_TRUE(pane.findChildren<QFrame*>("messageRow").size() == 2);
    qInfo() << "MessagePane tests passed";
}

TEST(SourcePicker, SeparatesScreensAndWindowsWithNumberedScreens) {
    const QList<ui::PickerScreen> screens{
        {"Mi Monitor", QSize(2560, 1440)},
        {"PHL 243V7", QSize(1920, 1080)},
    };
    const QStringList windows{"Google Chrome", "Steam"};

    ui::PickerChoice screenChoice;
    auto* dialog = ui::buildSourceDialog(nullptr, screens, windows, 1,
                                         [&](ui::PickerChoice picked) { screenChoice = picked; });
    auto* tabs = dialog->findChild<QTabWidget*>("sourceTabs");
    auto* screenList = dialog->findChild<QListWidget*>("screenList");
    auto* windowList = dialog->findChild<QListWidget*>("windowList");
    auto* buttons = dialog->findChild<QDialogButtonBox*>();
    ASSERT_TRUE(tabs && screenList && windowList && buttons);

    EXPECT_EQ(tabs->count(), 2);
    EXPECT_EQ(tabs->tabText(0), "Экраны");
    EXPECT_EQ(tabs->tabText(1), "Окна");
    EXPECT_EQ(tabs->currentIndex(), 0);

    ASSERT_EQ(screenList->count(), 2);
    EXPECT_EQ(screenList->item(0)->text(), "Экран 1");
    EXPECT_EQ(screenList->item(1)->text(), "Экран 2");
    EXPECT_TRUE(screenList->item(0)->toolTip().contains("2560"));

    ASSERT_EQ(windowList->count(), 2);
    EXPECT_EQ(windowList->item(0)->text(), "Google Chrome");
    EXPECT_EQ(windowList->item(1)->text(), "Steam");

    screenList->setCurrentRow(1);
    dialog->accept();
    QCoreApplication::processEvents();
    EXPECT_TRUE(screenChoice.accepted);
    EXPECT_FALSE(screenChoice.isWindow);
    EXPECT_EQ(screenChoice.index, 1);

    ui::PickerChoice windowChoice;
    auto* dialog2 = ui::buildSourceDialog(nullptr, screens, windows, 1,
                                          [&](ui::PickerChoice picked) { windowChoice = picked; });
    auto* tabs2 = dialog2->findChild<QTabWidget*>("sourceTabs");
    auto* windowList2 = dialog2->findChild<QListWidget*>("windowList");
    ASSERT_TRUE(tabs2 && windowList2);
    tabs2->setCurrentIndex(1);
    windowList2->setCurrentRow(1);
    dialog2->accept();
    QCoreApplication::processEvents();
    EXPECT_TRUE(windowChoice.accepted);
    EXPECT_TRUE(windowChoice.isWindow);
    EXPECT_EQ(windowChoice.index, 1);

    auto* emptyWindowsDialog = ui::buildSourceDialog(nullptr, screens, {}, 1, {});
    auto* tabs3 = emptyWindowsDialog->findChild<QTabWidget*>("sourceTabs");
    auto* buttons3 = emptyWindowsDialog->findChild<QDialogButtonBox*>();
    ASSERT_TRUE(tabs3 && buttons3);
    auto* ok3 = buttons3->button(QDialogButtonBox::Ok);
    ASSERT_TRUE(ok3);
    EXPECT_TRUE(ok3->isEnabled());
    tabs3->setCurrentIndex(1);
    EXPECT_FALSE(ok3->isEnabled());
    tabs3->setCurrentIndex(0);
    EXPECT_TRUE(ok3->isEnabled());
    emptyWindowsDialog->reject();
    QCoreApplication::processEvents();
}

TEST(SourcePicker, ClearingSelectionDisablesConfirmAndBlocksAccept) {
    const QList<ui::PickerScreen> screens{
        {"Mi Monitor", QSize(2560, 1440)},
        {"PHL 243V7", QSize(1920, 1080)},
    };
    const QStringList windows{"Google Chrome", "Steam"};

    auto verifyTabDeselect = [&](int tabIndex, const char* listName, bool expectWindow) {
        ui::PickerChoice choice;
        bool finished = false;
        auto* dialog = ui::buildSourceDialog(nullptr, screens, windows, 1, [&](ui::PickerChoice picked) {
            choice = picked;
            finished = true;
        });
        dialog->show();
        QCoreApplication::processEvents();

        auto* tabs = dialog->findChild<QTabWidget*>("sourceTabs");
        auto* list = dialog->findChild<QListWidget*>(listName);
        auto* buttons = dialog->findChild<QDialogButtonBox*>();
        ASSERT_TRUE(tabs && list && buttons);
        auto* ok = buttons->button(QDialogButtonBox::Ok);
        ASSERT_TRUE(ok);

        tabs->setCurrentIndex(tabIndex);
        QCoreApplication::processEvents();
        ASSERT_TRUE(ok->isEnabled());
        ASSERT_EQ(list->currentRow(), 0);
        ASSERT_EQ(list->selectedItems().size(), 1);

        // Deselect via Ctrl+click: currentRow stays 0 while selectedItems becomes empty.
        const QPoint center = list->visualItemRect(list->item(0)).center();
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::ControlModifier, center);
        QCoreApplication::processEvents();
        EXPECT_TRUE(list->selectedItems().isEmpty());
        EXPECT_FALSE(ok->isEnabled());

        // Clicking OK or accepting programmatically without selection must not pick a source.
        ok->click();
        QCoreApplication::processEvents();
        EXPECT_FALSE(finished);

        // Re-selecting item 1 re-enables OK and confirms the chosen source.
        const QPoint secondCenter = list->visualItemRect(list->item(1)).center();
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, secondCenter);
        QCoreApplication::processEvents();
        EXPECT_TRUE(ok->isEnabled());
        ok->click();
        QCoreApplication::processEvents();
        EXPECT_TRUE(finished);
        EXPECT_TRUE(choice.accepted);
        EXPECT_EQ(choice.isWindow, expectWindow);
        EXPECT_EQ(choice.index, 1);
    };

    verifyTabDeselect(0, "screenList", false);
    verifyTabDeselect(1, "windowList", true);

    // Direct accept() while selection is cleared must still report unaccepted / -1.
    ui::PickerChoice emptyChoice{true, false, 0, 0};
    auto* dialog = ui::buildSourceDialog(nullptr, screens, windows, 1,
                                         [&](ui::PickerChoice picked) { emptyChoice = picked; });
    auto* screenList = dialog->findChild<QListWidget*>("screenList");
    ASSERT_TRUE(screenList);
    screenList->clearSelection();
    dialog->accept();
    QCoreApplication::processEvents();
    EXPECT_FALSE(emptyChoice.accepted);
    EXPECT_EQ(emptyChoice.index, -1);

    // Non-Windows platforms pass through non-empty window titles without Windows-specific exclusions.
    const QStringList literalTitles{"Program Manager", "Window 0x1234"};
    auto* literalDialog = ui::buildSourceDialog(nullptr, screens, literalTitles, 1, {});
    auto* literalList = literalDialog->findChild<QListWidget*>("windowList");
    ASSERT_TRUE(literalList);
    ASSERT_EQ(literalList->count(), 2);
    EXPECT_EQ(literalList->item(0)->text(), "Program Manager");
    EXPECT_EQ(literalList->item(1)->text(), "Window 0x1234");
    literalDialog->reject();
    QCoreApplication::processEvents();
}
