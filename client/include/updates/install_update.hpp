#pragma once
#include <QString>

// Called on the GUI thread only after package verification and user consent.
bool launchKrugInstaller(const QString& path);
