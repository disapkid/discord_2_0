#include "ui/window.hpp"
#include "application/media.hpp"
#include "app/version.hpp"
#include <gtest/gtest.h>
#include <QApplication>
#include <QDialog>
#include <QLineEdit>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBrowser>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QUuid>
#include <memory>

namespace {
void registerUser(QWidget& window, const QString& name) {
    window.show();
    auto address = window.findChild<QLineEdit*>("server");
    auto nickname = window.findChild<QLineEdit*>("nickname");
    auto password = window.findChild<QLineEdit*>("password");
    auto invite = window.findChild<QLineEdit*>("invite");
    ASSERT_TRUE(address && nickname && password && invite);
    const auto args = QCoreApplication::arguments();
    address->setText(args[1] + "/#invite=" + args[2]);
    ASSERT_TRUE(invite->isVisible());
    ASSERT_FALSE(QUrl(address->text()).hasFragment());
    ASSERT_TRUE(invite->text() == args[2]);
    nickname->setText(name);
    password->setText(QUuid::createUuid().toString());
    QTest::keyClick(password, Qt::Key_Return);
    ASSERT_TRUE(QTest::qWaitFor([&] { return window.windowTitle() == "общий  ·  Доскорд"; }, 10000));
    EXPECT_TRUE(password->text().isEmpty());
    EXPECT_TRUE(invite->text().isEmpty());
}

bool hasMessage(QWidget& window, const QString& text) {
    for (auto* body : window.findChildren<QTextBrowser*>())
        if (body->isVisible() && body->toPlainText() == text)
            return true;
    return false;
}

void selectChannel(QWidget& window, const QString& name) {
    // Changing channels rebuilds the navigation buttons on the next event loop turn.
    QPushButton* channel = nullptr;
    ASSERT_TRUE(QTest::qWaitFor([&] {
        for (auto* button : window.findChildren<QPushButton*>())
            if (button->isVisible() && button->accessibleName() == name) {
                channel = button;
                return true;
            }
        return false;
    }));
    QTest::mouseClick(channel, Qt::LeftButton);
    ASSERT_TRUE(QTest::qWaitFor([&] { return window.windowTitle() == name + "  ·  Доскорд"; }));
}

TEST(Chat, InviteRegisterDeliverAndReloadHistory) {
    std::unique_ptr<QWidget> sender(createWindow()), reader(createWindow());
    QSignalSpy senderCues(sender.get(), SIGNAL(soundRequested(Media::Cue)));
    QSignalSpy readerCues(reader.get(), SIGNAL(soundRequested(Media::Cue)));
    ASSERT_TRUE(senderCues.isValid() && readerCues.isValid());
    ASSERT_NO_FATAL_FAILURE(registerUser(*sender, "Анна"));
    ASSERT_NO_FATAL_FAILURE(registerUser(*reader, "Борис"));

    const QString text = "Привет, Борис!";
    auto input = sender->findChild<QPlainTextEdit*>("messageInput");
    ASSERT_TRUE(input && input->isVisible() && !input->isReadOnly());
    input->setPlainText(text);
    QTest::keyClick(input, Qt::Key_Return);
    ASSERT_TRUE(QTest::qWaitFor([&] { return hasMessage(*reader, text); }, 8000));
    EXPECT_TRUE(QTest::qWaitFor([&] { return input->toPlainText().isEmpty() && hasMessage(*sender, text); }));
    ASSERT_EQ(senderCues.size(), 1);
    EXPECT_EQ(senderCues.first().first().value<Media::Cue>(), Media::Cue::Sent);

    ASSERT_NO_FATAL_FAILURE(selectChannel(*reader, "игры"));
    ASSERT_TRUE(QTest::qWaitFor([&] { return !hasMessage(*reader, text); }));
    ASSERT_NO_FATAL_FAILURE(selectChannel(*reader, "общий"));
    EXPECT_TRUE(QTest::qWaitFor([&] { return hasMessage(*reader, text); }, 8000));
    EXPECT_TRUE(readerCues.isEmpty());

    ASSERT_NO_FATAL_FAILURE(selectChannel(*sender, "Борис"));
    const QString direct = "Это личное сообщение";
    input->setPlainText(direct);
    QTest::keyClick(input, Qt::Key_Return);
    ASSERT_TRUE(QTest::qWaitFor([&] { return input->toPlainText().isEmpty() && hasMessage(*sender, direct); }));
    ASSERT_NO_FATAL_FAILURE(selectChannel(*sender, "общий"));
    ASSERT_TRUE(QTest::qWaitFor([&] { return hasMessage(*sender, text); }, 8000));
    EXPECT_EQ(senderCues.size(), 1);
}

TEST(Chat, UpdateDialogFromLoginAndSettings) {
    std::unique_ptr<QWidget> window(createWindow());
    window->show();
    auto* panel = window->findChild<QDialog*>("updates");
    ASSERT_TRUE(panel && !panel->isVisible());
    auto* check = panel->findChild<QPushButton*>("checkUpdates");
    ASSERT_TRUE(check);
    QPushButton* link = nullptr;
    for (auto* button : window->findChildren<QPushButton*>())
        if (button->isVisible() && button->text().contains(krugVersion) &&
            button->text().contains("Обновления"))
            link = button;
    ASSERT_TRUE(link);
    QTest::mouseClick(link, Qt::LeftButton);
    ASSERT_TRUE(QTest::qWaitFor([&] { return check->isVisible() && check->isEnabled(); }));
    panel->reject();

    ASSERT_NO_FATAL_FAILURE(registerUser(*window, "Вера"));
    QToolButton* settings = nullptr;
    for (auto* button : window->findChildren<QToolButton*>())
        if (button->isVisible() && button->accessibleName() == "Настройки")
            settings = button;
    ASSERT_TRUE(settings);
    // Select the action inside the nested event loop of QMenu::exec().
    QTimer::singleShot(0, window.get(), [&] {
        auto* menu = window->findChild<QMenu*>();
        ASSERT_TRUE(menu);
        for (auto* item : menu->actions()) {
            if (item->text() == "Обновления Доскорда") {
                QTest::mouseClick(menu, Qt::LeftButton, {}, menu->actionGeometry(item).center());
                break;
            }
        }
        if (menu->isVisible())
            menu->close();
    });
    QTest::mouseClick(settings, Qt::LeftButton);
    EXPECT_TRUE(QTest::qWaitFor([&] { return check->isVisible() && check->isEnabled(); }));
}
} // namespace
