// Device-free updater tests with a synthetic signing key and no real installer.
#include "updater.cpp"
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
        Updater updater(&window, [&] { return busy; });
        auto& state = *updater.state;
        state.check();
        require(!state.active && state.deferred, "defer during call");
        state.automatic->setChecked(false);
        require(!state.deferred && !QSettings().value("autoUpdate").toBool(), "disable updates");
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
