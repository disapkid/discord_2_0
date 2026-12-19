#include "network/rtc_session.hpp"
#include "network/livekit_room.hpp"
#include "network/transport.hpp"
#include <QUuid>
#include <QUrl>
#include <utility>

RtcSession::RtcSession(Transport& transport) : net(transport) {
    // Do not keep publishing indefinitely if only the signaling connection breaks.
    refresh.setInterval(4000);
    expires.setSingleShot(true);
    connect(&refresh, &QTimer::timeout, this, [this] {
        if (fallback)
            net.send({{"type", "rtcFallback"}, {"rtcId", request}});
        else
            net.send({{"type", "rtcRefresh"}});
    });
    connect(&expires, &QTimer::timeout, this, [this] {
        confirmed = false;
        stop();
        if (room)
            refresh.start();
    });
}
RtcSession::~RtcSession() = default;

void RtcSession::stop() {
    call = {};
    publish = {};
    watch = {};
    refresh.stop();
    expires.stop();
    if (std::exchange(active, false))
        emit net.rtcChanged(false);
}

void RtcSession::clear() {
    self = room = watching = 0;
    enabled = confirmed = fallback = false;
    request.clear();
    stop();
}

void RtcSession::outgoing(QJsonObject& command) {
    if (!enabled)
        return;
    if (command["type"] == "watch") {
        const auto id = command["id"].toInt();
        if (watching != id)
            watch = {};
        watching = id;
        return;
    }
    if (command["type"] != "voice")
        return;
    const auto next = command["active"].toBool() ? command["room"].toInt(-1) : 0;
    if (room != next) {
        room = next;
        watching = 0;
        confirmed = fallback = false;
        stop();
    }
    if (active && !request.isEmpty())
        command["rtcUpdate"] = request;
    request = QUuid::createUuid().toString(QUuid::WithoutBraces);
    command["rtcId"] = request;
    command["rtc"] = command["rtc"].toBool() && !fallback;
    // RTC decoding and recovery are independent of the legacy FFmpeg decoder.
    command["rtcH264"] = true;
    command["rtcH264Send"] = command.value("screen").toBool() && bool(screenEncoder);
    confirmed = false;
}

void RtcSession::incoming(QJsonObject& event) {
    if (event["type"] == "hello") {
        enabled = event["rtc"].toBool();
        self = event["me"].toInt();
        return;
    }
    if (event["type"] != "users")
        return;
    const auto grants = event.take("rtc").toObject();
    if (!enabled || !room || event.take("rtcId").toString() != request)
        return;
    if (event.take("rtcRoom").toInt() != room) {
        confirmed = false;
        return stop();
    }
    confirmed = true;
    if (grants.isEmpty())
        return stop();
    if (grants["room"].toInt() != room) {
        confirmed = false;
        return stop();
    }
    expires.start(12000);
    if (!refresh.isActive())
        refresh.start();
    if (fallback)
        return;
    if (!std::exchange(active, true))
        emit net.rtcChanged(true);
    const auto url = grants["url"].toString();
    // The deployment shares Caddy's host. Plaintext is only useful on loopback in tests.
    QUrl expected(net.origin());
    expected.setScheme(expected.scheme() == "https" ? "wss" : "ws");
    const QUrl target(url, QUrl::StrictMode);
    if (!target.isValid() || target.host() != expected.host() || target.scheme() != expected.scheme() ||
        !target.userInfo().isEmpty() || target.hasQuery() || target.hasFragment() ||
        (!target.path().isEmpty() && target.path() != "/") || grants["call"].toObject().isEmpty())
        return failed();
    authorize(call, url, grants["call"].toObject(), 0);
    authorize(publish, url, grants["publish"].toObject(), self);
    const auto receive = grants["watch"].toObject();
    authorize(watch, url, watching && receive["host"].toInt() == watching ? receive : QJsonObject{},
              watching);
}

void RtcSession::authorize(Route& route, const QString& url, const QJsonObject& grant, int owner) {
    const auto name = grant["name"].toString();
    if (name == route.name && route.sources == grant["sources"])
        return;
    route = {};
    if (name.isEmpty())
        return;
    route.name = name;
    route.sources = grant["sources"];
    const bool h264 = owner && grant["h264"].toBool();
    auto encoder = h264 && owner == self && screenEncoder ? screenEncoder() : rtc::ScreenEncoder{};
    route.client = std::make_unique<LiveKitRoom>(url, grant["token"].toString(), owner, std::move(encoder));
    auto* client = route.client.get();
    // Queue failure handling on the room itself so replacing a grant cancels stale retries.
    connect(
        client, &LiveKitRoom::failed, client,
        [this, client] {
            // SFU deletion may arrive before the replacement grant on /ws. A new grant
            // destroys this room and cancels its timer.
            net.send({{"type", "rtcRefresh"}});
            QTimer::singleShot(1000, client, [this] { failed(); });
        },
        Qt::QueuedConnection);
    if (h264) {
        // A congested signaling socket may drop the first request. Retry
        // until replacing this grant destroys its timer, including on rejoin.
        auto* retry = new QTimer(client);
        auto requestVp8 = [this, name] { net.send({{"type", "rtcScreenFallback"}, {"name", name}}); };
        connect(retry, &QTimer::timeout, client, requestVp8);
        if (owner == self) {
            connect(client, &LiveKitRoom::screenEncoderFailed, client, [retry, requestVp8] {
                retry->start(2000);
                requestVp8();
            });
        } else {
            // A stationary screen refreshes every 1.5 seconds. A successful
            // subscription alone does not imply a working decoder.
            auto restart = [retry] { retry->start(6000); };
            connect(client, &LiveKitRoom::connected, retry, restart);
            connect(client, &LiveKitRoom::videoIn, retry, restart);
        }
    }
    if (owner == self) {
        connect(client, &LiveKitRoom::screenCodec, client,
                [this](QString codec) { publish.codec = std::move(codec); });
        return;
    }
    connect(client, &LiveKitRoom::audioIn, client, [this, owner](int id, QByteArray pcm) {
        if (confirmed && id > 0 && id != self && (!owner || id == owner))
            emit net.rtcAudioIn(id, owner != 0, std::move(pcm));
    });
    connect(client, &LiveKitRoom::videoIn, client, [this, owner](int id, QImage frame) {
        if (confirmed && id > 0 && id != self && (!owner || id == owner))
            emit net.rtcVideoIn(id, owner ? 2 : 1, std::move(frame));
    });
}

void RtcSession::failed() {
    if (fallback || !active)
        return;
    fallback = true;
    net.send({{"type", "rtcFallback"}, {"rtcId", request}});
    emit net.error("WebRTC недоступен. Переключаем звонок в режим совместимости.");
}

void RtcSession::audio(QByteArray data) {
    if (!confirmed || !active)
        return;
    if (data.size() == 960 && call.client)
        call.client->sendAudio(std::move(data));
    else if (data.size() == 3844 && data.startsWith("KSA1") && publish.client)
        publish.client->sendAudio(data.sliced(4));
}

void RtcSession::video(int kind, QImage image) {
    if (!confirmed || !active)
        return;
    if (kind == 1 && call.client)
        call.client->sendVideo(std::move(image));
    else if (kind == 2 && publish.client)
        publish.client->sendVideo(std::move(image));
}
