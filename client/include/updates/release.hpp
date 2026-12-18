#pragma once
#include <QByteArray>
#include <QString>
#include <QUrl>

namespace updates {
inline constexpr auto releases = "https://github.com/disapkid/discord_2_0/releases/";
inline constexpr auto publicKey = "8ed305b49637884cfe064957e8920e291c0269d84a69fa80765eb6b4c8a87d10";
inline constexpr int manifestLimit = 16384;
inline constexpr auto pollInterval = 6 * 60 * 60 * 1000;

struct Release {
    QString version;
    QString file;
    qint64 size = 0;
    QByteArray digest;
    bool newerThan(const QString& current) const;
    bool matches(const QString& path) const;
};

QString assetName(const QString& version);
Release parseRelease(const QByteArray& response, const QByteArray& key);
bool trustedHost(const QUrl& url);
QString updateDir();
} // namespace updates
