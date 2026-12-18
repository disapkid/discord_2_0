#include "ui/icons.hpp"
#include <QFile>
#include <QSvgRenderer>
#include <QPainter>
#include <QCache>
QIcon icon(QString name, QString color, int size) {
    static QCache<QString, QIcon> cache(240);
    const auto key = name + color + QString::number(size);
    if (auto* value = cache.object(key))
        return *value;
    QFile file(":/icons/" + name + ".svg");
    if (!file.open(QFile::ReadOnly))
        return {};
    QSvgRenderer svg(file.readAll().replace("currentColor", color.toUtf8()));
    QPixmap pixmap(size * 2, size * 2);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    svg.render(&painter);
    painter.end();
    pixmap.setDevicePixelRatio(2);
    QIcon result(pixmap);
    cache.insert(key, new QIcon(result));
    return result;
}
