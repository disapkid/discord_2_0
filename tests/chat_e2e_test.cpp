#include "ui/window.hpp"
#include <gtest/gtest.h>
#include <QApplication>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBrowser>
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
    ASSERT_NO_FATAL_FAILURE(registerUser(*sender, "Анна"));
    ASSERT_NO_FATAL_FAILURE(registerUser(*reader, "Борис"));

    const QString text = "Привет, Борис!";
    auto input = sender->findChild<QPlainTextEdit*>("messageInput");
    ASSERT_TRUE(input && input->isVisible() && !input->isReadOnly());
    input->setPlainText(text);
    QTest::keyClick(input, Qt::Key_Return);
    ASSERT_TRUE(QTest::qWaitFor([&] { return hasMessage(*reader, text); }, 8000));
    EXPECT_TRUE(QTest::qWaitFor([&] { return input->toPlainText().isEmpty() && hasMessage(*sender, text); }));

    ASSERT_NO_FATAL_FAILURE(selectChannel(*reader, "игры"));
    ASSERT_TRUE(QTest::qWaitFor([&] { return !hasMessage(*reader, text); }));
    ASSERT_NO_FATAL_FAILURE(selectChannel(*reader, "общий"));
    EXPECT_TRUE(QTest::qWaitFor([&] { return hasMessage(*reader, text); }, 8000));
}
} // namespace

int main(int argc, char** argv) {
    testing::InitGoogleTest(&argc, argv);
    QApplication app(argc, argv);
    app.setOrganizationName("KrugTest");
    app.setApplicationName("ChatE2E");
    app.setApplicationDisplayName("Доскорд");
    QTemporaryDir tmp;
    if (!tmp.isValid() || argc != 3 || QUrl(app.arguments()[1]).host() != "127.0.0.1")
        return 2;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, tmp.path());
    QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, tmp.path());
    QSettings().setValue("autoUpdate", false);
    QSettings().setValue("notices", false);
    return RUN_ALL_TESTS();
}
