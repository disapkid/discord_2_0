// Integration test against an empty loopback server. Substitute the devices only.
#include "application/detail/media_state.hpp"
#include "ui/detail/window.hpp"
#include <QSignalSpy>
#include <QTest>
#include <algorithm>
#include <iostream>
#include <stdexcept>

struct MediaTest {
    static void enable(Media& m) {
        m.d->running = true;
        emit m.started();
    }
    static void share(Media& m, QColor color) {
        m.d->profile = screen::FullHD60;
        auto cast = m.d->prepare(screenKind);
        if (!cast)
            throw std::runtime_error("Screen not available");
        m.d->createSession(cast);
        QImage image(1920, 1080, QImage::Format_RGB32);
        image.fill(color);
        cast->sink->setVideoFrame(QVideoFrame(image));
        m.d->pumpScreen();
    }
    static bool silent(Media& m) { return m.d->stream.queue.isEmpty(); }
    static bool idle(Media& m) { return m.d->viewers.isEmpty() && silent(m) && !m.d->stream.source; }
    static bool allowsH264(Media& m) { return m.d->screenH264; }
};

namespace ui {
void require(bool ok, const char* why) {
    if (!ok)
        throw std::runtime_error(why);
}
template <class F> void until(F check, const char* why) {
    require(QTest::qWaitFor(check, 8000), why);
}

struct WatchTest {
    static void run(const QString& url, const QString& invite) {
        Window w, first, second;
        w.show();
        auto login = [&](Window& win, QString name) {
            win.net.login(url, name, QUuid::createUuid().toString(), invite);
            until(
                [&] {
                    return win.me && win.mediaReady && win.screenWatch && win.screenAudio && win.screenRepair;
                },
                "Login / handshake");
            win.pending = -1;
            MediaTest::enable(win.media);
            until([&] { return win.user(win.me)["room"].toInt() == -1; }, "Voice join");
        };
        if (qEnvironmentVariableIsSet("KRUG_UI_TEST_DIR")) {
            QTest::qWait(80);
            w.grab().save(QDir(qEnvironmentVariable("KRUG_UI_TEST_DIR")).filePath("welcome.png"));
        }
        login(w, "Иван");
        const auto labels = w.sidebar->findChildren<QLabel*>();
        require(std::any_of(labels.cbegin(), labels.cend(), [](const QLabel* label) {
                    return label->isVisible() && label->text() == "Доскорд";
                }),
                "Sidebar must show the application name");
        require(w.windowTitle() == w.chatTitle->text() + "  ·  Доскорд", "Unexpected chat window title");
        login(first, "Катя");
        login(second, "Миша");
        auto click = [&](Window& host) {
            QPushButton* button = nullptr;
            until(
                [&] {
                    for (auto* b : w.findChildren<QPushButton*>("watchStream"))
                        if (b->isVisible() && b->isEnabled() &&
                            b->accessibleName().contains(w.user(host.me)["name"].toString())) {
                            button = b;
                            return true;
                        }
                    return false;
                },
                "No visible watch button");
            button->click();
        };
        auto joined = [&](Window& host) {
            return w.watching == host.me && w.tiles.size() == 1 &&
                   w.tiles.contains(qint64(host.me) * 3 + 2) && w.watchBar->isVisible() &&
                   !w.watchTimer.isActive();
        };
        auto screenshot = [&](QWidget* view, const QString& name) {
            const auto directory = qEnvironmentVariable("KRUG_UI_TEST_DIR");
            if (directory.isEmpty())
                return;
            QTest::qWait(100);
            require(view->grab().save(QDir(directory).filePath(name + ".png")), "UI snapshot");
        };
        MediaTest::share(first.media, QColor("#254f7e"));
        MediaTest::share(second.media, QColor("#4c346f"));
        until([&] { return w.activeScreen(first.me) && w.activeScreen(second.me); }, "Discover live streams");
        require(!w.watching && w.videoBox->isHidden() && w.watchBar->isHidden() && MediaTest::idle(w.media),
                "Automatically opened screen");
        screenshot(&w, "room");
        if (qEnvironmentVariableIsSet("KRUG_UI_TEST_DIR")) {
            auto post = [&](Window& sender, const QString& body) {
                sender.net.send({{"type", "post"},
                                 {"channel", w.current},
                                 {"body", body},
                                 {"nonce", QUuid::createUuid().toString(QUuid::WithoutBraces)}});
                QTest::qWait(100);
            };
            post(first, "Мы уже в гостиной. Кто с нами?");
            post(second, "Я здесь! Показываю, где найти вход в пещеру.");
            post(w, "Миш, у тебя слышно игру?");
            post(second, "Да, звук включил. Нажми «Смотреть» рядом с моим именем.");
            post(first, "А у меня на экране карта. Можно переключаться между нами.");
            screenshot(&w, "preview");
        }
        Window fourth;
        login(fourth, "Саша");
        until([&] { return w.user(fourth.me)["room"].toInt() == -1; }, "Fourth participant");
        if (qEnvironmentVariableIsSet("KRUG_UI_TEST_DIR")) {
            fourth.net.send({{"type", "post"},
                             {"channel", w.current},
                             {"body", "Я с вами. Карту вижу!"},
                             {"nonce", QUuid::createUuid().toString(QUuid::WithoutBraces)}});
            screenshot(&w, "group");
        }
        click(first);
        until([&] { return joined(first); }, "Watch first");
        require(!first.sendSound->isChecked() && !w.streamVolume->isVisible(), "Audio must be opt-in");
        // Mark a synthetic source as audible without opening a native loopback device.
        require(first.net.send({{"type", "voice"},
                                {"room", -1},
                                {"active", true},
                                {"screen", true},
                                {"screenAudio", true},
                                {"screenHD", true},
                                {"screenVP8", true}}),
                "Sound announcement");
        until([&] { return w.streamVolume->isVisible(); }, "Sound controls");
        first.net.sendAudio(QByteArray("KSA1") + QByteArray(DesktopAudio::pcmBytes, 'x'));
        until([&] { return !MediaTest::silent(w.media); }, "Stream sound");
        screenshot(&w, "view");
        w.streamMute->click();
        require(!w.streamVolume->value() && MediaTest::silent(w.media), "Stream mute");
        w.streamMute->click();
        click(second);
        until([&] { return joined(second); }, "Switch stream");
        require(!w.streamVolume->isVisible() && MediaTest::silent(w.media), "Old sound after switch");
        w.findChild<QPushButton*>("stopWatching")->click();
        until([&] { return second.user(second.me)["screenViewers"].toArray().isEmpty(); }, "Stop relay");
        emit w.media.frame(second.me, 2, QImage(8, 8, QImage::Format_RGB32));
        require(w.room == -1 && w.videoBox->isHidden() && w.watchBar->isHidden() && MediaTest::idle(w.media),
                "Watch exit must release the stream and keep voice");
        click(second);
        until([&] { return joined(second); }, "Rewatch still screen");
        second.media.stopVideo(2);
        until([&] { return !w.watching && w.videoBox->isHidden(); }, "Host stopped");
        MediaTest::share(second.media, Qt::black);
        until([&] { return w.activeScreen(second.me); }, "Restart");
        require(!w.watching && MediaTest::idle(w.media), "Restart must require consent");

        // Emulate different decoder capabilities even on a machine without
        // FFmpeg. A non-viewer must not constrain the host's codec choice.
        auto advertise = [](Window& win, bool sharing, bool h264) {
            require(win.net.send({{"type", "voice"},
                                  {"room", -1},
                                  {"active", true},
                                  {"screen", sharing},
                                  {"screenHD", true},
                                  {"screenVP8", true},
                                  {"screenH264", h264}}),
                    "Announce codec support");
        };
        advertise(w, false, false);
        advertise(second, true, true);
        until(
            [&] { return MediaTest::allowsH264(second.media) && !second.user(w.me)["screenH264"].toBool(); },
            "Idle participant affected H.264");
        click(second);
        until([&] { return joined(second); }, "Watch without H.264");
        require(!MediaTest::allowsH264(second.media), "H.264 selected for incompatible viewer");
        {
            QSignalSpy feedback(&w.media, &Media::needKeyframe);
            QSignalSpy packets(&second.media, &Media::videoOut);
            QSignalSpy frames(&w.media, &Media::frame);
            // Sequence 253 cannot follow the first frame. Exercise the real
            // /video -> viewer -> /ws -> host -> /video repair round trip.
            second.net.sendVideo(QByteArray::fromHex("024b56503800fd000000110000"));
            until([&] { return !feedback.isEmpty() && !packets.isEmpty() && !frames.isEmpty(); },
                  "No keyframe after a sequence gap");
            require(feedback.size() == 1 && feedback.first().at(0).toInt() == second.me &&
                        !feedback.first().at(1).toBool(),
                    "Unexpected repair feedback");
            const auto packet = packets.first().at(0).toByteArray();
            require(screen::isVp8(packet) && screen::isKeyframe(packet) &&
                        frames.first().at(0).toInt() == second.me && frames.first().at(1).toInt() == 2,
                    "Repair did not produce a decodable VP8 keyframe");
        }
        w.watchScreen(0);
        until([&] { return MediaTest::allowsH264(second.media); }, "H.264 not restored after viewer left");

        auto input = w.pane->findChild<QPlainTextEdit*>("messageInput");
        input->setPlainText("Керсер, забань нахуй этого долбаеба");
        QTest::keyClick(input, Qt::Key_Return);
        auto picker = w.findChild<QDialog*>("banPicker");
        require(picker && picker->isVisible(), "Command did not open dialog");
        auto next = picker->findChild<QPushButton*>("banConfirm");
        auto list = picker->findChild<QListWidget*>();
        require(!next->isEnabled() && list->count() == 3, "Missing permission filter");
        list->setCurrentRow(0);
        require(next->isEnabled(), "Explicit selection");
        screenshot(picker, "picker");
        QTimer::singleShot(0, picker->parentWidget(), [] {
            if (auto dialog = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))
                dialog->reject();
        });
        next->click();
        const int target = first.me;
        const int bystander = second.me;
        until([&] { return !w.findChild<QDialog*>("banPicker"); }, "Dismiss picker");
        require(!w.user(target)["banned"].toBool() && !w.user(bystander)["banned"].toBool(), "Cancelled ban");
        input->setPlainText("Керсер, забань нахуй этого долбаеба");
        QTest::keyClick(input, Qt::Key_Return);
        picker = w.findChild<QDialog*>("banPicker");
        require(picker && picker->isVisible(), "Reopen picker");
        list = picker->findChild<QListWidget*>();
        for (int i = 0; i < list->count(); ++i)
            if (list->item(i)->data(Qt::UserRole).toInt() == target)
                list->setCurrentRow(i);
        bool confirmed = false;
        QTimer::singleShot(0, &w, [&confirmed] {
            auto dialog = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            if (!dialog)
                return;
            if (dialog->text().contains("Катя"))
                for (auto button : dialog->buttons())
                    if (dialog->buttonRole(button) == QMessageBox::DestructiveRole) {
                        confirmed = true;
                        button->click();
                        return;
                    }
            dialog->reject();
        });
        picker->findChild<QPushButton*>("banConfirm")->click();
        require(confirmed, "Confirm selected username");
        until([&] { return w.user(target)["banned"].toBool() && !first.online; }, "Ban disconnect");
        require(!w.user(bystander)["banned"].toBool() && second.online, "Bystander");
        w.changeBan(target, false);
        until([&] { return !w.user(target)["banned"].toBool(); }, "Unban");
        require(fourth.online && !w.user(fourth.me)["banned"].toBool(), "Fourth user stayed connected");
        fourth.leave();
        w.leave();
        first.leave();
        second.leave();
    }
};
} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setApplicationName("KrugWatchTest");
    app.setApplicationDisplayName("Доскорд");
    app.setOrganizationName("KrugTest");
    app.setStyle(QStyleFactory::create("Fusion"));
    auto font = app.font();
    font.setPixelSize(14);
    app.setFont(font);
    QTemporaryDir tmp;
    if (!tmp.isValid() || argc != 3 || QUrl(app.arguments()[1]).host() != "127.0.0.1")
        return 2;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, tmp.path());
    QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, tmp.path());
    QSettings().setValue("notices", false);
    QSettings().setValue("autoUpdate", false);
    try {
        ui::WatchTest::run(app.arguments()[1], app.arguments()[2]);
        std::cout << "Watch UI, switch, sound, exit, host restart and moderation dialog OK\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
