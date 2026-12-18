// Device-free updater tests with a synthetic signing key and no real installer.
#include "updates/detail/state.hpp"
#include "monocypher/monocypher-ed25519.h"
#include <QApplication>
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMouseEvent>
#include <QSettings>
using namespace updates;

// Act like a slow connection. All HTTP requests stay inside this test.
class PendingReply final : public QNetworkReply {
  public:
    PendingReply(const QNetworkRequest& req, QObject* parent) : QNetworkReply(parent) {
        setRequest(req);
        setUrl(req.url());
        open(ReadOnly);
    }
    void abort() override {
        setError(OperationCanceledError, "cancelled");
        setFinished(true);
        emit finished();
    }
    qint64 readData(char*, qint64) override { return -1; }
};
class FakeNetwork : public QNetworkAccessManager {
  public:
    int requests = 0;
    QNetworkReply* createRequest(Operation, const QNetworkRequest& req, QIODevice*) override {
        ++requests;
        return new PendingReply(req, this);
    }
};

static void click(QPushButton* button) {
    const auto pos = button->rect().center();
    for (auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
        QMouseEvent event(type, pos, button->mapToGlobal(pos), Qt::LeftButton,
                          type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(button, &event);
    }
}
#include <QTemporaryDir>
#include <iostream>
#include <stdexcept>

static bool launched = false;
bool launchKrugInstaller(const QString&) {
    launched = true;
    return true;
}
void require(bool ok, const char* message) {
    if (!ok)
        throw std::runtime_error(message);
}
struct UpdateTest {
    static void run(const QString& dir) {
        uint8_t seed[32]{1}, secret[64], pub[32];
        crypto_ed25519_key_pair(secret, pub, seed);
        const QByteArray key(reinterpret_cast<const char*>(pub), sizeof(pub));
        const QByteArray body = "package bytes";
        const auto digest = QCryptographicHash::hash(body, QCryptographicHash::Sha256);
        auto sign = [&](QString version, QString id = "chat.krug.desktop", qint64 size = 13) {
            const QJsonObject file{{"size", size}, {"sha256", QString::fromLatin1(digest.toHex())}};
            const QJsonObject data{
                {"app", id}, {"version", version}, {"files", QJsonObject{{assetName(version), file}}}};
            const auto payload = QJsonDocument(data).toJson(QJsonDocument::Compact);
            QByteArray signature(64, '\0');
            crypto_ed25519_sign(reinterpret_cast<uint8_t*>(signature.data()), secret,
                                reinterpret_cast<const uint8_t*>(payload.constData()), payload.size());
            return QJsonDocument(QJsonObject{{"payload", QString::fromLatin1(payload.toBase64())},
                                             {"signature", QString::fromLatin1(signature.toBase64())}})
                .toJson(QJsonDocument::Compact);
        };
        auto json = sign("2.10.0");
        auto release = parseRelease(json, key);
        require(release.newerThan("2.9.9") && !release.newerThan("2.10.0") && !release.newerThan("3.0.0"),
                "semver");
        require(parseRelease(json, QByteArray::fromHex(publicKey)).file.isEmpty(), "untrusted key");
        json[20] ^= 1;
        require(parseRelease(json, key).file.isEmpty(), "tampered");
        require(parseRelease(sign("2.10.0", "other"), key).file.isEmpty(), "wrong app");
        for (auto v : {"../", "2.10.0rc", "2.10", "02.10.0", "-1.0.0", "2.10.0.0", "9.42.0/../"})
            require(parseRelease(sign(v), key).file.isEmpty(), "malformed version");
        require(parseRelease(sign("2.0.0", "chat.krug.desktop", 300000000), key).file.isEmpty(), "too large");
        require(trustedHost(QUrl("https://release-assets.githubusercontent.com/file")), "trusted redirect");
        for (auto url : {"http://github.com/x", "https://github.com.evil.example/x", "file:///tmp/x",
                         "https://github.com:8787/x", "https://user@github.com/x"})
            require(!trustedHost(QUrl(url)), "untrusted redirect");
        bool busy = true;
        QWidget window;
        FakeNetwork network;
        Updater updater(&window, [&] { return busy; }, &network);
        auto& state = *updater.state;
        state.check();
        require(!state.active && state.deferred, "defer during call");
        state.automatic->setChecked(false);
        require(!state.deferred && !QSettings().value("autoUpdate").toBool(), "disable updates");
        window.show();
        updater.showSettings();
        QApplication::processEvents();
        auto* button = state.panel.findChild<QPushButton*>("checkUpdates");
        require(button && button->isVisible() && button->isEnabled() && !network.requests,
                "available on opening, no implicit request");
        click(button);
        require(network.requests == 1 && state.active && state.manual &&
                    state.active->url().path().endsWith("/latest/download/krug-update.json") &&
                    !state.target && button->isEnabled(),
                "manual manifest check in call");
        QMetaObject::invokeMethod(&state.idle, "timeout", Qt::DirectConnection);
        require(state.active && !state.deferred, "call must not cancel manual manifest");
        click(button);
        require(!state.active && button->isEnabled(), "cancel active request");
        busy = false;
        click(button);
        require(network.requests == 2 && state.active, "retry after cancellation");
        state.active->abort();
        require(!state.active && button->isEnabled(), "recover from network failure");
        state.panel.hide();
        updater.showSettings();
        click(button);
        require(network.requests == 3 && state.active, "retry on reopen");
        click(button);
        busy = true;
        state.release = release;
        state.path = dir + "/" + release.file;
        QFile file(state.path);
        require(file.open(QIODevice::WriteOnly) && file.write(body) == body.size(), "write");
        file.close();
        state.downloaded();
        require(state.ready && !launched, "ready without launch");
        state.install();
        require(!launched, "blocked install in call");
        busy = false;
        require(file.open(QIODevice::WriteOnly) && file.write(QByteArray(body.size(), 'x')) == body.size(),
                "replace file");
        file.close();
        state.install();
        require(!launched && !state.ready, "tampered after verification");
        require(file.open(QIODevice::WriteOnly) && file.write(body) == body.size(), "rewrite");
        file.close();
        state.downloaded();
        state.install();
        require(launched, "explicit install");
    }
};

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setOrganizationName("DoscordTest");
    app.setApplicationName("UpdateTest");
    QTemporaryDir tmp;
    if (!tmp.isValid())
        return 2;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, tmp.path());
    QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, tmp.path());
    try {
        UpdateTest::run(tmp.path());
        std::cout << "Signature, release, version, redirects, pause, consent and tamper checks passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
