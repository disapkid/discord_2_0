#include <gtest/gtest.h>
#include <QCoreApplication>
#include <QSettings>
#include <QTemporaryDir>
#include <QUrl>
#ifdef QT_WIDGETS_LIB
#include <QApplication>
#include <QFont>
#include <QStyleFactory>
#endif

int main(int argc, char** argv) {
    testing::InitGoogleTest(&argc, argv);
#ifdef QT_WIDGETS_LIB
    QApplication app(argc, argv);
    app.setApplicationDisplayName("Доскорд");
    app.setStyle(QStyleFactory::create("Fusion"));
    auto font = app.font();
    font.setPixelSize(14);
    app.setFont(font);
#else
    QCoreApplication app(argc, argv);
#endif
    app.setOrganizationName("KrugTest");
    app.setOrganizationDomain("krug-test.invalid");
    app.setApplicationName("DoscordTest");
    QTemporaryDir tmp;
    if (!tmp.isValid())
        return 2;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, tmp.path());
    QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, tmp.path());
#ifdef KRUG_LOOPBACK_TEST
    if (argc != 3 || QUrl(app.arguments()[1]).host() != "127.0.0.1")
        return 2;
#ifdef QT_WIDGETS_LIB
    QSettings().setValue("notices", false);
    QSettings().setValue("devices/eventSounds", false);
    QSettings().setValue("autoUpdate", false);
#endif
#endif
    return RUN_ALL_TESTS();
}
