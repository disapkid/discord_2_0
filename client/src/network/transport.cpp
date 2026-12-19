#include "network/transport.hpp"
#include "network/udp_media_client.hpp"
#include "protocol/video_packet.hpp"

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QHttpMultiPart>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkCookie>
#include <QNetworkReply>
#include <QPointer>
#include <QSaveFile>
#include <QSettings>
#include <QSignalBlocker>
#include <QUrl>
#include <QWebSocket>
#include <algorithm>
#include <utility>

namespace {
constexpr qint64 maxFile = 25 * 1024 * 1024;

QString canonicalOrigin(const QString& input) {
    QUrl url(input.trimmed(), QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty() || url.port() == 0 || url.hasQuery() ||
        url.authority().contains('@') || (!url.path().isEmpty() && url.path() != "/"))
        return {};
    const bool local = url.host() == "localhost" || url.host() == "127.0.0.1" || url.host() == "::1";
    if (url.scheme() != "https" && !(local && url.scheme() == "http"))
        return {};
    if (url.port() == (url.scheme() == "https" ? 443 : 80))
        url.setPort(-1);
    url.setPath({});
    url.setFragment({});
    return QString::fromLatin1(url.toEncoded());
}

bool validKey(const QByteArray& key) {
    return key.size() == 64 && std::all_of(key.begin(), key.end(), [](char c) {
               return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
           });
}

int status(QNetworkReply* reply) {
    return reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
}

bool success(QNetworkReply* reply) {
    return reply->error() == QNetworkReply::NoError && status(reply) == 200;
}

QString problem(QNetworkReply* reply) {
    if (reply->error() == QNetworkReply::SslHandshakeFailedError)
        return "Не удалось проверить защищённое соединение с сервером";
    if (status(reply) >= 400) {
        const auto data = QJsonDocument::fromJson(reply->read(65536)).object();
        const auto text = data.value("error").toString();
        if (!text.isEmpty())
            return text.left(300);
        return QString("Сервер отклонил запрос (HTTP %1)").arg(status(reply));
    }
    return "Проверьте адрес сервера и подключение к сети";
}

void drop(QWebSocket*& socket) {
    auto* old = std::exchange(socket, nullptr);
    if (!old)
        return;
    old->disconnect();
    old->abort();
    old->deleteLater();
}
} // namespace

Transport::Transport(QObject* parent) : QObject(parent) {
    // Older versions saved every login without asking. Do not silently resume those tokens.
    QSettings settings;
    if (settings.childGroups().contains("sessions"))
        settings.remove("sessions");
    retryChat_.setSingleShot(true);
    retryVideo_.setSingleShot(true);
    connect(&retryChat_, &QTimer::timeout, this, [this] { verify(true); });
    connect(&retryVideo_, &QTimer::timeout, this, [this] { open(true); });
    udp_ = new UdpMediaClient(this);
    connect(udp_, &UdpMediaClient::audioIn, this, [this](QByteArray data) {
        if (chatReady_)
            emit audioIn(std::move(data));
    });
    connect(udp_, &UdpMediaClient::videoIn, this, [this](QByteArray data) {
        if (chatReady_)
            emit videoIn(std::move(data));
    });
    connect(udp_, &UdpMediaClient::videoCongested, this, &Transport::videoCongested);
    connect(udp_, &UdpMediaClient::stateChanged, this, &Transport::syncMediaReady);
}

Transport::~Transport() {
    clear();
}

QString Transport::settingsKey() const {
    const auto hash = QCryptographicHash::hash(origin_.toUtf8(), QCryptographicHash::Sha256);
    return "remembered/" + QString::fromLatin1(hash.toHex());
}

QNetworkRequest Transport::request(const QString& path, bool authenticated) const {
    QUrl url(origin_ + path);
    const bool ws = path == "/ws" || path == "/video";
    if (ws)
        url.setScheme(url.scheme() == "https" ? "wss" : "ws");
    QNetworkRequest req(url);
    req.setTransferTimeout(15000);
    // Qt's default cookie jar would share cookies between ports of the same host.
    req.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    req.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    if (!ws)
        req.setRawHeader("Origin", origin_.toLatin1()); // QWebSocket adds its own.
    if (authenticated && !token_.isEmpty())
        req.setRawHeader("Cookie", "krug_session=" + token_);
    return req;
}

void Transport::watch(QNetworkReply* reply, std::function<void(QNetworkReply*)> done, qint64 limit) {
    requests_.insert(reply);
    reply->setReadBufferSize(limit + 1);
    connect(reply, &QNetworkReply::readyRead, this, [reply, limit] {
        if (reply->bytesAvailable() > limit)
            reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, done = std::move(done)] {
        requests_.remove(reply);
        reply->deleteLater();
        done(reply);
    });
}

void Transport::syncMediaReady() {
    const bool ready = videoReady_ || (udp_ && udp_->videoReady());
    if (ready != mediaEmitted_) {
        mediaEmitted_ = ready;
        emit mediaReady(ready);
    }
}

bool Transport::udpAudioReady() const {
    return udp_ && udp_->audioReady();
}

bool Transport::udpVideoReady() const {
    return udp_ && udp_->videoReady();
}

quint16 Transport::udpAudioPort() const {
    return udp_ ? udp_->audioPort() : 0;
}

quint16 Transport::udpVideoPort() const {
    return udp_ ? udp_->videoPort() : 0;
}

quint32 Transport::udpCallId() const {
    return udp_ ? udp_->callId() : 0;
}

void Transport::syncCallFromUsers(const QJsonArray& users) {
    if (!me_ || !udp_)
        return;
    for (const auto& entry : users) {
        const auto u = entry.toObject();
        if (u.value("id").toInt() != me_)
            continue;
        const int serverRoom = u.value("voice").toBool() ? u.value("room").toInt() : 0;
        const quint32 serverCallId =
            (serverRoom && u.contains("callId")) ? quint32(u.value("callId").toInteger()) : 0;
        if (confirmedCallId_ && confirmedCallId_ != serverCallId)
            udp_->retireCallId(confirmedCallId_);
        confirmedRoom_ = serverRoom;
        confirmedCallId_ = serverCallId;
        if (serverRoom && serverCallId && serverRoom == desiredRoom_ && serverCallId != blockedCallId_) {
            blockedCallId_ = 0;
            desiredRoomNonce_.clear();
            udp_->setCallId(serverCallId);
        } else if (!serverRoom || !serverCallId) {
            if (serverRoom == desiredRoom_)
                desiredRoomNonce_.clear();
            udp_->setCallId(0);
        }
        return;
    }
}

void Transport::clear() {
    retryChat_.stop();
    retryVideo_.stop();
    backoff_ = 1000;
    me_ = desiredRoom_ = confirmedRoom_ = 0;
    confirmedCallId_ = blockedCallId_ = 0;
    desiredRoomNonce_.clear();
    chatReady_ = videoReady_ = mediaEmitted_ = false;
    if (udp_) {
        QSignalBlocker block(udp_);
        udp_->stop();
    }
    drop(video_);
    drop(chat_);
    for (auto* reply : std::as_const(requests_)) {
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    requests_.clear();
    token_.clear();
    videoKey_.clear();
}

void Transport::forget() {
    // A second instance may already have saved a newer session for this origin.
    QSettings settings;
    if (settings.value(settingsKey()).toByteArray() == token_)
        settings.remove(settingsKey());
    const bool media = mediaEmitted_;
    clear();
    if (media)
        emit mediaReady(false);
    emit signedOut();
}

void Transport::logout() {
    if (!token_.isEmpty()) {
        auto req = request("/api/logout");
        req.setRawHeader("Content-Type", "application/json");
        // Best effort revocation. A failed request must not keep this device signed in.
        auto* reply = net_.post(req, QByteArray("{}"));
        connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
    }
    forget();
}

void Transport::login(QString address, QString name, QString password, QString invite, bool remember) {
    remember_ = remember;
    QJsonObject auth{{"name", name.trimmed()}, {"password", password}};
    if (!invite.isEmpty())
        auth.insert("invite", invite);
    start(address, auth);
}

void Transport::resume(QString address) {
    start(address, {});
}

void Transport::start(QString address, QJsonObject auth) {
    clear();
    origin_ = canonicalOrigin(address);
    if (origin_.isEmpty()) {
        emit signedOut();
        emit error("Нужен адрес HTTPS без пути. Локально можно использовать http://127.0.0.1:8787");
        return;
    }
    if (auth.isEmpty()) {
        token_ = QSettings().value(settingsKey()).toByteArray();
        if (!validKey(token_))
            return forget();
    }
    watch(net_.get(request("/health", false)), [this, auth](QNetworkReply* health) {
        if (!success(health) || health->rawHeader("X-Krug") != "1") {
            const QString reason =
                success(health) ? "По этому адресу нет сервера «Доскорд»" : problem(health);
            token_.clear();
            emit signedOut();
            emit error(reason);
            return;
        }
        if (auth.isEmpty())
            return verify(false);
        auto req = request(auth.contains("invite") ? "/api/register" : "/api/login", false);
        req.setRawHeader("Content-Type", "application/json");
        watch(net_.post(req, QJsonDocument(auth).toJson(QJsonDocument::Compact)),
              [this](QNetworkReply* reply) {
                  if (!success(reply)) {
                      const auto reason = problem(reply);
                      emit signedOut();
                      emit error(reason);
                      return;
                  }
                  const auto cookies = QNetworkCookie::parseCookies(reply->rawHeader("Set-Cookie"));
                  for (const auto& cookie : cookies) {
                      if (cookie.name() == "krug_session" && validKey(cookie.value())) {
                          token_ = cookie.value();
                          if (remember_)
                              QSettings().setValue(settingsKey(), token_);
                          else
                              QSettings().remove(settingsKey());
                          return open(false);
                      }
                  }
                  emit signedOut();
                  emit error("Сервер не выдал сессию");
              });
    });
}

void Transport::verify(bool reconnecting) {
    watch(net_.get(request("/api/me")), [this, reconnecting](QNetworkReply* reply) {
        if (status(reply) == 401)
            return forget();
        if (success(reply))
            return open(false);
        if (reconnecting)
            return retry();
        const auto reason = problem(reply);
        token_.clear();
        emit signedOut();
        emit error(reason);
    });
}

bool Transport::accepted(QNetworkReply* reply) {
    if (success(reply))
        return true;
    if (status(reply) == 401)
        forget();
    else
        emit error(problem(reply));
    return false;
}

void Transport::retry() {
    retryChat_.start(backoff_);
    backoff_ = std::min(backoff_ * 2, 15000);
}

void Transport::lost(bool media) {
    if (media) {
        if (!video_)
            return;
        drop(video_);
        retryVideo_.start(2500);
        videoReady_ = false;
        syncMediaReady();
        return;
    }
    if (!chat_)
        return;
    drop(chat_);
    drop(video_);
    if (udp_) {
        QSignalBlocker block(udp_);
        udp_->stop();
    }
    retryVideo_.stop();
    videoKey_.clear();
    me_ = desiredRoom_ = confirmedRoom_ = 0;
    confirmedCallId_ = blockedCallId_ = 0;
    desiredRoomNonce_.clear();
    chatReady_ = videoReady_ = false;
    retry();
    syncMediaReady();
    emit disconnected();
}

void Transport::open(bool media) {
    if (token_.isEmpty() || (media && (!chatReady_ || videoKey_.isEmpty())))
        return;
    QWebSocket*& slot = media ? video_ : chat_;
    if (slot)
        return;
    auto* ws = slot = new QWebSocket(origin_, QWebSocketProtocol::VersionLatest, this);
    ws->setMaxAllowedIncomingFrameSize(2 * 1024 * 1024);
    ws->setMaxAllowedIncomingMessageSize(2 * 1024 * 1024);

    // Time out both hung handshakes and silent, half-open connections.
    auto* deadline = new QTimer(ws);
    auto* ping = new QTimer(ws);
    deadline->setSingleShot(true);
    deadline->start(15000);
    const auto fail = [this, watched = QPointer<QWebSocket>(ws), media] {
        if (watched && (media ? video_ : chat_) == watched.data())
            lost(media);
    };
    connect(deadline, &QTimer::timeout, this, fail);
    // Let Qt finish processing an interrupted handshake before aborting the socket.
    connect(ws, &QWebSocket::disconnected, this, fail, Qt::QueuedConnection);
    connect(ws, &QWebSocket::errorOccurred, this, fail, Qt::QueuedConnection);
    connect(ping, &QTimer::timeout, ws, [ws] { ws->ping(); });
    connect(ws, &QWebSocket::pong, ws, [deadline, ping] {
        if (ping->isActive())
            deadline->start(35000);
    });
    connect(ws, &QWebSocket::connected, this, [this, ws, media] {
        if (media)
            ws->sendTextMessage(videoKey_);
    });
    connect(ws, &QWebSocket::textMessageReceived, this, [this, media, deadline, ping](const QString& text) {
        if (media) {
            if (text != "ready" || videoReady_)
                return;
            deadline->start(35000);
            ping->start(12000);
            videoReady_ = true;
            syncMediaReady();
            return;
        }
        const auto event = QJsonDocument::fromJson(text.toUtf8()).object();
        if (event.isEmpty())
            return;
        const auto type = event.value("type").toString();
        if (type == "hello" && !chatReady_) {
            deadline->start(35000);
            ping->start(12000);
            chatReady_ = true;
            backoff_ = 1000;
            me_ = event.value("me").toInt();
            desiredRoom_ = confirmedRoom_ = 0;
            confirmedCallId_ = blockedCallId_ = 0;
            desiredRoomNonce_.clear();
            videoKey_ = event.value("videoKey").toString();
            if (validKey(videoKey_.toLatin1()))
                open(true);
            if (udp_) {
                QVector<quint16> udpPorts;
                for (const auto& entry : event.value("udpPorts").toArray()) {
                    const int p = entry.toInt();
                    if (p >= 1024 && p <= 65535)
                        udpPorts.push_back(quint16(p));
                }
                const auto udpId = event.value("udpId").toString();
                const auto udpKey = event.value("udpKey").toString();
                if (!udpPorts.isEmpty() && !udpId.isEmpty() && validKey(udpKey.toLatin1()))
                    udp_->configure(QUrl(origin_).host(), udpPorts, udpId, udpKey);
            }
            syncCallFromUsers(event.value("users").toArray());
        } else if (type == "users") {
            syncCallFromUsers(event.value("users").toArray());
        } else if (type == "error" && event.value("op").toString() == "voice") {
            const auto errNonce = event.value("nonce").toString();
            if (desiredRoomNonce_.isEmpty() || errNonce == desiredRoomNonce_) {
                desiredRoom_ = confirmedRoom_;
                desiredRoomNonce_.clear();
                blockedCallId_ = 0;
                if (udp_)
                    udp_->setCallId(confirmedRoom_ ? confirmedCallId_ : 0);
            }
        }
        emit eventReceived(event);
    });
    connect(ws, &QWebSocket::binaryMessageReceived, this, [this, media](const QByteArray& data) {
        if (media && videoReady_)
            emit videoIn(data);
        if (!media && chatReady_)
            emit audioIn(data);
    });
    ws->open(request(media ? "/video" : "/ws"));
}

bool Transport::send(QJsonObject obj) {
    if (!chatReady_ || chat_->bytesToWrite() > 256 * 1024)
        return false;
    const bool isVoice = obj.value("type").toString() == "voice";
    int nextRoom = desiredRoom_;
    QString voiceNonce;
    if (isVoice) {
        const bool active = obj.value("active").toBool();
        nextRoom = active ? obj.value("room").toInt(-1) : 0;
        if (nextRoom != desiredRoom_) {
            voiceNonce = obj.value("nonce").toString();
            if (voiceNonce.isEmpty()) {
                voiceNonce = QStringLiteral("v%1").arg(++nextVoiceNonce_);
                obj.insert("nonce", voiceNonce);
            }
        }
    }
    const auto text = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    if (chat_->sendTextMessage(QString::fromUtf8(text)) <= 0)
        return false;
    if (isVoice && nextRoom != desiredRoom_) {
        if (confirmedCallId_)
            blockedCallId_ = confirmedCallId_;
        desiredRoom_ = nextRoom;
        desiredRoomNonce_ = voiceNonce;
        if (udp_)
            udp_->setCallId(0);
    }
    return true;
}

void Transport::sendAudio(QByteArray data) {
    if (!chatReady_ || data.isEmpty() || !desiredRoom_ || desiredRoom_ != confirmedRoom_)
        return;
    if (udp_ && udp_->audioReady()) {
        if (udp_->sendAudio(data) || !udp_->callId())
            return;
    }
    // Give voice priority if a stream packet is already queued.
    if (chat_->bytesToWrite() < (data.size() == 960 ? 9 : 5) * 960)
        chat_->sendBinaryMessage(data);
}

qint64 Transport::videoBacklog() const {
    if (udp_ && udp_->videoReady())
        return udp_->videoBacklog();
    return videoReady_ ? video_->bytesToWrite() : 0;
}

void Transport::sendVideo(QByteArray data) {
    if (data.isEmpty() || !desiredRoom_ || desiredRoom_ != confirmedRoom_)
        return;
    if (udp_ && udp_->videoReady()) {
        if (udp_->sendVideo(data) || !udp_->callId())
            return;
    }
    if (!videoReady_)
        return;
    const bool predicted = screen::isPredictedVideo(data);
    if (video_->bytesToWrite() >= (predicted ? 192 : 64) * 1024) {
        if (data.at(0) == 2)
            emit videoCongested();
        return;
    }
    video_->sendBinaryMessage(data);
}

void Transport::upload(int channel, QString path, QString body, QString nonce, int reply) {
    auto* form = new QHttpMultiPart(QHttpMultiPart::FormDataType);
    auto* source = new QFile(path, form);
    if (!chatReady_ || !QFileInfo(path).isFile() || !source->open(QIODevice::ReadOnly) ||
        source->size() <= 0 || source->size() > maxFile) {
        delete form;
        emit uploaded(nonce, false);
        emit error(chatReady_ ? "Выберите доступный непустой файл до 25 МБ" : "Нет соединения");
        return;
    }
    const auto field = [form](const QByteArray& name, const QByteArray& value) {
        QHttpPart part;
        part.setRawHeader("Content-Disposition", "form-data; name=\"" + name + "\"");
        part.setBody(value);
        form->append(part);
    };
    field("channel", QByteArray::number(channel));
    field("body", body.toUtf8());
    field("nonce", nonce.toUtf8());
    field("reply", QByteArray::number(reply));
    auto name = QFileInfo(path).fileName().toUtf8();
    for (char& byte : name)
        if (byte == '"' || byte == '\\' || uchar(byte) < 32)
            byte = '_';
    QHttpPart file;
    file.setRawHeader("Content-Disposition", "form-data; name=\"file\"; filename=\"" + name + "\"");
    file.setRawHeader("Content-Type", "application/octet-stream");
    file.setBodyDevice(source);
    form->append(file);
    auto req = request("/api/files");
    req.setTransferTimeout(60000);
    auto* response = net_.post(req, form);
    form->setParent(response);
    watch(response, [this, nonce](QNetworkReply* response) {
        const bool ok = accepted(response);
        emit uploaded(nonce, ok);
    });
}

void Transport::download(QString id, QString path) {
    if (token_.isEmpty() || !validKey(id.toLatin1())) {
        emit error("Некорректный адрес файла");
        return;
    }
    auto req = request("/api/files/" + id);
    req.setTransferTimeout(60000);
    watch(
        net_.get(req),
        [this, path](QNetworkReply* response) {
            if (!accepted(response))
                return;
            const auto data = response->readAll();
            QSaveFile out(path);
            if (data.isEmpty() || data.size() > maxFile || !out.open(QIODevice::WriteOnly) ||
                out.write(data) != data.size() || !out.commit()) {
                emit error("Не удалось сохранить файл");
                return;
            }
            emit downloaded(path);
        },
        maxFile);
}

void Transport::invite() {
    if (token_.isEmpty())
        return;
    watch(net_.get(request("/api/invite")), [this](QNetworkReply* response) {
        if (!accepted(response))
            return;
        auto code = QJsonDocument::fromJson(response->readAll()).object().value("invite").toString();
        if (code.isEmpty())
            emit error("Сервер не вернул приглашение");
        else
            emit invitation(origin_ + "/#invite=" + QString::fromLatin1(QUrl::toPercentEncoding(code)));
    });
}
