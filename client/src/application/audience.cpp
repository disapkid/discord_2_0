#include "application/audience.hpp"

namespace screen {
Audience negotiate(const QJsonArray& users, const QJsonArray& old, const QJsonObject& self, int room,
                   bool screenWatch) {
    const int me = self["id"].toInt();
    auto lookup = [&](int id) {
        for (const auto& value : old)
            if (value.toObject()["id"].toInt() == id)
                return value.toObject();
        return QJsonObject{};
    };
    bool hd = self["room"].toInt() == room && self["screenHD"].toBool();
    bool vp8 = self["screenVP8"].toBool();
    bool h264 = self["screenH264"].toBool();
    bool newViewer = false;
    const auto viewers = self["screenViewers"].toArray();
    const auto before = lookup(me)["screenViewers"].toArray();
    for (const auto& item : users) {
        const auto peer = item.toObject();
        if (peer["room"].toInt() != room || peer["id"].toInt() == me)
            continue;
        if (screenWatch && !viewers.contains(peer["id"]))
            continue;
        hd = hd && peer["screenHD"].toBool();
        vp8 = vp8 && peer["screenVP8"].toBool();
        h264 = h264 && peer["screenH264"].toBool();
        if (screenWatch ? !before.contains(peer["id"]) : lookup(peer["id"].toInt())["room"].toInt() != room)
            newViewer = true;
    }
    const bool confirmed = self["room"].toInt() == room && self["screen"].toBool();
    return {hd,
            confirmed,
            newViewer,
            vp8,
            !screenWatch || !viewers.isEmpty(),
            h264,
            newViewer && before.isEmpty()};
}
} // namespace screen
