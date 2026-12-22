#include "ui/detail/window.hpp"
#include "ui/detail/source_picker.hpp"
#include "domain/window_filter.hpp"
#include "video/screen_encoder.hpp"
#include <QMediaDevices>
#include <QCameraDevice>
#include <QAudioDevice>
#include <QWindowCapture>
#include <string_view>
namespace ui {

QComboBox* profilePicker(int selected) {
    auto combo = new QComboBox;
    for (const auto& option : screen::presets)
        combo->addItem(QString::fromUtf8(option.name));
    combo->setCurrentIndex(screen::validProfile(selected));
    return combo;
}

QDialog* buildSourceDialog(QWidget* parent, const QList<PickerScreen>& screens,
                           const QStringList& windowTitles, int profile,
                           std::function<void(PickerChoice)> onFinished) {
    auto dialog = new QDialog(parent);
    dialog->setObjectName("sourcePickerDialog");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle("Демонстрация экрана");
    dialog->resize(500, 420);
    dialog->setStyleSheet(R"(
        #sourcePickerDialog QTabWidget::pane {
            border: 1px solid #32333d;
            border-radius: 8px;
            background: #18191e;
            top: -1px;
        }
        #sourcePickerDialog QTabBar::tab {
            background: #262731;
            color: #aeb0bf;
            border: 1px solid #32333d;
            border-bottom: none;
            border-top-left-radius: 7px;
            border-top-right-radius: 7px;
            padding: 7px 18px;
            margin-right: 4px;
            font-weight: 600;
        }
        #sourcePickerDialog QTabBar::tab:selected {
            background: #383248;
            color: #f1f1f5;
            border-color: #6b57ad;
        }
        #sourcePickerDialog QTabBar::tab:hover:!selected {
            background: #2f303c;
            color: #f1f1f5;
        }
        #sourcePickerDialog QListWidget {
            background: transparent;
            border: none;
            padding: 6px;
            outline: none;
        }
        #sourcePickerDialog QListWidget::item {
            padding: 7px 10px;
            border-radius: 6px;
        }
        #sourcePickerDialog QListWidget::item:hover {
            background: #272831;
        }
        #sourcePickerDialog QListWidget::item:selected {
            background: #6b57ad;
            color: #ffffff;
        }
    )");

    auto layout = new QVBoxLayout(dialog);
    layout->setContentsMargins(18, 16, 18, 16);
    layout->setSpacing(10);
    layout->addWidget(new QLabel("Что показать участникам канала?"));

    auto tabs = new QTabWidget;
    tabs->setObjectName("sourceTabs");
    auto screenList = new QListWidget;
    screenList->setObjectName("screenList");
    for (int i = 0; i < screens.size(); ++i) {
        const auto& screen = screens[i];
        auto* item = new QListWidgetItem(QString("Экран %1").arg(i + 1));
        if (!screen.name.isEmpty() && screen.size.isValid())
            item->setToolTip(
                QString("%1 (%2 × %3)").arg(screen.name).arg(screen.size.width()).arg(screen.size.height()));
        else if (screen.size.isValid())
            item->setToolTip(QString("%1 × %2").arg(screen.size.width()).arg(screen.size.height()));
        else if (!screen.name.isEmpty())
            item->setToolTip(screen.name);
        screenList->addItem(item);
    }

    auto windowList = new QListWidget;
    windowList->setObjectName("windowList");
    for (const auto& title : windowTitles) {
        auto* item = new QListWidgetItem(title);
        item->setToolTip(title);
        windowList->addItem(item);
    }

    tabs->addTab(screenList, "Экраны");
    tabs->addTab(windowList, "Окна");
    layout->addWidget(tabs, 1);

    auto quality = profilePicker(profile);
    quality->setObjectName("sourceQuality");
    layout->addWidget(new QLabel("Качество трансляции"));
    layout->addWidget(quality);

    auto buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    auto* okButton = buttons->button(QDialogButtonBox::Ok);
    okButton->setText("Показать");
    buttons->button(QDialogButtonBox::Cancel)->setText("Отмена");
    layout->addWidget(buttons);

    if (screenList->count() > 0)
        screenList->setCurrentRow(0);
    if (windowList->count() > 0)
        windowList->setCurrentRow(0);
    tabs->setCurrentIndex(screenList->count() > 0 ? 0 : 1);

    auto selectedRow = [](QListWidget* list) -> int {
        const auto selected = list->selectedItems();
        return selected.isEmpty() ? -1 : list->row(selected.first());
    };
    auto updateAccept = [tabs, screenList, windowList, okButton, selectedRow] {
        auto* active = tabs->currentIndex() == 0 ? screenList : windowList;
        okButton->setEnabled(selectedRow(active) >= 0);
    };
    updateAccept();
    QObject::connect(tabs, &QTabWidget::currentChanged, dialog, updateAccept);
    QObject::connect(screenList, &QListWidget::itemSelectionChanged, dialog, updateAccept);
    QObject::connect(windowList, &QListWidget::itemSelectionChanged, dialog, updateAccept);
    QObject::connect(screenList, &QListWidget::currentRowChanged, dialog, updateAccept);
    QObject::connect(windowList, &QListWidget::currentRowChanged, dialog, updateAccept);
    QObject::connect(buttons, &QDialogButtonBox::accepted, dialog, [dialog, tabs, screenList, windowList, selectedRow] {
        auto* active = tabs->currentIndex() == 0 ? screenList : windowList;
        if (selectedRow(active) >= 0)
            dialog->accept();
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    QObject::connect(screenList, &QListWidget::itemDoubleClicked, dialog, [dialog](QListWidgetItem* item) {
        if (item && item->isSelected())
            dialog->accept();
    });
    QObject::connect(windowList, &QListWidget::itemDoubleClicked, dialog, [dialog](QListWidgetItem* item) {
        if (item && item->isSelected())
            dialog->accept();
    });
    QObject::connect(
        dialog, &QDialog::finished, dialog,
        [tabs, screenList, windowList, quality, selectedRow, cb = std::move(onFinished)](int result) {
            if (!cb)
                return;
            const bool isWindow = tabs->currentIndex() == 1;
            auto* active = isWindow ? windowList : screenList;
            const int row = selectedRow(active);
            if (result != QDialog::Accepted || row < 0) {
                cb({false, false, -1, quality->currentIndex()});
                return;
            }
            cb({true, isWindow, row, quality->currentIndex()});
        });
    return dialog;
}

void Window::pickSource(int profile) {
    QList<QPointer<QScreen>> screens;
    QList<PickerScreen> screenEntries;
    for (auto* screen : QGuiApplication::screens()) {
        if (!screen)
            continue;
        screens.append(screen);
        screenEntries.append({screen->name(), screen->size()});
    }
    struct PickedWindow {
        QString title;
        quintptr nativeId = 0;
        screen::picker::WindowIdentity identity;
        QCapturableWindow qtWindow;
    };
    QList<PickedWindow> windows;
    std::function<bool(quintptr)> wasDestroyed;
#ifdef Q_OS_WIN
    auto snapshot = Media::nativeWindows();
    wasDestroyed = std::move(snapshot.wasDestroyed);
    for (const auto& entry : snapshot.windows)
        windows.append({entry.title, entry.id, entry.identity, {}});
#else
    for (const auto& window : QWindowCapture::capturableWindows()) {
        if (!window.isValid())
            continue;
        const QString title = window.description().trimmed();
        const QByteArray utf8 = title.toUtf8();
        if (!screen::picker::isCapturableTitle(
                std::string_view(utf8.constData(), static_cast<std::size_t>(utf8.size()))))
            continue;
        windows.append({title, 0, {}, window});
    }
#endif
    QStringList windowTitles;
    windowTitles.reserve(windows.size());
    for (const auto& window : windows)
        windowTitles.append(window.title);
    if (screens.isEmpty() && windows.isEmpty()) {
        media.selectSource(nullptr, {}, profile);
        return;
    }
    QPointer<Window> self(this);
    auto* dialog = buildSourceDialog(
        this, screenEntries, windowTitles, profile,
        [self, screens, windows, wasDestroyed = std::move(wasDestroyed)](PickerChoice choice) {
            if (!self)
                return;
            if (!choice.accepted || choice.index < 0)
                return self->media.stopVideo(2);
            if (!choice.isWindow) {
                if (choice.index < screens.size() && screens[choice.index])
                    self->media.selectSource(screens[choice.index], {}, choice.quality);
                else
                    self->media.stopVideo(2);
                return;
            }
            if (choice.index >= windows.size())
                return self->media.stopVideo(2);
            const auto& picked = windows[choice.index];
            if (picked.nativeId) {
                if (wasDestroyed && wasDestroyed(picked.nativeId)) {
                    self->media.stopVideo(2);
                    self->notice("Выбранное окно закрыто. Выберите источник снова.");
                    return;
                }
                self->media.selectWindow(picked.nativeId, picked.identity, choice.quality);
            } else {
                self->media.selectSource(nullptr, picked.qtWindow, choice.quality);
            }
        });
    connect(&media, &Media::videoState, dialog, [dialog](int kind, bool active) {
        if (kind == 2 && !active && dialog->isVisible())
            dialog->reject();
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
    auto quality = profilePicker(prefs.value("screen/profile", int(screen::FullHD60)).toInt());
    form.addRow("Показ экрана", quality);
    auto guide = new QLabel("Для игр выберите Full HD. В Windows и Linux ускорение включается автоматически, "
                            "если его поддерживают драйвер и кодек. Наведите курсор на частоту кадров, "
                            "чтобы узнать, какой кодировщик используется.");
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
}
} // namespace ui
