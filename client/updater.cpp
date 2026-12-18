#include "updater.hpp"
#include "install_update.hpp"
#include "version.hpp"
#include "../vendor/monocypher/monocypher-ed25519.h"
#include <QApplication>
#include <QCheckBox>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QProgressBar>
#include <QPushButton>
#include <utility>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QVBoxLayout>
#include <QVersionNumber>
#include <memory>

namespace {
constexpr auto releases = "https://github.com/disapkid/discord_2_0/releases/";
constexpr auto publicKey = "8ed305b49637884cfe064957e8920e291c0269d84a69fa80765eb6b4c8a87d10";
constexpr int manifestLimit = 16384;
constexpr auto pollInterval = 6 * 60 * 60 * 1000;

QString assetName(const QString& version) {
#if defined(Q_OS_WIN)
    Q_UNUSED(version)
    return "Krug-Windows-Setup.exe";
#elif defined(Q_OS_MACOS)
    Q_UNUSED(version)
    return "Krug-macOS.pkg";
#else
    return "krug-desktop-" + version + "-1-x86_64.pkg.tar.zst";
#endif
}
struct Release {
    QString version;
    QString file;
    qint64 size = 0;
    QByteArray digest;
    bool newerThan(const QString& current) const {
        return !file.isEmpty() && QVersionNumber::fromString(version) > QVersionNumber::fromString(current);
    }
    bool matches(const QString& path) const {
        const QFileInfo info(path);
        QFile input(path);
        QCryptographicHash hash(QCryptographicHash::Sha256);
        return info.isFile() && !info.isSymLink() && info.size() == size && input.open(QIODevice::ReadOnly) &&
               hash.addData(&input) && input.atEnd() && hash.result() == digest;
    }
};
Release parseRelease(const QByteArray& response, const QByteArray& key) {
    if (response.size() > manifestLimit || key.size() != 32)
        return {};
    auto envelope = QJsonDocument::fromJson(response).object();
    auto decode = [&](QString name) {
        return QByteArray::fromBase64(envelope[name].toString().toLatin1(),
                                      QByteArray::AbortOnBase64DecodingErrors);
    };
    const auto signature = decode("signature"), data = decode("payload");
    auto bytes = [](const QByteArray& a) { return reinterpret_cast<const uint8_t*>(a.constData()); };
    if (signature.size() != 64 || data.isEmpty() ||
        crypto_ed25519_check(bytes(signature), bytes(key), bytes(data), data.size()) != 0)
        return {};
    const auto payload = QJsonDocument::fromJson(data).object();
    const auto version = payload["version"].toString();
    const auto number = QVersionNumber::fromString(version);
    if (payload["app"] != "chat.krug.desktop" || number.segmentCount() != 3 || number.toString() != version)
        return {};
    const QString file = assetName(version);
    const auto entry = payload["files"].toObject()[file].toObject();
    const qint64 size = entry["size"].toInteger();
    const QByteArray hex = entry["sha256"].toString().toLatin1();
    const QByteArray digest = QByteArray::fromHex(hex);
    if (size <= 0 || size > 256 * 1024 * 1024 || digest.size() != 32 || hex != digest.toHex())
        return {};
    return {version, file, size, digest};
}
bool trustedHost(const QUrl& url) {
    return url.isValid() && url.scheme() == "https" && url.port(443) == 443 && url.userInfo().isEmpty() &&
           (url.host() == "github.com" || url.host() == "release-assets.githubusercontent.com" ||
            url.host() == "objects.githubusercontent.com");
}
QString updateDir() {
    const QString base = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (base.isEmpty() || !QDir::isAbsolutePath(base))
        return {};
    const auto path = QDir(base).absoluteFilePath("updates");
    if (QFileInfo(path).isSymLink() || !QDir().mkpath(path))
        return {};
#ifdef Q_OS_UNIX
    if (!QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner))
        return {};
#endif
    return path;
}
} // namespace

struct Updater::State : QObject {
    QWidget* window;
    std::function<bool()> inCall;
    QNetworkAccessManager network; // Deliberately isolated from authentication and chat cookies.
    QNetworkReply* active = nullptr;
    QTimer poll, idle;
    QDialog panel;
    QProgressBar* progress;
    QLabel* status;
    QCheckBox* automatic;
    QPushButton* primary;
    Release release;
    QByteArray manifest;
    QString path;
    std::unique_ptr<QSaveFile> target;
    qint64 received = 0;
    bool ready = false, notify = false, deferred = false, installing = false;

    State(Updater* owner, QWidget* parent, std::function<bool()> busy)
        : QObject(owner), window(parent), inCall(std::move(busy)), panel(parent) {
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
        auto hint = new QLabel(
            "Источник — GitHub. Установка только с вашего согласия. Во время звонка обновление на паузе.");
        hint->setStyleSheet("color:#b4b4c2;font-size:12px");
        hint->setWordWrap(true);
        layout->addWidget(hint);
        auto row = new QHBoxLayout;
        auto later = new QPushButton("Позже");
        later->setObjectName("link");
        row->addStretch();
        row->addWidget(later);
        primary = new QPushButton("Проверить");
        primary->setAutoDefault(false);
        primary->setMinimumHeight(36);
        primary->setStyleSheet(
            "QPushButton{background:#b49aff;color:#15121f;font-weight:600;border:0;border-radius:8px;padding:"
            "6px 14px} QPushButton:disabled{background:#474451;color:#ccc}");
        row->addWidget(primary);
        layout->addLayout(row);
        connect(later, &QPushButton::clicked, &panel, &QDialog::reject);
        connect(primary, &QPushButton::clicked, this, [this] {
            if (ready)
                install();
            else
                check();
        });
        connect(automatic, &QCheckBox::toggled, this, [this](bool on) {
            QSettings().setValue("autoUpdate", on);
            if (on && !active && !ready)
                check();
            if (!on) {
                deferred = notify = false;
                if (active)
                    stop("Фоновая загрузка выключена.");
            }
        });
        connect(&poll, &QTimer::timeout, this, [this] {
            if (automatic->isChecked() && !ready && !active)
                check();
        });
        poll.start(pollInterval);
        QTimer::singleShot(12000, this, [this] {
            if (automatic->isChecked() && !ready && !active && status->text().isEmpty())
                check();
        });
        connect(&idle, &QTimer::timeout, this, [this] {
            if (installing)
                return;
            if (inCall()) {
                if (active) {
                    stop("Продолжим после звонка.");
                    deferred = true;
                }
                return;
            }
            if (deferred && !active)
                check();
            if (notify && ready && window->isActiveWindow() && !QApplication::activeModalWidget() &&
                !QApplication::activePopupWidget())
                show();
        });
        idle.start(1500);
    }
    ~State() override {
        if (active)
            active->disconnect(this);
    }
    void show() {
        notify = false;
        panel.show();
        panel.raise();
        panel.activateWindow();
        if (!active && !ready)
            check();
    }
    void stop(QString message) {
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
        primary->setText("Проверить");
        primary->setEnabled(true);
    }
    void check() {
        if (active || installing || ready)
            return;
        deferred = inCall();
        if (deferred) {
            status->setText("Проверим после звонка.");
            return;
        }
        status->setText("Проверяем обновления…");
        primary->setEnabled(false);
        manifest.clear();
        get(QUrl(QString(releases) + "latest/download/krug-update.json"));
    }
    void get(const QUrl& url) {
        QNetworkRequest req(url);
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::UserVerifiedRedirectPolicy);
        req.setMaximumRedirectsAllowed(5);
        req.setTransferTimeout(30000);
        req.setRawHeader("Accept-Encoding", "identity");
        req.setRawHeader("User-Agent", "Doscord-Updater");
        active = network.get(req);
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
    bool read() {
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
    void found() {
        release = parseRelease(manifest, QByteArray::fromHex(publicKey));
        if (release.file.isEmpty())
            return stop("Не удалось подтвердить подпись или версию обновления.");
        if (!release.newerThan(krugVersion))
            return stop("Установлена актуальная версия.");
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
    void downloaded() {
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
    void install() {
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
};

Updater::Updater(QWidget* parent, std::function<bool()> busy)
    : QObject(parent), state(new State(this, parent, std::move(busy))) {}
void Updater::showSettings() {
    state->show();
}
