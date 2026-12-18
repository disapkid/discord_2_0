#pragma once
#include <QJsonArray>
#include <QJsonObject>
namespace screen {
struct Audience {
    bool hd, confirmed, newViewer, vp8, watching, h264;
    bool firstViewer;
};
Audience negotiate(const QJsonArray& users, const QJsonArray& old, const QJsonObject& self, int room,
                   bool screenWatch);
} // namespace screen
