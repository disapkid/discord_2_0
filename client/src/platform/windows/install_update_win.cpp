#include "updates/install_update.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QProcess>

bool launchKrugInstaller(const QString& path) {
    const QFileInfo setup(path);
    if (path.contains(QChar::Null) || !setup.isAbsolute() || setup.isSymLink() || !setup.isFile() ||
        !setup.isReadable() || setup.size() <= 0 || setup.fileName() != "Krug-Windows-Setup.exe")
        return false;
    const auto executable = QDir::fromNativeSeparators(setup.canonicalFilePath());
    if (executable.isEmpty() || executable.startsWith("//"))
        return false;
    // The verified installer waits for this process to exit before touching the installation.
    const auto argument = QStringLiteral("/KRUGUPDATE=") + QString::number(QCoreApplication::applicationPid());
    return QProcess::startDetached(executable, {argument}, setup.canonicalPath());
}
