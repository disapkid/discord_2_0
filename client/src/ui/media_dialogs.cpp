#include "ui/detail/window.hpp"
#include "video/screen_encoder.hpp"
#include <QMediaDevices>
#include <QCameraDevice>
#include <QAudioDevice>
#include <QWindowCapture>
namespace ui {

QComboBox* profilePicker(int selected) {
    auto combo = new QComboBox;
    for (const auto& option : screen::presets)
        combo->addItem(QString::fromUtf8(option.name));
    combo->setCurrentIndex(screen::validProfile(selected));
    return combo;
}

void Window::pickSource(int profile) {
    auto dialog = new QDialog(this);
    connect(&media, &Media::videoState, dialog, [dialog](int kind, bool active) {
        if (kind == 2 && !active && dialog->isVisible())
            dialog->reject();
    });
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle("Демонстрация экрана");
    dialog->resize(480, 360);
    auto layout = new QVBoxLayout(dialog);
    layout->addWidget(new QLabel("Что показать участникам канала?"));
    auto list = new QListWidget;
    layout->addWidget(list);
    auto quality = profilePicker(profile);
    layout->addWidget(new QLabel("Качество трансляции"));
    layout->addWidget(quality);
    QList<QPointer<QScreen>> screens;
    for (auto screen : QGuiApplication::screens()) {
        screens.append(screen);
        list->addItem(QString("Экран %1   ·   %2   (%3 × %4)")
                          .arg(screens.size())
                          .arg(screen->name())
                          .arg(screen->size().width())
                          .arg(screen->size().height()));
    }
    QList<QCapturableWindow> windows;
    for (const auto& window : QWindowCapture::capturableWindows()) {
        if (!window.isValid() || window.description().trimmed().isEmpty())
            continue;
        windows.append(window);
        list->addItem("Окно   ·   " + window.description());
    }
    auto buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText("Показать");
    buttons->button(QDialogButtonBox::Cancel)->setText("Отмена");
    layout->addWidget(buttons);
    if (list->count())
        list->setCurrentRow(0);
    else {
        dialog->deleteLater();
        media.selectSource(nullptr, {}, profile);
        return;
    }
    connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(list, &QListWidget::itemDoubleClicked, dialog, &QDialog::accept);
    connect(dialog, &QDialog::finished, this, [this, list, screens, windows, quality](int result) {
        int row = list->currentRow();
        if (result != QDialog::Accepted || row < 0)
            return media.stopVideo(2);
        if (row < screens.size())
            media.selectSource(screens[row], {}, quality->currentIndex());
        else
            media.selectSource(nullptr, windows.value(row - screens.size()), quality->currentIndex());
    });
    dialog->open();
}

void Window::mediaSettings() {
    QDialog dialog(this);
    dialog.setWindowTitle("Звук и видео");
    dialog.setMinimumWidth(420);
    QFormLayout form(&dialog);
    form.setContentsMargins(22, 22, 22, 22);
    form.setSpacing(14);
    QSettings prefs;
    auto choices = [&](QString label, QString key, auto devices) {
        auto list = new QComboBox;
        list->addItem("Как в системе", QByteArray{});
        for (auto device : devices)
            list->addItem(device.description(), device.id());
        auto saved = prefs.value(key).toByteArray();
        if (!saved.isEmpty() && list->findData(saved) < 0)
            list->addItem("Устройство отключено", saved);
        list->setCurrentIndex(qMax(0, list->findData(saved)));
        form.addRow(label, list);
        return list;
    };
    auto mic = choices("Микрофон", "devices/mic", QMediaDevices::audioInputs());
    auto speakers = choices("Звук", "devices/speakers", QMediaDevices::audioOutputs());
    auto camera = choices("Камера", "devices/camera", QMediaDevices::videoInputs());
    auto volume = new QSlider(Qt::Horizontal);
    volume->setRange(0, 100);
    volume->setValue(prefs.value("devices/volume", 100).toInt());
    form.addRow("Громкость", volume);
    auto sounds = new QCheckBox("Звуки входа, выхода и отправки сообщений");
    sounds->setObjectName("eventSounds");
    sounds->setChecked(prefs.value("devices/eventSounds", true).toBool());
    form.addRow(sounds);
    const int previousQuality = prefs.value("screen/profile", int(screen::FullHD60)).toInt();
    auto quality = profilePicker(previousQuality);
    form.addRow("Показ экрана", quality);
    auto guide =
        new QLabel("Если при показе растёт нагрузка на процессор, выберите «Движение» (720p, 30 к/с) "
                   "или «Экономия» (720p, 15 к/с). Кодек WebRTC виден в подсказке у частоты кадров.");
    guide->setWordWrap(true);
    guide->setStyleSheet("color:#a5a7b5");
    form.addRow(guide);
    auto noise = new QCheckBox("Шумоподавление микрофона");
    noise->setObjectName("noiseSuppression");
    noise->setToolTip(
        "WebRTC подавляет шум микрофона на вашем компьютере. Эхоподавление работает отдельно.");
    noise->setChecked(prefs.value("devices/noise", true).toBool());
    form.addRow(noise);
    auto listen = new QCheckBox("Входить без микрофона");
    listen->setChecked(prefs.value("devices/listenOnly", false).toBool());
    mic->setDisabled(listen->isChecked());
    connect(listen, &QCheckBox::toggled, mic, &QWidget::setDisabled);
    form.addRow(listen);
    if (media.inCall()) {
        auto hint = new QLabel(
            "Выбор устройств и режим без микрофона вступят в силу при следующем входе в разговор.");
        hint->setWordWrap(true);
        hint->setStyleSheet("color:#a5a7b5");
        form.addRow(hint);
    }
    auto buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Save)->setText("Сохранить");
    buttons->button(QDialogButtonBox::Cancel)->setText("Отмена");
    form.addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted)
        return;
    prefs.setValue("devices/mic", mic->currentData());
    prefs.setValue("devices/speakers", speakers->currentData());
    prefs.setValue("devices/camera", camera->currentData());
    prefs.setValue("devices/listenOnly", listen->isChecked());
    prefs.setValue("devices/volume", volume->value());
    prefs.setValue("devices/eventSounds", sounds->isChecked());
    prefs.setValue("devices/noise", noise->isChecked());
    media.applySettings(noise->isChecked(), quality->currentIndex(), volume->value());
    if (videoOn[2] && (previousQuality == screen::FullHD60) != (quality->currentIndex() == screen::FullHD60))
        syncVoice();
}
} // namespace ui
