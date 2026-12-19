#include "network/transport.hpp"
#include <gtest/gtest.h>
#include <QCoreApplication>
#include <QEventLoop>
#include <QJsonArray>
#include <QUuid>
#include <QtEndian>
#include <cmath>

namespace {
struct Caller {
    Transport net;
    int id = 0, voice = 0, desktop = 0, camera = 0, screen = 0, legacy = 0;
    int louderLeft = 0, louderRight = 0;
    bool ready = false, rtc = false;
    QString error;
    QJsonArray users;

    Caller() {
        QObject::connect(&net, &Transport::error, &net, [this](QString s) { error = s; });
        QObject::connect(&net, &Transport::mediaReady, &net, [this](bool ok) { ready = ok; });
        QObject::connect(&net, &Transport::eventReceived, &net, [this](QJsonObject e) {
            if (e["type"] == "hello") {
                id = e["me"].toInt();
                EXPECT_TRUE(e["rtc"].toBool());
            }
            if (e["type"] == "users") {
                EXPECT_FALSE(e.contains("rtc"));
                users = e["users"].toArray();
            }
            if (e["type"] == "error")
                error = e["error"].toString();
        });
        QObject::connect(&net, &Transport::rtcChanged, &net, [this](bool on) { rtc = on; });
        QObject::connect(&net, &Transport::audioIn, &net, [this] { ++legacy; });
        QObject::connect(&net, &Transport::rtcAudioIn, &net, [this](int sender, bool share, QByteArray pcm) {
            EXPECT_GT(sender, 0);
            EXPECT_NE(sender, id);
            ASSERT_EQ(pcm.size(), share ? 1920 : 960);
            if (share) {
                qint64 left = 0, right = 0;
                for (int i = 0; i < pcm.size(); i += 4) {
                    left += std::abs(int(qFromLittleEndian<qint16>(pcm.constData() + i)));
                    right += std::abs(int(qFromLittleEndian<qint16>(pcm.constData() + i + 2)));
                }
                if (left > 480 * 400 && right > 480 * 400) {
                    louderLeft += left > 3 * right;
                    louderRight += right > 3 * left;
                }
            }
            for (int i = 0; i < pcm.size(); i += 2)
                if (std::abs(int(qFromLittleEndian<qint16>(pcm.constData() + i))) > 400) {
                    ++(share ? desktop : voice);
                    break;
                }
        });
        QObject::connect(&net, &Transport::rtcVideoIn, &net, [this](int sender, int kind, QImage image) {
            EXPECT_NE(sender, id);
            ASSERT_FALSE(image.isNull());
            auto color = image.pixelColor(image.width() / 2, image.height() / 2);
            if (kind == 1 && color.green() > 160)
                ++camera;
            if (kind == 2 && color.red() > 160)
                ++screen;
        });
    }
    void login(QString name) {
        const auto args = QCoreApplication::arguments();
        net.login(args[1], name, QUuid::createUuid().toString(), args[2]);
    }
    bool join(bool host = false, bool capable = true) {
        return net.send({{"type", "voice"},
                         {"room", -1},
                         {"active", true},
                         {"camera", host},
                         {"screen", host},
                         {"screenVP8", true},
                         {"screenAudio", host},
                         {"rtc", capable}});
    }
    int count() const {
        int result = 0;
        for (const auto& u : users)
            result += u.toObject()["room"].toInt() == -1;
        return result;
    }
};

TEST(Rtc, VoiceCameraSubscribedScreenAndLegacyTransition) {
    Caller a, b, c;
    auto wait = [&](auto condition, int timeout = 10000) {
        QEventLoop loop;
        QTimer poll;
        QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
            if (condition() || !a.error.isEmpty() || !b.error.isEmpty() || !c.error.isEmpty())
                loop.quit();
        });
        poll.start(10);
        QTimer::singleShot(timeout, &loop, &QEventLoop::quit);
        loop.exec();
        EXPECT_TRUE((a.error + b.error + c.error).isEmpty()) << (a.error + b.error + c.error).toStdString();
        return condition();
    };
    a.login("Ведущий");
    ASSERT_TRUE(wait([&] { return a.ready; }));
    b.login("Зритель");
    c.login("Гость");
    ASSERT_TRUE(wait([&] { return b.ready && c.ready; }));
    ASSERT_TRUE(a.join(true));
    ASSERT_TRUE(b.join());
    ASSERT_TRUE(c.join());
    ASSERT_TRUE(wait([&] { return a.rtc && b.rtc && c.rtc && b.count() == 3 && a.count() == 3; }));
    ASSERT_TRUE(b.net.send({{"type", "watch"}, {"id", a.id}}));
    QImage green(320, 180, QImage::Format_RGB32), red(green.size(), green.format());
    green.fill(Qt::green);
    red.fill(Qt::red);
    QByteArray voice(960, 0), desktop("KSA1");
    for (int i = 0; i < 480; ++i)
        qToLittleEndian<qint16>(qint16(12000 * std::sin(2 * 3.14159265 * i / 48)), voice.data() + 2 * i);
    for (int i = 0; i < 4; ++i)
        desktop.append(voice);
    QTimer timer;
    int tick = 0;
    QObject::connect(&timer, &QTimer::timeout, &timer, [&] {
        a.net.sendAudio(voice);
        a.net.sendAudio(desktop);
        if (++tick % 4 == 0) {
            a.net.sendRtcVideo(1, green);
            a.net.sendRtcVideo(2, red);
        }
    });
    timer.start(20);
    ASSERT_TRUE(
        wait([&] { return b.voice > 5 && b.desktop > 5 && b.camera && b.screen && c.voice > 5 && c.camera; },
             20000))
        << b.voice << " " << b.desktop << " " << b.camera << " " << b.screen << " " << c.voice << " "
        << c.camera;
    EXPECT_EQ(c.screen + c.desktop, 0);
    EXPECT_EQ(b.legacy + c.legacy, 0);
    // Swap the dominant side. Duplicated mono, missing or reversed channels
    // must not pass even if the received PCM has the correct byte count.
    for (bool left : {true, false}) {
        for (int i = 0; i < 960; ++i) {
            const double wave = std::sin(2 * 3.14159265 * i / 48);
            qToLittleEndian<qint16>(qint16((left ? 14000 : 2500) * wave), desktop.data() + 4 + 4 * i);
            qToLittleEndian<qint16>(qint16((left ? 2500 : 14000) * wave), desktop.data() + 6 + 4 * i);
        }
        const int& louder = left ? b.louderLeft : b.louderRight;
        const int initial = louder;
        ASSERT_TRUE(wait([&] { return louder >= initial + 8; }));
        EXPECT_EQ(c.screen + c.desktop, 0);
    }
    // Refreshing another participant's microphone permission must leave
    // existing subscriptions intact and that participant able to listen.
    for (bool muted : {true, false}) {
        const int heard = c.voice, watched = b.screen, spoken = b.voice;
        ASSERT_TRUE(
            c.net.send({{"type", "voice"}, {"active", true}, {"room", -1}, {"rtc", true}, {"muted", muted}}));
        ASSERT_TRUE(
            wait([&] { return c.voice >= heard + 15 && b.screen > watched && b.voice >= spoken + 15; }));
        EXPECT_EQ(c.screen + c.desktop + b.legacy + c.legacy, 0);
    }
    ASSERT_TRUE(b.net.send({{"type", "watch"}, {"id", 0}}));
    ASSERT_TRUE(c.join(false, false));
    ASSERT_TRUE(wait([&] { return !a.rtc && !b.rtc && !c.rtc && b.legacy > 0 && c.legacy > 0; }));
    ASSERT_TRUE(c.net.send({{"type", "voice"}, {"active", false}}));
    ASSERT_TRUE(wait([&] { return a.rtc && b.rtc && !c.rtc && a.count() == 2; }));
    const int before = b.voice, screens = b.screen, sound = b.desktop, left = c.voice;
    ASSERT_TRUE(wait([&] { return b.voice >= before + 20; }));
    EXPECT_EQ(c.voice, left);
    EXPECT_EQ(b.screen, screens);
    EXPECT_EQ(b.desktop, sound);

    // A stationary source can produce a single frame while the new LiveKit
    // room is still connecting. The subscriber must still see that image.
    timer.stop();
    ASSERT_TRUE(b.net.send({{"type", "watch"}, {"id", a.id}}));
    ASSERT_TRUE(wait([&] {
        for (const auto& user : a.users) {
            const auto peer = user.toObject();
            if (peer["id"].toInt() == a.id)
                return peer["screenViewers"].toArray().contains(b.id);
        }
        return false;
    }));
    a.net.sendRtcVideo(2, red);
    EXPECT_TRUE(wait([&] { return b.screen > screens; }));
    EXPECT_EQ(c.screen, 0);
}
} // namespace
