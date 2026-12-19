#pragma once
#include <QtWidgets>
#include <functional>

namespace ui {
struct PickerScreen {
    QString name;
    QSize size;
};
struct PickerChoice {
    bool accepted = false;
    bool isWindow = false;
    int index = -1;
    int quality = 0;
};
QDialog* buildSourceDialog(QWidget* parent, const QList<PickerScreen>& screens,
                           const QStringList& windowTitles, int profile,
                           std::function<void(PickerChoice)> onFinished);
} // namespace ui
