#include "updates/install_update.hpp"
#include <QProcess>

bool launchKrugInstaller(const QString& path) {
    // Let macOS Installer handle authorization, policy and package installation.
    return QProcess::startDetached("/usr/bin/open", {"-b", "com.apple.installer", path});
}
