// Run only against an empty, temporary Krug instance on loopback.
#include "../client/transport.hpp"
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

namespace {
void require(bool ok, const char* reason) {
    if (!ok)
        throw std::runtime_error(reason);
}

struct Peer {
    Transport client;
    int id = 0, channel = 0, hellos = 0, losses = 0;
    bool ready = false, uploaded = false, signedOut = false;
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
        QObject::connect(&client, &Transport::videoIn, &client, [this](QByteArray data) { video = data; });
        QObject::connect(&client, &Transport::uploaded, &client,
                         [this](QString nonce, bool ok) { uploaded = ok && nonce == "qt-file"; });
        QObject::connect(&client, &Transport::downloaded, &client,
                         [this](QString file) { downloaded = file; });
        QObject::connect(&client, &Transport::eventReceived, &client, [this](QJsonObject event) {
            const auto type = event.value("type").toString();
            if (type == "hello") {
                id = event.value("me").toInt();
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

    bool inVoice(int user) const {
        for (const auto& value : users) {
            const auto u = value.toObject();
            if (u.value("id").toInt() == user)
                return u.value("voice").toBool();
        }
        return false;
    }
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
    a.client.invite();
    wait("Invitation", [&] { return !a.invite.isEmpty(); });
    require(a.invite == a.client.origin() + "/#invite=" + invite, "Wrong invitation URL");
    b.client.login(address, "Женя", password, invite);
    wait("Second registration / media handshake", [&] { return b.id && b.ready; });
    require(a.id != b.id && a.channel == b.channel, "Wrong user or channel");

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
        std::cout << "OK: two Qt clients, chat, attachment, audio/video relay, reconnect, resume, logout\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
