#include <gtest/gtest.h>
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
struct WatchTest {
    static void prepareCall(Window& w) {
        w.buildChat();
        w.pages->setCurrentWidget(w.mainPage);
        w.me = 1;
        w.room = -1;
        w.mediaReady = true;
    }

    static void videoWindow() {
        Window w;
        prepareCall(w);
        w.show();
        ASSERT_TRUE(QTest::qWaitForWindowExposed(&w, 2000));

        // A short-lived top-level button can change the active desktop on macOS.
        // Looking at topLevelWidgets() after the roster update misses the flash.
        struct WindowObserver : QObject {
            QWindow* target;
            bool entered = false;
            bool eventFilter(QObject* receiver, QEvent* event) override {
                if (receiver == target && event->type() == QEvent::WindowStateChange)
                    entered = target->windowState() == Qt::WindowFullScreen;
                if (event->type() == QEvent::Show && receiver->isWidgetType()) {
                    auto* widget = static_cast<QWidget*>(receiver);
                    EXPECT_FALSE(widget->isWindow())
                        << widget->metaObject()->className() << " " << widget->accessibleName().toStdString();
                }
                return false;
            }
        } observer;
        observer.target = w.windowHandle();
        qApp->installEventFilter(&observer);
        w.showFullScreen();
        ASSERT_TRUE(
            QTest::qWaitFor([&] { return observer.entered && w.isVisible() && w.isFullScreen(); }, 2000));
        Object self{{"id", 1}, {"room", -1}, {"role", "owner"}, {"name", "Иван"}};
        Object peer{{"id", 2}, {"room", -1}, {"name", "Катя"}};
        auto roster = [&] { w.receive({{"type", "users"}, {"users", Array{self, peer}}}); };
        roster();
        peer["screen"] = true;
        roster();
        w.watchScreen(2);
        QImage frame(128, 72, QImage::Format_RGB32);
        frame.fill(Qt::blue);
        emit w.media.frame(2, 2, frame);
        auto* tile = w.tiles.value(2 * 3 + 2);
        ASSERT_NE(tile, nullptr);
        auto* enter = tile->findChild<QToolButton*>("streamTileFullscreen");
        ASSERT_TRUE(enter);
        ASSERT_TRUE(QTest::qWaitFor([&] { return enter->isVisible(); }, 2000));
#ifndef Q_OS_MACOS
        qApp->removeEventFilter(&observer);
#endif
        QTest::mouseClick(enter, Qt::LeftButton);
        auto* full = tile->fullscreenTile();
        ASSERT_TRUE(full && full->isVisible());
#ifdef Q_OS_MACOS
        EXPECT_EQ(full->window(), &w);
        EXPECT_EQ(full->geometry(), w.rect());
#else
        qApp->installEventFilter(&observer);
#endif
        peer["camera"] = true;
        roster();
        emit w.media.frame(2, 1, frame);
        EXPECT_EQ(w.tiles.size(), 2);
        EXPECT_TRUE(full->isVisible());
        peer["screen"] = false;
        QPointer<Tile> overlay = full;
        roster();
        ASSERT_TRUE(QTest::qWaitFor([&] { return !overlay; }, 2000));
        EXPECT_TRUE(w.isFullScreen());
        EXPECT_TRUE(w.isVisible());
        EXPECT_EQ(w.pages->currentWidget(), w.mainPage);
        EXPECT_EQ(w.tiles.size(), 1);
    }

#ifdef Q_OS_MACOS
    enum class Exit { Controls, CloseWindow, MissingConfirmation };
    static void videoExit(Exit scenario = Exit::Controls) {
        Window w;
        prepareCall(w);
        w.show();
        ASSERT_TRUE(QTest::qWaitForWindowExposed(&w, 2000));
        w.updatePeople({Object{{"id", 1}, {"room", -1}, {"name", "Иван"}},
                        Object{{"id", 2}, {"room", -1}, {"camera", true}, {"name", "Катя"}}});
        QImage frame(128, 72, QImage::Format_RGB32);
        frame.fill(Qt::green);
        emit w.media.frame(2, 1, frame);
        auto* tile = w.tiles.value(2 * 3 + 1);
        ASSERT_NE(tile, nullptr);
        auto* enter = tile->findChild<QToolButton*>("streamTileFullscreen");
        ASSERT_TRUE(enter);
        auto open = [&] {
            ASSERT_TRUE(QTest::qWaitFor([&] { return enter->isVisible() && w.isActiveWindow(); }, 2000));
            QTest::mouseClick(enter, Qt::LeftButton);
            ASSERT_TRUE(QTest::qWaitFor([&] { return w.isFullScreen() && tile->fullscreenTile(); }, 2000));
            ASSERT_EQ(w.pages->currentWidget(), tile->fullscreenTile());
        };
        auto settled = [&] { return w.videoTransition == Window::VideoTransition::Idle; };
        auto stableVideo = [&] {
            ASSERT_NO_FATAL_FAILURE(open());
            ASSERT_TRUE(QTest::qWaitFor(settled, 2000));
            QCoreApplication::processEvents();
            ASSERT_TRUE(w.isFullScreen() && tile->fullscreenTile() && tile->fullscreenTile()->isVisible());
        };
        auto exitButton = [&] {
            auto* exit = tile->fullscreenTile()->findChild<QToolButton*>("streamTileFullscreen");
            ASSERT_TRUE(exit && exit->isVisible());
            QTest::mouseClick(exit, Qt::LeftButton);
        };
        struct DelayFullscreen : QObject {
            QWindow* target;
            bool intercepted = false;
            bool eventFilter(QObject* receiver, QEvent* event) override {
                if (receiver == target && event->type() == QEvent::WindowStateChange &&
                    target->windowState() == Qt::WindowFullScreen) {
                    intercepted = true;
                    return true;
                }
                return false;
            }
        } delay;
        delay.target = w.windowHandle();
        if (scenario == Exit::MissingConfirmation) {
            // Suppress the entry notification altogether, as AppKit can do if
            // the first transition starts while the main window is appearing.
            qApp->installEventFilter(&delay);
            const int normalTimeout = w.videoDeadline.interval();
            w.videoDeadline.setInterval(100);
            ASSERT_NO_FATAL_FAILURE(open());
            ASSERT_TRUE(QTest::qWaitFor([&] { return delay.intercepted && settled(); }, 2000));
            qApp->removeEventFilter(&delay);
            EXPECT_FALSE(w.videoDeadline.isActive());
            w.videoDeadline.setInterval(normalTimeout);
            ASSERT_TRUE(tile->fullscreenTile());
            QTest::keyClick(tile->fullscreenTile(), Qt::Key_Escape);
            ASSERT_TRUE(QTest::qWaitFor([&] { return !tile->fullscreenTile() && settled(); }, 2000));
            EXPECT_EQ(w.windowState(), Qt::WindowNoState);
            EXPECT_EQ(w.pages->currentWidget(), w.mainPage);
            return;
        }
        ASSERT_NO_FATAL_FAILURE(stableVideo());
        if (scenario == Exit::CloseWindow) {
            QPointer<Tile> full = tile->fullscreenTile();
            ASSERT_TRUE(w.close());
            w.leave();
            ASSERT_TRUE(QTest::qWaitFor([&] { return !full; }, 2000));
            EXPECT_FALSE(w.isVisible());
            return;
        }
        QTest::keyClick(tile->fullscreenTile(), Qt::Key_Escape);
        ASSERT_TRUE(QTest::qWaitFor([&] { return !tile->fullscreenTile() && !w.isFullScreen(); }, 2000));
        ASSERT_TRUE(QTest::qWaitFor(settled, 2000));
        EXPECT_EQ(w.windowState(), Qt::WindowNoState);
        EXPECT_EQ(w.pages->currentWidget(), w.mainPage);
        ASSERT_NO_FATAL_FAILURE(stableVideo());
        ASSERT_NO_FATAL_FAILURE(exitButton());
        ASSERT_TRUE(QTest::qWaitFor([&] { return !tile->fullscreenTile() && settled(); }, 2000));
        EXPECT_EQ(w.windowState(), Qt::WindowNoState);
        // Cocoa can emit a second zoom notification on the way back from
        // fullscreen. Reproduce that notification after Qt handles the exit.
        struct ZoomAfterExit : QObject {
            bool eventFilter(QObject* receiver, QEvent* event) override {
                if (event->type() == QEvent::WindowStateChange &&
                    static_cast<QWindowStateChangeEvent*>(event)->oldState().testFlag(Qt::WindowFullScreen) &&
                    static_cast<QWindow*>(receiver)->windowState() == Qt::WindowMaximized) {
                    QWindowStateChangeEvent zoomed(Qt::WindowNoState);
                    QCoreApplication::sendEvent(receiver, &zoomed);
                }
                return false;
            }
        } zoom;
        w.windowHandle()->installEventFilter(&zoom);
        w.showMaximized();
        ASSERT_NO_FATAL_FAILURE(stableVideo());
        ASSERT_NO_FATAL_FAILURE(exitButton());
        ASSERT_TRUE(QTest::qWaitFor([&] { return !tile->fullscreenTile() && w.isMaximized(); }, 2000));
        EXPECT_EQ(w.pages->currentWidget(), w.mainPage);
        // A second click can get ahead of the previous native exit notification.
        ASSERT_NO_FATAL_FAILURE(stableVideo());
        QTest::keyClick(tile->fullscreenTile(), Qt::Key_Escape);
        ASSERT_TRUE(
            QTest::qWaitFor([&] { return !tile->fullscreenTile() && w.isMaximized() && settled(); }, 2000));
        // Hold only the next entry notification, as if Cocoa were still animating.
        qApp->installEventFilter(&delay);
        ASSERT_NO_FATAL_FAILURE(open());
        QPointer<Tile> full = tile->fullscreenTile();
        w.leave();
        ASSERT_TRUE(QTest::qWaitFor([&] { return !full && delay.intercepted; }, 2000));
        qApp->removeEventFilter(&delay);
        EXPECT_EQ(w.pages->currentWidget(), w.mainPage);
        EXPECT_TRUE(w.isFullScreen());
        QWindowStateChangeEvent entered(Qt::WindowMaximized);
        QCoreApplication::sendEvent(w.windowHandle(), &entered);
        ASSERT_TRUE(QTest::qWaitFor([&] { return w.isMaximized() && !w.isFullScreen(); }, 2000));
        ASSERT_TRUE(QTest::qWaitFor(settled, 2000));
        EXPECT_TRUE(w.isMaximized());
        EXPECT_FALSE(w.videoDeadline.isActive());
        EXPECT_TRUE(w.isVisible());
    }
#endif

    static void run(const QString& url, const QString& invite) {
        Window w, first, second;
        QSignalSpy cues(&w, &Window::soundRequested);
        w.show();
        auto login = [&](Window& win, QString name) {
            win.net.login(url, name, QUuid::createUuid().toString(), invite);
            ASSERT_TRUE(QTest::qWaitFor(
                [&] {
                    return win.me && win.mediaReady && win.screenWatch && win.screenAudio && win.screenRepair;
                },
                8000))
                << "Login / handshake";
            win.pending = -1;
            MediaTest::enable(win.media);
            ASSERT_TRUE(QTest::qWaitFor([&] { return win.user(win.me)["room"].toInt() == -1; }, 8000))
                << "Voice join";
        };
        if (qEnvironmentVariableIsSet("KRUG_UI_TEST_DIR")) {
            QTest::qWait(80);
            w.grab().save(QDir(qEnvironmentVariable("KRUG_UI_TEST_DIR")).filePath("welcome.png"));
        }
        ASSERT_NO_FATAL_FAILURE(login(w, "Иван"));
        ASSERT_EQ(cues.size(), 1);
        EXPECT_EQ(cues.takeFirst().first().value<Media::Cue>(), Media::Cue::Join);
        const auto labels = w.sidebar->findChildren<QLabel*>();
        ASSERT_TRUE(std::any_of(labels.cbegin(), labels.cend(), [](const QLabel* label) {
            return label->isVisible() && label->text() == "Доскорд";
        })) << "Sidebar must show the application name";
        ASSERT_NO_FATAL_FAILURE(login(first, "Катя"));
        ASSERT_NO_FATAL_FAILURE(login(second, "Миша"));
        // Exercise per-user volume slider (0..200%) inside profileMenu and QSettings persistence.
        {
            bool menuChecked = false;
            QTimer::singleShot(0, &w, [&] {
                auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                if (!menu)
                    return;
                auto* slider = menu->findChild<QSlider*>("peerVolume");
                auto* mute = menu->findChild<QToolButton*>("peerVolumeMute");
                auto* percent = menu->findChild<QLabel*>("peerVolumeValue");
                if (slider && mute && percent && slider->minimum() == 0 && slider->maximum() == 200 &&
                    slider->value() == 100 && percent->text() == "100%") {
                    slider->setValue(175);
                    if (w.media.peerVolume(first.me) == 175 && percent->text() == "175%") {
                        mute->click();
                        if (w.media.peerVolume(first.me) == 0 && percent->text() == "0%") {
                            mute->click();
                            if (w.media.peerVolume(first.me) == 175 && percent->text() == "175%") {
                                slider->setValue(145);
                                menuChecked = (w.media.peerVolume(first.me) == 145);
                            }
                        }
                    }
                }
                menu->close();
            });
            w.profileMenu(first.me, w.mapToGlobal(QPoint(20, 20)));
            ASSERT_TRUE(menuChecked) << "Per-user volume slider menu check failed";
            w.media.clearPeerVolumes();
            w.loadPeerVolumes();
            ASSERT_EQ(w.media.peerVolume(first.me), 145) << "Per-user volume did not persist";

            // Set 25%, mute, close menu, reload QSettings, reopen menu and restore 25%.
            bool mutedInFirstMenu = false;
            QTimer::singleShot(0, &w, [&] {
                auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                if (!menu)
                    return;
                auto* slider = menu->findChild<QSlider*>("peerVolume");
                auto* mute = menu->findChild<QToolButton*>("peerVolumeMute");
                if (slider && mute) {
                    slider->setValue(25);
                    mute->click();
                    mutedInFirstMenu = (w.media.peerVolume(first.me) == 0 && slider->value() == 0);
                }
                menu->close();
            });
            w.profileMenu(first.me, w.mapToGlobal(QPoint(20, 20)));
            ASSERT_TRUE(mutedInFirstMenu) << "Failed to set 25% and mute in first menu";
            w.media.clearPeerVolumes();
            w.lastPeerVolumes.clear();
            w.loadPeerVolumes();
            ASSERT_EQ(w.media.peerVolume(first.me), 0);
            ASSERT_EQ(w.lastPeerVolume(first.me), 25);
            ASSERT_EQ(w.lastPeerVolume(second.me), 100);

            bool restoredInSecondMenu = false;
            QTimer::singleShot(0, &w, [&] {
                auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                if (!menu)
                    return;
                auto* slider = menu->findChild<QSlider*>("peerVolume");
                auto* mute = menu->findChild<QToolButton*>("peerVolumeMute");
                auto* percent = menu->findChild<QLabel*>("peerVolumeValue");
                if (slider && mute && percent && slider->value() == 0 && percent->text() == "0%") {
                    mute->click();
                    restoredInSecondMenu = (w.media.peerVolume(first.me) == 25 && slider->value() == 25 &&
                                            percent->text() == "25%");
                }
                menu->close();
            });
            w.profileMenu(first.me, w.mapToGlobal(QPoint(20, 20)));
            ASSERT_TRUE(restoredInSecondMenu) << "Unmuting in reopened menu did not restore saved 25% volume";

            w.setPeerVolume(first.me, 100);
            ASSERT_EQ(w.media.peerVolume(first.me), 100);
            ASSERT_EQ(w.lastPeerVolume(first.me), 100);
        }
        auto click = [&](Window& host) {
            QPushButton* button = nullptr;
            ASSERT_TRUE(QTest::qWaitFor(
                [&] {
                    for (auto* b : w.findChildren<QPushButton*>("watchStream"))
                        if (b->isVisible() && b->isEnabled() &&
                            b->accessibleName().contains(w.user(host.me)["name"].toString())) {
                            button = b;
                            return true;
                        }
                    return false;
                },
                8000))
                << "No visible watch button";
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
            ASSERT_TRUE(view->grab().save(QDir(directory).filePath(name + ".png"))) << "UI snapshot";
        };
        MediaTest::share(first.media, QColor("#254f7e"));
        MediaTest::share(second.media, QColor("#4c346f"));
        ASSERT_TRUE(
            QTest::qWaitFor([&] { return w.activeScreen(first.me) && w.activeScreen(second.me); }, 8000))
            << "Discover live streams";
        ASSERT_TRUE(!w.watching && w.videoBox->isHidden() && w.watchBar->isHidden() &&
                    MediaTest::idle(w.media))
            << "Automatically opened screen";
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
        ASSERT_NO_FATAL_FAILURE(login(fourth, "Саша"));
        ASSERT_TRUE(QTest::qWaitFor([&] { return w.user(fourth.me)["room"].toInt() == -1; }, 8000))
            << "Fourth participant";
        ASSERT_EQ(cues.size(), 3);
        for (const auto& cue : cues)
            EXPECT_EQ(cue.first().value<Media::Cue>(), Media::Cue::Join);
        cues.clear();
        if (qEnvironmentVariableIsSet("KRUG_UI_TEST_DIR")) {
            fourth.net.send({{"type", "post"},
                             {"channel", w.current},
                             {"body", "Я с вами. Карту вижу!"},
                             {"nonce", QUuid::createUuid().toString(QUuid::WithoutBraces)}});
            screenshot(&w, "group");
        }
        ASSERT_NO_FATAL_FAILURE(click(first));
        ASSERT_TRUE(QTest::qWaitFor([&] { return joined(first); }, 8000)) << "Watch first";
        ASSERT_TRUE(!first.sendSound->isChecked() && !w.streamVolume->isVisible()) << "Audio must be opt-in";
        // Mark a synthetic source as audible without opening a native loopback device.
        ASSERT_TRUE(first.net.send({{"type", "voice"},
                                    {"room", -1},
                                    {"active", true},
                                    {"screen", true},
                                    {"screenAudio", true},
                                    {"screenHD", true},
                                    {"screenVP8", true}}))
            << "Sound announcement";
        ASSERT_TRUE(QTest::qWaitFor([&] { return w.streamVolume->isVisible(); }, 8000)) << "Sound controls";
        first.net.sendAudio(QByteArray("KSA1") + QByteArray(DesktopAudio::pcmBytes, 'x'));
        ASSERT_TRUE(QTest::qWaitFor([&] { return !MediaTest::silent(w.media); }, 8000)) << "Stream sound";
        screenshot(&w, "view");
        w.streamMute->click();
        ASSERT_TRUE(!w.streamVolume->value() && MediaTest::silent(w.media)) << "Stream mute";
        w.streamMute->click();
        auto* tile = w.tiles.value(qint64(first.me) * 3 + 2);
        ASSERT_NE(tile, nullptr) << "Stream tile missing";
        QTest::mouseClick(tile, Qt::LeftButton, Qt::NoModifier, tile->rect().center());
        ASSERT_EQ(tile->fullscreenTile(), nullptr) << "Clicking stream video must not enter fullscreen";
        auto* tileMute = tile->findChild<QToolButton*>("streamTileMute");
        auto* tileFs = tile->findChild<QToolButton*>("streamTileFullscreen");
        ASSERT_TRUE(tileMute && tileMute->isVisible() && tileMute->isEnabled()) << "Stream tile mute button";
        ASSERT_TRUE(tileFs && tileFs->isVisible() && tileFs->isEnabled()) << "Stream tile fullscreen button";
        tileMute->click();
        ASSERT_TRUE(!w.streamVolume->value() && MediaTest::silent(w.media)) << "Stream tile mute";
        tileMute->click();
        ASSERT_GT(w.streamVolume->value(), 0) << "Stream tile unmute";
        tileFs->click();
        ASSERT_TRUE(QTest::qWaitFor([&] { return tile->fullscreenTile() && tile->fullscreenTile()->isVisible(); },
                                    8000))
            << "Enter fullscreen via button";
        auto* full = tile->fullscreenTile();
        QTest::mouseClick(full, Qt::LeftButton, Qt::NoModifier, full->rect().center());
        ASSERT_TRUE(tile->fullscreenTile() && tile->fullscreenTile()->isVisible())
            << "Clicking fullscreen video must not exit fullscreen";
        auto* fullMute = full->findChild<QToolButton*>("streamTileMute");
        auto* fullFs = full->findChild<QToolButton*>("streamTileFullscreen");
        ASSERT_TRUE(fullMute && fullMute->isVisible() && fullMute->isEnabled()) << "Fullscreen mute button";
        ASSERT_TRUE(fullFs && fullFs->isVisible() && fullFs->isEnabled()) << "Fullscreen exit button";
        fullMute->click();
        ASSERT_TRUE(!w.streamVolume->value() && MediaTest::silent(w.media)) << "Fullscreen stream mute";
        fullMute->click();
        ASSERT_GT(w.streamVolume->value(), 0) << "Fullscreen stream unmute";
        fullFs->click();
        ASSERT_TRUE(QTest::qWaitFor([&] { return !tile->fullscreenTile(); }, 8000))
            << "Exit fullscreen via button";
        ASSERT_NO_FATAL_FAILURE(click(second));
        ASSERT_TRUE(QTest::qWaitFor([&] { return joined(second); }, 8000)) << "Switch stream";
        ASSERT_TRUE(!w.streamVolume->isVisible() && MediaTest::silent(w.media)) << "Old sound after switch";
        w.findChild<QPushButton*>("stopWatching")->click();
        ASSERT_TRUE(QTest::qWaitFor(
            [&] { return second.user(second.me)["screenViewers"].toArray().isEmpty(); }, 8000))
            << "Stop relay";
        emit w.media.frame(second.me, 2, QImage(8, 8, QImage::Format_RGB32));
        ASSERT_TRUE(w.room == -1 && w.videoBox->isHidden() && w.watchBar->isHidden() &&
                    MediaTest::idle(w.media))
            << "Watch exit must release the stream and keep voice";
        ASSERT_NO_FATAL_FAILURE(click(second));
        ASSERT_TRUE(QTest::qWaitFor([&] { return joined(second); }, 8000)) << "Rewatch still screen";
        second.media.stopVideo(2);
        ASSERT_TRUE(QTest::qWaitFor([&] { return !w.watching && w.videoBox->isHidden(); }, 8000))
            << "Host stopped";
        MediaTest::share(second.media, Qt::black);
        ASSERT_TRUE(QTest::qWaitFor([&] { return w.activeScreen(second.me); }, 8000)) << "Restart";
        ASSERT_TRUE(!w.watching && MediaTest::idle(w.media)) << "Restart must require consent";

        // Emulate different decoder capabilities even on a machine without
        // FFmpeg. A non-viewer must not constrain the host's codec choice.
        auto advertise = [](Window& win, bool sharing, bool h264) {
            ASSERT_TRUE(win.net.send({{"type", "voice"},
                                      {"room", -1},
                                      {"active", true},
                                      {"screen", sharing},
                                      {"screenHD", true},
                                      {"screenVP8", true},
                                      {"screenH264", h264}}))
                << "Announce codec support";
        };
        ASSERT_NO_FATAL_FAILURE(advertise(w, false, false));
        ASSERT_NO_FATAL_FAILURE(advertise(second, true, true));
        ASSERT_TRUE(QTest::qWaitFor(
            [&] { return MediaTest::allowsH264(second.media) && !second.user(w.me)["screenH264"].toBool(); },
            8000))
            << "Idle participant affected H.264";
        ASSERT_NO_FATAL_FAILURE(click(second));
        ASSERT_TRUE(QTest::qWaitFor([&] { return joined(second); }, 8000)) << "Watch without H.264";
        ASSERT_TRUE(!MediaTest::allowsH264(second.media)) << "H.264 selected for incompatible viewer";
        {
            QSignalSpy feedback(&w.media, &Media::needKeyframe);
            QSignalSpy packets(&second.media, &Media::videoOut);
            QSignalSpy frames(&w.media, &Media::frame);
            // Sequence 253 cannot follow the first frame. Exercise the real
            // /video -> viewer -> /ws -> host -> /video repair round trip.
            second.net.sendVideo(QByteArray::fromHex("024b56503800fd000000110000"));
            ASSERT_TRUE(QTest::qWaitFor(
                [&] { return !feedback.isEmpty() && !packets.isEmpty() && !frames.isEmpty(); }, 8000))
                << "No keyframe after a sequence gap";
            ASSERT_TRUE(feedback.size() == 1 && feedback.first().at(0).toInt() == second.me &&
                        !feedback.first().at(1).toBool())
                << "Unexpected repair feedback";
            const auto packet = packets.first().at(0).toByteArray();
            ASSERT_TRUE(screen::isVp8(packet) && screen::isKeyframe(packet) &&
                        frames.first().at(0).toInt() == second.me && frames.first().at(1).toInt() == 2)
                << "Repair did not produce a decodable VP8 keyframe";
        }
        w.watchScreen(0);
        ASSERT_TRUE(QTest::qWaitFor([&] { return MediaTest::allowsH264(second.media); }, 8000))
            << "H.264 not restored after viewer left";

        auto input = w.pane->findChild<QPlainTextEdit*>("messageInput");
        input->setPlainText("Керсер, забань нахуй этого долбаеба");
        QTest::keyClick(input, Qt::Key_Return);
        auto picker = w.findChild<QDialog*>("banPicker");
        ASSERT_TRUE(picker && picker->isVisible()) << "Command did not open dialog";
        auto next = picker->findChild<QPushButton*>("banConfirm");
        auto list = picker->findChild<QListWidget*>();
        ASSERT_TRUE(!next->isEnabled() && list->count() == 3) << "Missing permission filter";
        list->setCurrentRow(0);
        ASSERT_TRUE(next->isEnabled()) << "Explicit selection";
        screenshot(picker, "picker");
        QTimer::singleShot(0, picker->parentWidget(), [] {
            if (auto dialog = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))
                dialog->reject();
        });
        next->click();
        const int target = first.me;
        const int bystander = second.me;
        ASSERT_TRUE(QTest::qWaitFor([&] { return !w.findChild<QDialog*>("banPicker"); }, 8000))
            << "Dismiss picker";
        ASSERT_TRUE(!w.user(target)["banned"].toBool() && !w.user(bystander)["banned"].toBool())
            << "Cancelled ban";
        input->setPlainText("Керсер, забань нахуй этого долбаеба");
        QTest::keyClick(input, Qt::Key_Return);
        picker = w.findChild<QDialog*>("banPicker");
        ASSERT_TRUE(picker && picker->isVisible()) << "Reopen picker";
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
        ASSERT_TRUE(confirmed) << "Confirm selected username";
        ASSERT_TRUE(QTest::qWaitFor([&] { return w.user(target)["banned"].toBool() && !first.online; }, 8000))
            << "Ban disconnect";
        ASSERT_TRUE(!w.user(bystander)["banned"].toBool() && second.online) << "Bystander";
        w.changeBan(target, false);
        ASSERT_TRUE(QTest::qWaitFor([&] { return !w.user(target)["banned"].toBool(); }, 8000)) << "Unban";
        ASSERT_TRUE(fourth.online && !w.user(fourth.me)["banned"].toBool()) << "Fourth user stayed connected";
        ASSERT_EQ(cues.size(), 1);
        EXPECT_EQ(cues.takeFirst().first().value<Media::Cue>(), Media::Cue::Leave);
        w.deafen->click();
        fourth.leave();
        ASSERT_TRUE(QTest::qWaitFor([&] { return w.user(fourth.me)["room"].toInt() == 0; }, 8000));
        EXPECT_TRUE(cues.isEmpty());
        w.deafen->click();
        fourth.pending = -2;
        MediaTest::enable(fourth.media);
        ASSERT_TRUE(QTest::qWaitFor([&] { return w.user(fourth.me)["room"].toInt() == -2; }, 8000));
        EXPECT_TRUE(cues.isEmpty());
        w.leave();
        w.leave();
        ASSERT_EQ(cues.size(), 1);
        EXPECT_EQ(cues.first().first().value<Media::Cue>(), Media::Cue::Leave);
        fourth.leave();
        first.leave();
        second.leave();
    }
};
} // namespace ui

TEST(Watch, VideoUpdatesKeepFullscreenOnCurrentDesktop) {
    ui::WatchTest::videoWindow();
}

#ifdef Q_OS_MACOS
TEST(Watch, VideoExitRestoresWindowState) {
    ui::WatchTest::videoExit();
}

TEST(Watch, VideoExitDoesNotReopenClosedWindow) {
    ui::WatchTest::videoExit(ui::WatchTest::Exit::CloseWindow);
}

TEST(Watch, VideoExitRecoversWithoutNativeConfirmation) {
    ui::WatchTest::videoExit(ui::WatchTest::Exit::MissingConfirmation);
}
#endif

TEST(Watch, SubscribeSwitchRepairAndModerate) {
    const auto args = QCoreApplication::arguments();
    ui::WatchTest::run(args[1], args[2]);
}
