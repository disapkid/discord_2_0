#include "updates/install_update.hpp"

#include <QEventLoop>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <unistd.h>

bool launchKrugInstaller(const QString& path) {
    // The updater has verified the signed release and the user has accepted it.
    // Only pass a local package in a directory controlled by this user to pacman.
    static const QRegularExpression packageName(
        R"(\Akrug-desktop-[0-9]+\.[0-9]+\.[0-9]+-[1-9][0-9]*-x86_64\.pkg\.tar\.zst\z)");
    const QFileInfo file(path);
    if (!file.isAbsolute() || path.contains(QChar::Null) || !packageName.match(file.fileName()).hasMatch() ||
        file.isSymLink() || !file.isFile() || !file.isReadable() || file.size() <= 0)
        return false;
    const auto package = file.canonicalFilePath();
    if (package.isEmpty() || package.contains("://"))
        return false;
    const QFileInfo folder(file.canonicalPath());
    for (const auto& entry : {file, folder})
        if (entry.ownerId() != getuid() || (entry.permissions() & (QFile::WriteGroup | QFile::WriteOther)))
            return false;

    const QString pkexec = "/usr/bin/pkexec";
    const QString pacman = "/usr/bin/pacman";
    if (!QFileInfo(pkexec).isExecutable() || !QFileInfo(pacman).isExecutable())
        return false;

    // Polkit handles authentication outside Krug. There is no terminal for
    // pacman's second confirmation. Leave signature and dependency policy intact.
    QProcess installer;
    installer.setWorkingDirectory("/");
    installer.setStandardInputFile(QProcess::nullDevice());
    installer.setProcessChannelMode(QProcess::ForwardedChannels);
    QEventLoop wait;
    QObject::connect(&installer, &QProcess::finished, &wait, &QEventLoop::quit);
    QObject::connect(&installer, &QProcess::errorOccurred, &wait, [&](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            wait.quit();
    });
    installer.start(pkexec, {"--disable-internal-agent", pacman, "-U", "--noconfirm", "--", package});
    if (installer.state() != QProcess::NotRunning)
        wait.exec(QEventLoop::ExcludeUserInputEvents);
    // If the application is exiting, never kill a running package transaction.
    if (installer.state() != QProcess::NotRunning)
        installer.waitForFinished(-1);
    return installer.error() == QProcess::UnknownError && installer.exitStatus() == QProcess::NormalExit &&
           installer.exitCode() == 0;
}
