#include "updates/release.hpp"
#include "monocypher/monocypher-ed25519.h"
#include <QCryptographicHash>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QVersionNumber>
namespace updates {
QString assetName(const QString& version) {
#if defined(Q_OS_WIN)
    Q_UNUSED(version)
    return "Krug-Windows-Setup.exe";
#elif defined(Q_OS_MACOS)
    Q_UNUSED(version)
    return "Krug-macOS.pkg";
#else
    return "krug-desktop-" + version + "-1-x86_64.pkg.tar.zst";
#endif
}
bool Release::newerThan(const QString& current) const {
    if (file.isEmpty())
        return false;
    // Only the installed client may be a beta. Signed updates remain stable releases.
    static const QRegularExpression beta(QStringLiteral(R"(^-beta\.[1-9][0-9]*\z)"));
    return QVersionNumber::fromString(version) > QVersionNumber::fromString(current) ||
           (current.startsWith(version) && beta.match(current.mid(version.size())).hasMatch());
}

bool Release::matches(const QString& path) const {
    const QFileInfo info(path);
    QFile input(path);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    return info.isFile() && !info.isSymLink() && info.size() == size && input.open(QIODevice::ReadOnly) &&
           hash.addData(&input) && input.atEnd() && hash.result() == digest;
}

Release parseRelease(const QByteArray& response, const QByteArray& key) {
    if (response.size() > manifestLimit || key.size() != 32)
        return {};
    auto envelope = QJsonDocument::fromJson(response).object();
    auto decode = [&](QString name) {
        return QByteArray::fromBase64(envelope[name].toString().toLatin1(),
                                      QByteArray::AbortOnBase64DecodingErrors);
    };
    const auto signature = decode("signature"), data = decode("payload");
    auto bytes = [](const QByteArray& a) { return reinterpret_cast<const uint8_t*>(a.constData()); };
    if (signature.size() != 64 || data.isEmpty() ||
        crypto_ed25519_check(bytes(signature), bytes(key), bytes(data), data.size()) != 0)
        return {};
    const auto payload = QJsonDocument::fromJson(data).object();
    const auto version = payload["version"].toString();
    const auto number = QVersionNumber::fromString(version);
    if (payload["app"] != "chat.krug.desktop" || number.segmentCount() != 3 || number.toString() != version)
        return {};
    const QString file = assetName(version);
    const auto entry = payload["files"].toObject()[file].toObject();
    const qint64 size = entry["size"].toInteger();
    const QByteArray hex = entry["sha256"].toString().toLatin1();
    const QByteArray digest = QByteArray::fromHex(hex);
    if (size <= 0 || size > 256 * 1024 * 1024 || digest.size() != 32 || hex != digest.toHex())
        return {};
    return {version, file, size, digest};
}
bool trustedHost(const QUrl& url) {
    return url.isValid() && url.scheme() == "https" && url.port(443) == 443 && url.userInfo().isEmpty() &&
           (url.host() == "github.com" || url.host() == "release-assets.githubusercontent.com" ||
            url.host() == "objects.githubusercontent.com");
}
QString updateDir() {
    const QString base = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (base.isEmpty() || !QDir::isAbsolutePath(base))
        return {};
    const auto path = QDir(base).absoluteFilePath("updates");
    if (QFileInfo(path).isSymLink() || !QDir().mkpath(path))
        return {};
#ifdef Q_OS_UNIX
    if (!QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner))
        return {};
#endif
    return path;
}
} // namespace updates
