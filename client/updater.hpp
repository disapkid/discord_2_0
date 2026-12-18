#pragma once
#include <QObject>
#include <functional>
class QWidget;

class Updater : public QObject {
  public:
    Updater(QWidget* parent, std::function<bool()> inCall);
    void showSettings();

  private:
    friend struct UpdateTest;
    struct State;
    State* state;
};
