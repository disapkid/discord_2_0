#pragma once
#include <QObject>
#include <functional>
class QWidget;
class QNetworkAccessManager;

class Updater : public QObject {
  public:
    Updater(QWidget* parent, std::function<bool()> inCall, QNetworkAccessManager* client = nullptr);
    void showSettings();

  private:
    friend struct UpdateTest;
    struct State;
    State* state;
};
