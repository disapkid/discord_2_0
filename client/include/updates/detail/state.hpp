#pragma once
#include "updates/updater.hpp"
#include "updates/release.hpp"
#include <QCheckBox>
#include <QDialog>
#include <QLabel>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QProgressBar>
#include <QPushButton>
#include <QSaveFile>
#include <QTimer>
#include <memory>
struct Updater::State : QObject {
    QWidget* window;
    std::function<bool()> inCall;
    QNetworkAccessManager* network; // Deliberately isolated from authentication and chat cookies.
    QNetworkReply* active = nullptr;
    QTimer poll, idle;
    QDialog panel;
    QProgressBar* progress;
    QLabel* status;
    QCheckBox* automatic;
    QPushButton* primary;
    updates::Release release;
    QByteArray manifest;
    QString path;
    std::unique_ptr<QSaveFile> target;
    qint64 received = 0;
    bool checked = false, ready = false, notify = false, deferred = false, installing = false, manual = false;

    State(Updater* owner, QWidget* parent, std::function<bool()> busy, QNetworkAccessManager* client);
    ~State() override;
    void show();
    void stop(QString message);
    void check(bool byUser = false);
    void get(const QUrl& url);
    bool read();
    void found();
    void downloaded();
    void install();
};
