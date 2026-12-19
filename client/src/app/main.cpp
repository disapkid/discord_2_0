#include "ui/window.hpp"
#include "app/version.hpp"
#include <QApplication>
#include <QWidget>
#include <QIcon>
#include <QStyleFactory>
#include <memory>

int main(int argc, char** argv) {
#ifdef Q_OS_LINUX
    if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORM") && !qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY"))
        qputenv("QT_QPA_PLATFORM", "wayland;xcb");
    // Qt can contact the desktop portal during QApplication construction.
    QGuiApplication::setDesktopFileName("chat.krug.Krug");
#endif
    QApplication app(argc, argv);
    app.setOrganizationName("Krug");
    app.setApplicationName("Krug");
    app.setApplicationVersion(krugVersion);
    app.setApplicationDisplayName("Доскорд");
    app.setStyle(QStyleFactory::create("Fusion"));
    app.setWindowIcon(QIcon(":/logo.svg"));
    auto font = app.font();
    font.setPixelSize(14);
    app.setFont(font);
    std::unique_ptr<QWidget> window(createWindow());
    window->show();
    return app.exec();
}
