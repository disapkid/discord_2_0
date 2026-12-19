#include "ui/detail/window.hpp"
#include "ui/icons.hpp"
#include "app/version.hpp"
#include <QtEndian>
namespace ui {
void Window::chooseBan() {
    if (!online || !admin())
        return;
    if (!channelManagement)
        return notice("Для блокировки участников обновите сервер.");
    auto dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName("banPicker");
    dialog->setWindowTitle("Керсер · Модерация");
    dialog->setFixedWidth(410);
    dialog->setStyleSheet(R"(
            #banPicker {background:#202127;}
            #banPicker QListWidget {background:#18191f; border:1px solid #363640; border-radius:9px; padding:4px;}
            #banPicker QListWidget::item {padding:6px; border-radius:6px;}
            #banPicker QListWidget::item:hover {background:#2c2d37;}
            #banPicker QListWidget::item:selected {background:#403856; color:white;}
            #banConfirm {background:#b43451; color:white; border:0; border-radius:8px; padding:0 16px; font-weight:600;}
            #banConfirm:disabled {background:#42343f; color:#aa939c;}
            #banConfirm:hover:enabled {background:#c73b5a;}
        )");
    auto layout = col(dialog, 20, 20, 12);
    auto heading = box();
    auto title = row(heading, 0, 0, 8);
    auto mark = label("");
    mark->setPixmap(icon("shield", accent, 22).pixmap(22, 22));
    title->addWidget(mark);
    title->addWidget(label("Керсер", 16, accent, 700), 1);
    layout->addWidget(heading);
    layout->addWidget(label("Кого заблокировать?", 21, "#ffffff", 700));
    layout->addWidget(label("Выберите участника сервера", 13, weak));
    auto list = new QListWidget;
    list->setIconSize(QSize(30, 30));
    for (auto v : users) {
        const auto u = v.toObject();
        const auto id = u["id"].toInt();
        if (!canBan(id) || u["banned"].toBool())
            continue;
        auto item =
            new QListWidgetItem(QIcon(avatar(u, 30)), u["name"].toString() + "  ·  " + roleName(u), list);
        item->setData(Qt::UserRole, id);
        item->setSizeHint(QSize(300, 47));
    }
    list->setFixedHeight(12 + 47 * std::clamp(list->count(), 1, 6));
    layout->addWidget(list);
    if (!list->count()) {
        list->hide();
        layout->addWidget(label("Нет доступных участников", 14, weak));
    }
    auto bottom = box();
    auto buttons = row(bottom, 0, 0, 16);
    auto cancel = action("Отмена", "link");
    auto next = action("Продолжить", "banConfirm");
    next->setEnabled(false);
    next->setAutoDefault(false);
    cancel->setDefault(true);
    buttons->addStretch();
    buttons->addWidget(cancel);
    buttons->addWidget(next);
    layout->addWidget(bottom);
    connect(list, &QListWidget::itemSelectionChanged, dialog,
            [list, next] { next->setEnabled(!list->selectedItems().isEmpty()); });
    connect(cancel, &QPushButton::clicked, dialog, &QDialog::reject);
    connect(&net, &Transport::signedOut, dialog, &QDialog::reject);
    connect(&net, &Transport::disconnected, dialog, &QDialog::reject);
    connect(next, &QPushButton::clicked, dialog, [this, dialog, list] {
        if (list->selectedItems().isEmpty())
            return;
        const int id = list->selectedItems().first()->data(Qt::UserRole).toInt();
        dialog->accept();
        if (online && canBan(id) && !user(id)["banned"].toBool())
            changeBan(id, true);
        else
            notice("Участник больше недоступен для блокировки.");
    });
    dialog->open();
}

bool Window::confirmRemoval(QString title, QString text, QString verb) {
    QMessageBox dialog(this);
    dialog.setWindowTitle(title);
    dialog.setTextFormat(Qt::PlainText);
    dialog.setText(text);
    auto cancel = dialog.addButton("Отмена", QMessageBox::RejectRole);
    auto accept = dialog.addButton(verb, QMessageBox::DestructiveRole);
    dialog.setDefaultButton(cancel);
    dialog.setEscapeButton(cancel);
    const auto origin = net.origin();
    const int account = me;
    dialog.exec();
    return dialog.clickedButton() == accept && online && me == account && net.origin() == origin;
}

bool Window::canBan(int id) const {
    const auto other = user(id);
    return channelManagement && id != me && !other.isEmpty() &&
           (user(me)["role"] == "owner" || (user(me)["role"] == "admin" && other["role"] == "member"));
}

void Window::changeBan(int id, bool ban) {
    const auto other = user(id);
    if (!canBan(id) || other["banned"].toBool() == ban)
        return;
    if (ban && !confirmRemoval("Заблокировать участника?",
                               QString("«%1» потеряет доступ к серверу. Вы сможете снять блокировку "
                                       "в списке участников.")
                                   .arg(other["name"].toString()),
                               "Заблокировать"))
        return;
    if (canBan(id) && user(id)["banned"].toBool() != ban &&
        !net.send({{"type", "ban"}, {"id", id}, {"banned", ban}}))
        notice("Нет связи с сервером. Повторите после подключения.");
}

void Window::profileMenu(int id, QPoint pos) {
    const auto other = user(id);
    if (other.isEmpty())
        return;
    const bool banned = other["banned"].toBool();
    const bool promote = other["role"] != "admin";
    const auto origin = net.origin();
    const int account = me;
    const int initialVolume = media.peerVolume(id);
    QMenu menu(this);
    menu.addAction(roleName(other))->setEnabled(false);
    QAction *dm = nullptr, *role = nullptr, *block = nullptr;
    if (id != me && !banned) {
        menu.addSeparator();
        auto* volumeAction = new QWidgetAction(&menu);
        auto* volumeBox = box();
        auto* volumeCol = col(volumeBox, 12, 6, 6);
        auto* header = box();
        auto* headerRow = row(header, 0, 0, 8);
        headerRow->addWidget(label("Громкость участника", 12, "#d4d5e0", 600), 1);
        auto* percent = label(QString("%1%").arg(initialVolume), 12, accent, 650);
        percent->setObjectName("peerVolumeValue");
        headerRow->addWidget(percent);
        volumeCol->addWidget(header);
        auto* sliderRowBox = box();
        auto* sliderRow = row(sliderRowBox, 0, 0, 8);
        auto* muteBtn = tool(initialVolume ? "volume-2" : "headphone-off",
                             initialVolume ? "Заглушить участника" : "Вернуть громкость",
                             initialVolume ? weak : red, 24, 15);
        muteBtn->setObjectName("peerVolumeMute");
        auto* slider = new QSlider(Qt::Horizontal);
        slider->setObjectName("peerVolume");
        slider->setRange(0, 200);
        slider->setSingleStep(5);
        slider->setPageStep(10);
        slider->setMinimumWidth(164);
        slider->setValue(initialVolume);
        slider->setAccessibleName("Громкость участника · " + other["name"].toString());
        sliderRow->addWidget(muteBtn);
        sliderRow->addWidget(slider, 1);
        volumeCol->addWidget(sliderRowBox);
        volumeAction->setDefaultWidget(volumeBox);
        menu.addAction(volumeAction);

        auto lastNonZero = std::make_shared<int>(initialVolume > 0 ? initialVolume : 100);
        auto updateControls = [percent, muteBtn](int value) {
            percent->setText(QString("%1%").arg(value));
            muteBtn->setIcon(icon(value ? "volume-2" : "headphone-off", value ? weak : red, 15));
            muteBtn->setToolTip(value ? "Заглушить участника" : "Вернуть громкость");
        };
        connect(slider, &QSlider::valueChanged, &menu,
                [this, id, origin, account, updateControls, lastNonZero](int value) {
                    if (!online || me != account || net.origin() != origin)
                        return;
                    if (value > 0)
                        *lastNonZero = value;
                    setPeerVolume(id, value);
                    updateControls(value);
                });
        connect(muteBtn, &QToolButton::clicked, &menu,
                [slider, lastNonZero] { slider->setValue(slider->value() ? 0 : *lastNonZero); });

        menu.addSeparator();
        dm = menu.addAction(icon("message-circle"), "Написать лично");
        if (user(me)["role"] == "owner") {
            menu.addSeparator();
            role = menu.addAction(icon("shield"),
                                  promote ? "Назначить администратором" : "Снять роль администратора");
        }
    }
    if (canBan(id)) {
        menu.addSeparator();
        block = menu.addAction(icon(banned ? "shield-check" : "lock", banned ? green : red),
                               banned ? "Разблокировать" : "Заблокировать на сервере");
    }
    auto picked = menu.exec(pos);
    if (online && me == account && net.origin() == origin && media.peerVolume(id) != initialVolume)
        drawChannels();
    if (!picked || !online || me != account || net.origin() != origin || user(id).isEmpty())
        return;
    if (picked == block)
        changeBan(id, !banned);
    else if (picked == dm && !user(id)["banned"].toBool())
        net.send({{"type", "dm"}, {"id", id}});
    else if (picked == role && user(me)["role"] == "owner" && !user(id)["banned"].toBool() &&
             user(id)["role"] == other["role"])
        net.send({{"type", "role"}, {"id", id}, {"role", promote ? "admin" : "member"}});
}

void Window::drawMembers() {
    clear(memberList);
    Array present, absent, blocked;
    for (auto v : users) {
        const auto u = v.toObject();
        if (u["banned"].toBool()) {
            if (admin())
                blocked.append(u);
        } else {
            (u["online"].toBool() ? present : absent).append(u);
        }
    }
    memberCount->setText(QString("В сети  %1 из %2").arg(present.size()).arg(present.size() + absent.size()));
    for (auto group : {&present, &absent, &blocked}) {
        if (group->isEmpty())
            continue;
        const bool active = group == &present, banned = group == &blocked;
        if (!active) {
            memberList->addSpacing(13);
            memberList->addWidget(label(banned ? "   ЗАБЛОКИРОВАНЫ" : "   НЕ В СЕТИ", 11, weak, 600));
        }
        for (auto v : *group) {
            auto u = v.toObject();
            int id = u["id"].toInt();
            auto b = new QPushButton;
            b->setObjectName("person");
            b->setFixedHeight(51);
            b->setCursor(Qt::PointingHandCursor);
            auto l = row(b, 7, 3, 8);
            l->addWidget(face(u, 35));
            auto text = box();
            auto stack = col(text, 0, 0, 2);
            auto name = label("", 14, active ? "#f2f1f8" : "#9395a5", 550);
            truncate(name, u["name"].toString(), 117);
            stack->addWidget(name);
            auto what = banned                 ? "Заблокирован"
                        : u["screen"].toBool() ? "Показывает экран"
                        : u["voice"].toBool()  ? "В разговоре"
                                               : roleName(u);
            stack->addWidget(label(what, 11, banned ? red : u["voice"].toBool() ? green : weak));
            l->addWidget(text, 1);
            if (u["role"] != "member") {
                auto badge = label("");
                const bool owner = u["role"] == "owner";
                badge->setPixmap(
                    icon(owner ? "crown" : "shield", owner ? "#eac880" : accent, 15).pixmap(15, 15));
                l->addWidget(badge);
            }
            for (auto child : b->findChildren<QWidget*>())
                child->setAttribute(Qt::WA_TransparentForMouseEvents);
            b->setAccessibleName(u["name"].toString());
            b->setToolTip(banned     ? "Открыть меню участника"
                          : id == me ? "Ваш профиль"
                                     : "Написать лично · Правая кнопка для меню");
            connect(b, &QPushButton::clicked, this, [this, b, id] {
                if (id == me || user(id)["banned"].toBool())
                    profileMenu(id, b->mapToGlobal(QPoint(0, 35)));
                else
                    net.send({{"type", "dm"}, {"id", id}});
            });
            b->setContextMenuPolicy(Qt::CustomContextMenu);
            connect(b, &QWidget::customContextMenuRequested, this,
                    [this, b, id](QPoint p) { profileMenu(id, b->mapToGlobal(p)); });
            memberList->addWidget(b);
        }
    }
    memberList->addStretch();
}

} // namespace ui
