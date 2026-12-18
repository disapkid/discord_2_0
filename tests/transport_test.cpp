// Run only against an empty, temporary Krug instance on loopback.
#include "network/transport.hpp"
#include <QCoreApplication>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QSettings>
#include <QTemporaryDir>
#include <QUrl>
#include <QUuid>
#include <QWebSocket>
#include <QtEndian>
#include <iostream>
#include <stdexcept>

#include "application/detail/media_state.hpp"
#include <QPainter>
#include <QRandomGenerator>
#include <array>

// Use the normal sink, pacing clock, encoder and viewers without opening any devices.
struct MediaTest {
    static QVideoSink* source(Media& sender) {
        sender.d->running = true;
        sender.d->profile = screen::FullHD60;
        auto cast = sender.d->prepare(screenKind);
        sender.d->createSession(cast);
        sender.setScreenPeers(true, false, false, true, false);
        return cast->sink;
    }
    static void watch(Media& receiver) { receiver.d->running = true; }
};

namespace {
void require(bool ok, const char* reason) {
    if (!ok)
        throw std::runtime_error(reason);
}

struct Peer {
    Transport client;
    int id = 0, channel = 0, hellos = 0, losses = 0, screenPackets = 0;
    bool ready = false, uploaded = false, signedOut = false, screenWatch = false;
    QString error, invite, downloaded;
    QJsonObject message;
    QJsonArray users;
    QByteArray audio, video;

    Peer() {
        QObject::connect(&client, &Transport::error, &client, [this](QString s) { error = s; });
        QObject::connect(&client, &Transport::signedOut, &client, [this] { signedOut = true; });
        QObject::connect(&client, &Transport::disconnected, &client, [this] { ++losses; });
        QObject::connect(&client, &Transport::mediaReady, &client, [this](bool on) { ready = on; });
        QObject::connect(&client, &Transport::invitation, &client, [this](QString url) { invite = url; });
        QObject::connect(&client, &Transport::audioIn, &client, [this](QByteArray data) { audio = data; });
        QObject::connect(&client, &Transport::videoIn, &client, [this](QByteArray data) {
            video = data;
            if (data.size() > 4 && data.at(4) == screenKind)
                ++screenPackets;
        });
        QObject::connect(&client, &Transport::uploaded, &client,
                         [this](QString nonce, bool ok) { uploaded = ok && nonce == "qt-file"; });
        QObject::connect(&client, &Transport::downloaded, &client,
                         [this](QString file) { downloaded = file; });
        QObject::connect(&client, &Transport::eventReceived, &client, [this](QJsonObject event) {
            const auto type = event.value("type").toString();
            if (type == "hello") {
                id = event.value("me").toInt();
                screenWatch = event.value("screenWatch").toBool();
                const auto channels = event.value("channels").toArray();
                if (!channels.isEmpty())
                    channel = channels.first().toObject().value("id").toInt();
                ++hellos;
            }
            if (type == "hello" || type == "users")
                users = event.value("users").toArray();
            if (type == "error")
                error = event.value("error").toString();
            if (type == "message")
                message = event.value("message").toObject();
        });
    }

    QJsonObject member(int user) const {
        for (const auto& value : users) {
            const auto u = value.toObject();
            if (u.value("id").toInt() == user)
                return u;
        }
        return {};
    }

    bool inVoice(int user) const { return member(user).value("voice").toBool(); }
    bool watch(int host) { return client.send({{"type", "watch"}, {"id", host}}); }
};

void test(const QString& address, const QString& invite, QTemporaryDir& dir) {
    for (const auto* invalid :
         {"http://chat.invalid", "https://a:b@host.invalid", "https://host.invalid/path"}) {
        Peer check;
        check.client.resume(invalid);
        require(check.signedOut && !check.error.isEmpty() && check.client.origin().isEmpty(),
                "Bad origin accepted");
    }
    Peer a, b;
    auto wait = [&](const char* description, auto condition) {
        QEventLoop loop;
        QTimer poll;
        QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
            if (condition() || !a.error.isEmpty() || !b.error.isEmpty())
                loop.quit();
        });
        poll.start(10);
        QTimer::singleShot(10000, &loop, &QEventLoop::quit);
        loop.exec();
        if (!a.error.isEmpty() || !b.error.isEmpty()) {
            std::cerr << "Transport error " << (a.error + b.error).toStdString() << '\n';
            throw std::runtime_error(description);
        }
        require(condition(), description);
    };

    const auto password = QUuid::createUuid().toString();
    a.client.login(address, "Аня", password, invite);
    wait("First registration / media handshake", [&] { return a.id && a.channel && a.ready; });
    require(QSettings().allKeys().isEmpty(), "Session saved without consent");
    a.client.invite();
    wait("Invitation", [&] { return !a.invite.isEmpty(); });
    require(a.invite == a.client.origin() + "/#invite=" + invite, "Wrong invitation URL");
    b.client.login(address, "Женя", password, invite, true);
    wait("Second registration / media handshake", [&] { return b.id && b.ready; });
    require(a.id != b.id && a.channel == b.channel, "Wrong user or channel");
    require(a.screenWatch && b.screenWatch, "Screen subscriptions not advertised");

    const QString text = "Проверка из Qt 🎧";
    require(
        a.client.send({{"type", "post"}, {"channel", a.channel}, {"body", text}, {"nonce", "qt-message"}}),
        "Text not queued");
    wait("Text delivery", [&] { return b.message.value("body") == text; });
    const auto messageId = b.message.value("id").toInt();
    require(messageId && b.message.value("user") == a.id, "Wrong author");

    const auto path = dir.filePath("Звук 1.bin");
    const QByteArray bytes = QByteArray("abc\0\xff", 5).repeated(40000);
    QFile file(path);
    require(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size(), "File setup");
    file.close();
    b.client.upload(b.channel, path, "С файлом", "qt-file", messageId);
    wait("Upload and broadcast", [&] { return b.uploaded && a.message.value("nonce") == "qt-file"; });
    const auto info = a.message.value("file").toObject();
    require(info.value("name") == "Звук 1.bin" && a.message.value("reply") == messageId, "Filename/reply");
    QFile output(dir.filePath("received.bin"));
    a.client.download(info.value("id").toString(), output.fileName());
    wait("Download", [&] { return a.downloaded == output.fileName(); });
    require(output.open(QIODevice::ReadOnly) && output.readAll() == bytes, "File content changed");

    const QJsonObject join{{"type", "voice"}, {"room", -1}, {"active", true}, {"camera", true}};
    require(a.client.send(join) && b.client.send(join), "Join not queued");
    wait("Voice presence", [&] { return b.inVoice(a.id) && b.inVoice(b.id); });
    QByteArray audio(960, 'a'), video(70000, 'v'), sender(4, '\0');
    video[0] = 1; // Synthetic camera payload. This checks transport only.
    qToLittleEndian<quint32>(a.id, sender.data());
    a.client.sendAudio(audio);
    a.client.sendVideo(video);
    wait("Audio and video delivery", [&] { return !b.audio.isEmpty() && !b.video.isEmpty(); });
    require(b.audio == sender + audio && b.video == sender + video, "Media payload changed");

    auto present = join;
    present.insert("screen", true);
    require(a.client.send(present), "Screen start not queued");
    wait("Screen announced",
         [&] { return a.member(a.id).value("screen").toBool() && b.member(a.id).value("screen").toBool(); });
    require(a.member(a.id).value("screenViewers") == QJsonArray{}, "Unexpected initial viewers");
    const auto desktop = QByteArray(1, screenKind) + "synthetic screen";
    auto checkPrivate = [&](char marker) {
        // A camera packet on the same ordered video socket acts as a barrier.
        const auto camera = QByteArray(1, cameraKind) + "camera" + marker;
        const auto before = b.screenPackets;
        a.client.sendVideo(desktop);
        a.client.sendVideo(camera);
        wait("Camera blocked without subscription", [&] { return b.video == sender + camera; });
        require(b.screenPackets == before, "Screen delivered without subscription");
    };
    checkPrivate('1');
    require(b.watch(a.id), "Watch not queued");
    wait("Viewer joined", [&] { return a.member(a.id).value("screenViewers") == QJsonArray{b.id}; });
    a.client.sendVideo(desktop);
    wait("Subscribed screen delivery", [&] { return b.video == sender + desktop; });
    require(b.watch(0), "Unwatch not queued");
    wait("Viewer left", [&] { return a.member(a.id).value("screenViewers") == QJsonArray{}; });
    checkPrivate('2');
    require(a.client.send(join), "Screen stop not queued");
    wait("Screen stopped", [&] { return !b.member(a.id).value("screen").toBool(); });

    if (qEnvironmentVariableIsSet("KRUG_STREAM_TEST")) {
        // Opt-in paced benchmark. Report throughput, don't impose one machine's speed on CI.
        // These simulated guests use their own settings, just like separate devices.
        const auto originalName = QCoreApplication::applicationName();
        QCoreApplication::setApplicationName("StreamGuests");
        Peer c, d;
        for (auto* p : {&c, &d}) {
            p->client.login(address, p == &c ? "Коля" : "Лера", password, invite);
            wait("Extra viewer", [&] { return p->id && p->ready; });
            require(p->screenWatch, "Guest cannot subscribe");
        }
        QCoreApplication::setApplicationName(originalName);
        QJsonObject stream = join;
        stream.insert("screenHD", true);
        stream.insert("screenVP8", true);
        for (auto* p : {&a, &b, &c, &d})
            require(p->client.send(stream), "Join stream");
        wait("VP8 negotiation", [&] {
            int n = 0;
            for (const auto& u : a.users)
                n += u.toObject()["screenVP8"].toBool();
            return n == 4;
        });

        QImage canvas(2560, 1440, QImage::Format_RGB32);
        canvas.fill(qRgb(21, 22, 32));
        QPainter paint(&canvas);
        QRandomGenerator rng(2345);
        for (int i = 0; i < 1100; ++i)
            paint.fillRect(rng.bounded(2560), rng.bounded(1440), 20 + rng.bounded(160), 4 + rng.bounded(48),
                           QColor::fromRgb(rng.generate()));
        paint.end();

        const int seconds = std::clamp(qEnvironmentVariableIntValue("KRUG_STREAM_TEST"), 2, 35);
        const int target = seconds * 60;
        int captured = 0, sent = 0, bad = 0;
        qint64 bytes = 0;
        QElapsedTimer clock;
        std::array<int, 3> warmup{}, decoded{};
        std::array<qint64, 3> last{}, worst{};
        std::array<Peer*, 3> peers{&b, &c, &d};
        QJsonArray subscribers;
        std::array<Media, 3> viewers;
        Media tx;
        QVideoSink* sink = MediaTest::source(tx);
        tx.setVideoBacklog([&] { return a.client.videoBacklog(); });
        QObject::connect(&tx, &Media::videoState, &tx, [&](int, bool on) {
            stream.insert("screen", on);
            a.client.send(stream);
        });
        QObject::connect(&a.client, &Transport::eventReceived, &tx, [&](QJsonObject e) {
            if (e["type"] != "users")
                return;
            const auto self = a.member(a.id);
            const auto current = self["screenViewers"].toArray();
            const bool added = std::any_of(current.begin(), current.end(),
                                           [&](const QJsonValue& id) { return !subscribers.contains(id); });
            subscribers = current;
            tx.setScreenPeers(self["screenHD"].toBool(), self["screen"].toBool(), added,
                              self["screenVP8"].toBool(), !subscribers.isEmpty());
        });
        QObject::connect(&tx, &Media::videoOut, &tx, [&](QByteArray data) {
            if (subscribers.isEmpty() || !screen::isVp8(data))
                ++bad;
            if (clock.isValid()) {
                ++sent;
                bytes += data.size();
            }
            a.client.sendVideo(data);
        });
        QObject::connect(&a.client, &Transport::videoCongested, &tx, &Media::videoCongested);
        for (int i = 0; i < 3; ++i) {
            MediaTest::watch(viewers[i]);
            QObject::connect(&peers[i]->client, &Transport::videoIn, &viewers[i], &Media::receiveVideo);
            QObject::connect(
                &viewers[i], &Media::frame, &viewers[i], [&, i](int sender, int kind, const QImage& image) {
                    if (sender != a.id || kind != screenKind || image.size() != QSize(1920, 1080))
                        ++bad;
                    if (!clock.isValid()) {
                        ++warmup[i];
                        return;
                    }
                    const auto now = clock.nsecsElapsed();
                    if (decoded[i]++)
                        worst[i] = std::max(worst[i], now - last[i]);
                    last[i] = now;
                });
        }
        // Each join requests a fresh keyframe. Let every current viewer decode it
        // before adding the next, so no handshake or warmup enters the sample.
        sink->setVideoFrame(QVideoFrame(canvas.copy(0, 0, 1920, 1080)));
        wait("Screen visible to guests", [&] {
            return std::all_of(peers.begin(), peers.end(),
                               [&](Peer* p) { return p->member(a.id).value("screen").toBool(); });
        });
        for (int i = 0; i < 3; ++i) {
            const auto before = warmup;
            require(peers[i]->watch(a.id), "Guest subscription not queued");
            wait("VP8 subscription and keyframe", [&] {
                if (subscribers.size() != i + 1)
                    return false;
                for (int j = 0; j <= i; ++j)
                    if (!subscribers.contains(peers[j]->id) || warmup[j] <= before[j])
                        return false;
                return true;
            });
        }
        QTimer pace;
        pace.setTimerType(Qt::PreciseTimer);
        QEventLoop loop;
        int lastDue = -1;
        QObject::connect(&pace, &QTimer::timeout, &loop, [&] {
            const int due = int(clock.nsecsElapsed() * 60 / 1000000000);
            if (due >= target) {
                loop.quit();
                return;
            }
            if (due <= lastDue)
                return;
            lastDue = due;
            const int offset = 320 - std::abs(320 - (due % 640));
            sink->setVideoFrame(QVideoFrame(canvas.copy(2 * offset, offset, 1920, 1080)));
            ++captured;
        });
        clock.start();
        pace.start(1);
        loop.exec();
        pace.stop();
        const double elapsed = clock.nsecsElapsed() / 1e9;
        std::cout << "1080p60 " << seconds << " s, source " << captured << ", VP8 " << sent << ", Mbps "
                  << bytes * 8.0 / elapsed / 1e6 << std::endl;
        for (int i = 0; i < 3; ++i) {
            std::cout << "viewer " << i + 1 << ": " << decoded[i] << " frames, "
                      << double(decoded[i]) / elapsed << " fps, longest gap " << worst[i] / 1e6 << " ms"
                      << std::endl;
            require(decoded[i] >= 2, "Stream not decoded");
        }
        require(!bad, "Unexpected video format, sender or audience");
        tx.stop();
        c.client.logout();
        d.client.logout();
    }

    for (auto* socket : a.client.findChildren<QWebSocket*>()) {
        if (socket->requestUrl().path() == "/ws") {
            socket->abort();
            break;
        }
    }
    wait("Automatic reconnect", [&] { return a.losses > 0 && a.hellos > 1 && a.ready; });
    require(!a.inVoice(a.id), "Unexpected microphone reconnect");

    const int lastUser = b.id;
    b.client.resume(address);
    wait("Resume saved session", [&] { return b.hellos > 1 && b.ready; });
    require(b.id == lastUser, "Restored a different account");
    b.client.logout();
    require(b.signedOut && QSettings().allKeys().isEmpty(), "Session retained after logout");
    a.client.logout();
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    app.setOrganizationName("KrugTest");
    app.setOrganizationDomain("krug-test.invalid");
    app.setApplicationName("Transport");
    try {
        require(argc == 3, "Usage: transport_test http://127.0.0.1:PORT INVITE");
        const auto address = app.arguments()[1];
        const auto host = QUrl(address).host();
        require(host == "127.0.0.1" || host == "localhost" || host == "::1", "Use a local test server");
        QTemporaryDir dir;
        require(dir.isValid(), "Temporary directory unavailable");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.path());
        QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, dir.path());
        test(address, app.arguments()[2], dir);
        std::cout << "OK: Qt chat, attachment, audio/video relay, screen subscriptions, reconnect, resume, "
                     "logout\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
