#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QWidget>

class MessagePane : public QWidget {
    Q_OBJECT
  public:
    explicit MessagePane(QWidget* parent = nullptr);

    void setUsers(int me, QJsonArray users);
    void openChannel(QJsonObject channel);
    void handle(QJsonObject event);
    void search();
    void pins();
    void uploaded(QString nonce, bool ok);

  signals:
    void request(QJsonObject obj);
    void banRequested();
    void download(QString id, QString path);
    void upload(int channel, QString path, QString body, QString nonce, int reply);
    void messageSent(int channel);
    void notice(QString text);

  private:
    class State;
    State* d;
};
