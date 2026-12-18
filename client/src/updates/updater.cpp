#include "updates/detail/state.hpp"
#include "updates/install_update.hpp"
#include "app/version.hpp"
#include <QApplication>
#include <QDesktopServices>
#include <QDir>
#include <QMessageBox>
#include <QSettings>
#include <QVBoxLayout>
#include <utility>
using namespace updates;

Updater::State::State(Updater* owner, QWidget* parent, std::function<bool()> busy,
                      QNetworkAccessManager* client)
    : QObject(owner), window(parent), inCall(std::move(busy)),
      network(client ? client : new QNetworkAccessManager(this)), panel(parent) {
    panel.setWindowTitle("Обновления Доскорда");
    panel.setObjectName("updates");
    panel.setWindowModality(Qt::WindowModal);
    panel.setMinimumWidth(420);
    panel.setMaximumWidth(470);
    auto layout = new QVBoxLayout(&panel);
    layout->setContentsMargins(26, 24, 26, 22);
    layout->setSpacing(15);
    auto heading = new QLabel(QString("Доскорд  ·  %1").arg(krugVersion));
    heading->setStyleSheet("font-size:21px;font-weight:700;color:#fbfbff");
    layout->addWidget(heading);
    status = new QLabel;
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    status->setMinimumHeight(44);
    layout->addWidget(status);
    progress = new QProgressBar;
    progress->setRange(0, 100);
    progress->setStyleSheet("QProgressBar {background:#15161c;border:0;border-radius:4px} "
                            "QProgressBar::chunk{background:#a28bff;border-radius:4px}");
    progress->setTextVisible(false);
    progress->setFixedHeight(7);
    progress->hide();
    layout->addWidget(progress);
    automatic = new QCheckBox("Проверять и скачивать в фоне");
    automatic->setChecked(QSettings().value("autoUpdate", true).toBool());
    layout->addWidget(automatic);
    auto hint = new QLabel("Источник — GitHub. Установка только с вашего согласия. В звонке можно проверить "
                           "версию. Загрузка и установка — после звонка.");
    hint->setStyleSheet("color:#b4b4c2;font-size:12px");
    hint->setWordWrap(true);
    layout->addWidget(hint);
    auto row = new QHBoxLayout;
    auto later = new QPushButton("Позже");
    later->setObjectName("link");
    row->addStretch();
    row->addWidget(later);
    primary = new QPushButton("Проверить обновления");
    primary->setObjectName("checkUpdates");
    primary->setCursor(Qt::PointingHandCursor);
    primary->setDefault(true);
    primary->setAutoDefault(false);
    primary->setMinimumHeight(36);
    primary->setStyleSheet(
        "QPushButton{background:#b49aff;color:#15121f;font-weight:600;border:0;border-radius:8px;padding:"
        "6px 14px} QPushButton:disabled{background:#474451;color:#ccc}");
    row->addWidget(primary);
    layout->addLayout(row);
    connect(later, &QPushButton::clicked, &panel, &QDialog::reject);
    connect(primary, &QPushButton::clicked, this, [this] {
        if (active)
            stop("Проверка или загрузка отменена.");
        else if (ready)
            install();
        else
            check(true);
    });
    connect(automatic, &QCheckBox::toggled, this, [this](bool on) {
        QSettings().setValue("autoUpdate", on);
        if (on && !active && !ready)
            check();
        if (!on) {
            deferred = notify = false;
            if (active && !manual)
                stop("Фоновая загрузка выключена.");
        }
    });
    connect(&poll, &QTimer::timeout, this, [this] {
        if (automatic->isChecked() && !ready && !active && !panel.isVisible())
            check();
    });
    poll.start(pollInterval);
    QTimer::singleShot(12000, this, [this] {
        if (automatic->isChecked() && !ready && !active && !panel.isVisible() && !checked)
            check();
    });
    connect(&idle, &QTimer::timeout, this, [this] {
        if (installing)
            return;
        if (inCall()) {
            if (active && (target || !manual)) {
                stop("Продолжим после звонка.");
                deferred = true;
            }
            return;
        }
        if (deferred && !active)
            check(manual);
        if (notify && ready && window->isActiveWindow() && !QApplication::activeModalWidget() &&
            !QApplication::activePopupWidget())
            show();
    });
    idle.start(1500);
}

Updater::State::~State() {
    if (active)
        active->disconnect(this);
}

void Updater::State::show() {
    notify = false;
    panel.show();
    panel.raise();
    panel.activateWindow();
    if (!active && !ready && status->text().isEmpty())
        status->setText(QString("Установлен Доскорд %1.").arg(krugVersion));
}

void Updater::State::stop(QString message) {
    if (active) {
        auto* old = std::exchange(active, nullptr);
        old->disconnect(this);
        old->abort();
        old->deleteLater();
    }
    target.reset();
    manifest.clear();
    deferred = notify = ready = false;
    progress->hide();
    status->setText(message);
    primary->setText("Проверить обновления");
    primary->setEnabled(true);
}

void Updater::State::check(bool byUser) {
    if (active || installing || ready)
        return;
    checked = true;
    manual = byUser;
    deferred = !byUser && inCall();
    if (deferred) {
        status->setText("Проверим после звонка.");
        return;
    }
    status->setText("Проверяем обновления…");
    primary->setText("Отменить");
    primary->setEnabled(true);
    manifest.clear();
    get(QUrl(QString(releases) + "latest/download/krug-update.json"));
}

void Updater::State::get(const QUrl& url) {
    QNetworkRequest req(url);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
    req.setMaximumRedirectsAllowed(5);
    req.setTransferTimeout(30000);
    req.setRawHeader("Accept-Encoding", "identity");
    req.setRawHeader("User-Agent", "Doscord-Updater");
    active = network->get(req);
    active->setReadBufferSize(128 * 1024);
    connect(active, &QNetworkReply::redirected, this, [this](const QUrl& redirect) {
        if (trustedHost(redirect))
            active->redirectAllowed();
        else
            stop("Адрес загрузки отклонён.");
    });
    connect(active, &QIODevice::readyRead, this, [this] { read(); });
    connect(active, &QNetworkReply::finished, this, [this] {
        if (active->error() != QNetworkReply::NoError ||
            active->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200 ||
            !trustedHost(active->url()))
            return stop("Не удалось получить обновление с GitHub. Проверьте подключение и повторите.");
        if (!read())
            return;
        std::exchange(active, nullptr)->deleteLater();
        if (!target)
            return found();
        if (received != release.size || !target->commit())
            return stop("Файл не прошёл проверку SHA-256. Установка отменена.");
        target.reset();
        downloaded();
    });
}

bool Updater::State::read() {
    const auto block = active->readAll();
    if (active->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200)
        return true;
    if (target) {
        received += block.size();
        if (received <= release.size && target->write(block) == block.size()) {
            progress->setValue(int(received * 100 / release.size));
            return true;
        }
    } else if (manifest.size() + block.size() <= manifestLimit) {
        manifest += block;
        return true;
    }
    stop("Ошибка размера обновления или записи на диск.");
    return false;
}

void Updater::State::found() {
    release = parseRelease(manifest, QByteArray::fromHex(publicKey));
    if (release.file.isEmpty())
        return stop("Не удалось подтвердить подпись или версию обновления.");
    if (!release.newerThan(krugVersion))
        return stop("Установлена актуальная версия.");
    if (inCall()) {
        stop("Доступен Доскорд " + release.version + ". Скачаем после звонка.");
        deferred = true;
        return;
    }
    const auto dir = updateDir();
    if (dir.isEmpty())
        return stop("Не удалось подготовить папку обновления.");
    path = QDir(dir).filePath(release.file);
    if (release.matches(path))
        return downloaded();
    if (QFileInfo(path).isSymLink())
        return stop("Недопустимый путь к установщику.");
    target = std::make_unique<QSaveFile>(path);
    if (!target->open(QIODevice::WriteOnly))
        return stop("Нет доступа к папке обновления.");
#ifdef Q_OS_UNIX
    if (!target->setPermissions(QFile::ReadOwner | QFile::WriteOwner))
        return stop("Ошибка прав на файл.");
#endif
    received = 0;
    status->setText("Скачиваем Доскорд " + release.version + "…");
    progress->setValue(0);
    progress->show();
    get(QUrl(QString(releases) + "download/v" + release.version + "/" + release.file));
}

void Updater::State::downloaded() {
    if (!release.matches(path))
        return stop("Файл не прошёл проверку SHA-256. Установка отменена.");
    ready = true;
    notify = !panel.isVisible() && automatic->isChecked();
    progress->hide();
    status->setText("Доскорд " + release.version +
                    " готов к установке. Подпись и файл проверены. Приложение закроется. Если вы "
                    "запустили переносимую версию, установится обычная копия.");
    primary->setText("Установить");
    primary->setEnabled(true);
    panel.adjustSize();
}

void Updater::State::install() {
    if (installing || !ready || !release.newerThan(krugVersion))
        return;
    if (inCall()) {
        status->setText("Обновление готово. Завершите звонок перед установкой.");
        return;
    }
    if (!release.matches(path))
        return stop("Файл изменился. Повторите проверку.");
    installing = true;
    primary->setEnabled(false);
    if (launchKrugInstaller(path)) {
        qApp->quit();
        return;
    }
    installing = false;
    primary->setEnabled(true);
    status->setText("Установка отменена или недоступна. Можно повторить или открыть файл вручную.");
    QMessageBox info(&panel);
    info.setTextFormat(Qt::PlainText);
    info.setText("Проверенный установщик сохранён в папке обновлений.");
    info.setInformativeText(QDir::toNativeSeparators(path));
    auto reveal = info.addButton("Открыть папку", QMessageBox::ActionRole);
    info.addButton("Закрыть", QMessageBox::RejectRole);
    info.exec();
    if (info.clickedButton() == reveal)
        QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
}

Updater::Updater(QWidget* parent, std::function<bool()> busy, QNetworkAccessManager* client)
    : QObject(parent), state(new State(this, parent, std::move(busy), client)) {}
void Updater::showSettings() {
    state->show();
}
