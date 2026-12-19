#include "network/transport.hpp"
#include "application/media.hpp"
#include "video/screen_encoder.hpp"
#include <gtest/gtest.h>
#include <QCoreApplication>
#include <QEventLoop>
#include <QJsonArray>
#include <QUuid>
#include <QtEndian>
#include <atomic>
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

    // The viewer can start publishing voice without losing the incoming tracks.
    const int received = b.voice, viewed = b.screen;
    QObject::connect(&timer, &QTimer::timeout, &timer, [&] { b.net.sendAudio(voice); });
    timer.start();
    ASSERT_TRUE(wait([&] { return a.voice > 5 && b.voice > received + 5 && b.screen > viewed; }));
    EXPECT_TRUE(a.rtc && b.rtc);
}

// Synthetic 1080p constrained baseline 4.2, one grey IDR with a red bottom
// corner followed by a P slice skipping all 8160 blocks.
rtc::ScreenEncoder syntheticH264() {
    const auto idr =
        QByteArray::fromHex("000000016742c02ada01e0089f966a020202040000000168ce38800000000165b849") +
        QByteArray(8158, '\x39') + QByteArray::fromHex("3868") + QByteArray(256, 81) + QByteArray(64, 90) +
        QByteArray(64, '\xf0') + '\x80';
    const auto delta = QByteArray::fromHex("0000000141e22001fe18");
    return [idr, delta, key = false](const QImage&, qint64, int, bool force) mutable {
        key = force || !key;
        return rtc::H264Frame{key ? idr : delta, key};
    };
}

TEST(Rtc, FullHdH264AndEncoderLossKeepCallAndDeliverVp8) {
    Caller a, b;
    const auto wait = [&](auto ready) {
        QEventLoop loop;
        QTimer timer;
        QObject::connect(&timer, &QTimer::timeout, &loop, [&] {
            if (ready() || !a.error.isEmpty() || !b.error.isEmpty())
                loop.quit();
        });
        timer.start(10);
        QTimer::singleShot(10000, &loop, &QEventLoop::quit);
        loop.exec();
        EXPECT_TRUE((a.error + b.error).isEmpty()) << (a.error + b.error).toStdString();
        return ready();
    };
    a.login("Автор");
    b.login("Читатель");
    ASSERT_TRUE(wait([&] { return a.ready && b.ready; }));
    Media media;
    media.applySettings(false, screen::Motion, 100);
    EXPECT_FALSE(media.rtcScreenEncoder());
    media.applySettings(false, screen::FullHD60, 100);
    const bool hardware = qEnvironmentVariableIntValue("KRUG_REQUIRE_RTC_VAAPI");
    auto factory = hardware ? media.rtcScreenEncoder() : rtc::ScreenEncoderFactory(syntheticH264);
    ASSERT_TRUE(factory);
    auto lost = std::make_shared<std::atomic<bool>>(false);
    a.net.setRtcScreenEncoder([factory, lost] {
        return [encode = factory(), lost](const QImage& image, qint64 now, int rate, bool key) {
            if (*lost)
                return rtc::H264Frame{};
            return encode(image, now, rate, key);
        };
    });
    ASSERT_TRUE(a.join(true));
    ASSERT_TRUE(b.join());
    ASSERT_TRUE(wait([&] { return a.rtc && b.rtc && b.count() == 2; }));
    ASSERT_TRUE(b.net.send({{"type", "watch"}, {"id", a.id}}));
    int decoded = 0;
    QObject::connect(&b.net, &Transport::rtcVideoIn, &b.net, [&](int sender, int kind, QImage image) {
        if (sender != a.id || kind != 2 || image.size() != QSize(1920, 1080))
            return;
        const auto center = image.pixelColor(960, 540);
        if (image.pixelColor(1919, 1079).red() > 200 &&
            (hardware ? center.red() > 200 : center.red() > 110 && center.red() < 150))
            ++decoded;
    });
    QImage frame(1920, 1080, QImage::Format_RGB32);
    frame.fill(Qt::red);
    QTimer send;
    send.setTimerType(Qt::PreciseTimer);
    QObject::connect(&send, &QTimer::timeout, &send, [&] { a.net.sendRtcVideo(2, frame); });
    send.start(17);
    ASSERT_TRUE(wait([&] { return decoded >= 15 && a.net.rtcScreenCodec().startsWith("H.264"); }));
    *lost = true;
    ASSERT_TRUE(wait([&] { return a.net.rtcScreenCodec() == "VP8"; }));
    const int before = b.screen;
    ASSERT_TRUE(wait([&] { return b.screen >= before + 3; }));
    EXPECT_TRUE(a.rtc && b.rtc);
    EXPECT_EQ(a.legacy + b.legacy, 0);
}
} // namespace
