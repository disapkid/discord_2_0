#include <livekit/livekit.h>
#include "network/detail/rtc_video.hpp"
#include "network/livekit_room.hpp"
#include "protocol/livekit_runtime.hpp"
#include <QPointer>
#include <QThreadPool>
#include <QTimer>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>

namespace {
using namespace std::chrono_literals;
using Source = livekit::TrackSource;
using Kind = livekit::TrackKind;
using Pixels = livekit::VideoBufferType;

struct Frames {
    std::deque<QByteArray> audio;
    QImage video;

    void append(QByteArray pcm, size_t limit) {
        if (audio.size() == limit)
            audio.pop_front();
        audio.emplace_back(std::move(pcm));
    }
};

QByteArray playback(const livekit::AudioFrame& frame) {
    constexpr int samples = 480;
    if (frame.sampleRate() != 48000 || frame.samplesPerChannel() != samples || frame.numChannels() != 1 ||
        frame.totalSamples() != samples)
        return {};
    return QByteArray(reinterpret_cast<const char*>(frame.data().data()), samples * 2);
}

// The C++ SDK requests mono from the FFI even for stereo sources. Publish
// separate tracks and pair at most one NetEq playout block per side. Audio
// callbacks have no RTP timestamps, so bound skew by their local delivery time.
struct Stereo {
    using Clock = std::chrono::steady_clock;
    QByteArray pending;
    bool right = false;
    Clock::time_point arrived;

    QByteArray accept(QByteArray pcm, bool isRight) {
        const auto now = Clock::now();
        if (pending.isEmpty() || now - arrived > 20ms) {
            pending = std::move(pcm);
            right = isRight;
            arrived = now;
            return {};
        }

        QByteArray both(1920, 0);
        auto fill = [&](const QByteArray& mono, bool channel) {
            char* dst = both.data() + 2 * int(channel);
            for (int i = 0; i < 480; ++i)
                std::memcpy(dst + 4 * i, mono.constData() + 2 * i, 2);
        };
        fill(pending, right);
        if (right != isRight && now - arrived <= 10ms) {
            fill(pcm, isRight);
            pending.clear();
        } else {
            // Keep the healthy channel playing with silence on the other side.
            pending = std::move(pcm);
            right = isRight;
            arrived = now;
        }
        return both;
    }
};

struct AudioOutput {
    std::shared_ptr<livekit::AudioSource> source;
    std::shared_ptr<livekit::LocalAudioTrack> track;
};
} // namespace

struct LiveKitRoom::Session final : livekit::RoomDelegate {
    explicit Session(LiveKitRoom* room, int user) : owner(room), screenOwner(user) {}

    // Only use owner under the lock to post a queued invocation. Its destructor
    // detaches it under the same lock before QObject removes pending events.
    std::mutex mutex;
    std::condition_variable changed;
    LiveKitRoom* owner;
    const int screenOwner;
    bool disconnected = false;
    Frames outgoing;
    std::map<int, Frames> incoming;
    Stereo stereo;

    Source audioSource() const {
        return screenOwner ? Source::SOURCE_SCREENSHARE_AUDIO : Source::SOURCE_MICROPHONE;
    }
    Source videoSource() const { return screenOwner ? Source::SOURCE_SCREENSHARE : Source::SOURCE_CAMERA; }
    const char* audioName(bool right = false) const {
        return screenOwner ? (right ? "desktop-R" : "desktop-L") : "voice";
    }
    const char* videoName() const { return screenOwner ? "screen" : "camera"; }

    void onDisconnected(livekit::Room&, const livekit::DisconnectedEvent&) override {
        std::lock_guard lock(mutex);
        disconnected = true;
        changed.notify_one();
    }

    void receive(int id, QByteArray pcm, QImage image, bool right = false) {
        std::lock_guard lock(mutex);
        if (!owner || disconnected)
            return;
        if (screenOwner && !pcm.isEmpty()) {
            pcm = stereo.accept(std::move(pcm), right);
            if (pcm.isEmpty())
                return;
        }
        if (incoming.empty())
            QMetaObject::invokeMethod(owner, &LiveKitRoom::deliver, Qt::QueuedConnection);
        auto& frames = incoming[id];
        if (!pcm.isEmpty())
            frames.append(std::move(pcm), 6);
        if (!image.isNull())
            frames.video = std::move(image);
    }

    void onTrackSubscribed(livekit::Room& room, const livekit::TrackSubscribedEvent& e) override {
        if (!e.participant || !e.publication || !e.track)
            return;
        const auto& identity = e.participant->identity();
        const int id = QString::fromStdString(identity).toInt();
        if (id <= 0 || (screenOwner && id != screenOwner))
            return;
        const auto& name = e.publication->name();
        const bool right = screenOwner && name == audioName(true);
        if (e.track->kind() == Kind::KIND_AUDIO && e.publication->source() == audioSource() &&
            (name == audioName() || right)) {
            livekit::AudioStream::Options options;
            options.capacity = 4;
            room.setOnAudioFrameCallback(
                identity, name,
                [this, id, right](const livekit::AudioFrame& frame) {
                    auto pcm = playback(frame);
                    if (!pcm.isEmpty())
                        receive(id, std::move(pcm), {}, right);
                },
                options);
        } else if (e.track->kind() == Kind::KIND_VIDEO && e.publication->source() == videoSource() &&
                   name == videoName()) {
            livekit::VideoStream::Options options;
            options.capacity = 1;
            options.format = Pixels::I420;
            room.setOnVideoFrameCallback(
                identity, name,
                [this, id](const livekit::VideoFrame& frame, std::int64_t) {
                    auto image = rtc::readFrame(frame);
                    if (!image.isNull())
                        receive(id, {}, std::move(image));
                },
                options);
        }
    }

    bool active() {
        std::lock_guard lock(mutex);
        return owner && !disconnected;
    }

    void run(const QString& url, const QString& token) {
        if (!active())
            return;
        livekit::Room room;
        room.setDelegate(this);
        livekit::RoomOptions options;
        options.connect_timeout = 5s;
        options.join_retries = 0;
        options.adaptive_stream = false;
        if (!room.connect(url.toStdString(), token.toStdString(), options))
            return;
        const auto local = room.localParticipant().lock();
        if (!local)
            return;
        {
            std::lock_guard lock(mutex);
            if (!owner || disconnected)
                return;
            QMetaObject::invokeMethod(owner, &LiveKitRoom::connected, Qt::QueuedConnection);
        }
        const bool publish = !screenOwner || local->identity() == std::to_string(screenOwner);
        const int rate = screenOwner ? 48000 : 24000;
        const int channels = screenOwner ? 2 : 1;
        std::array<AudioOutput, 2> audio;
        std::shared_ptr<livekit::VideoSource> video;
        std::shared_ptr<livekit::LocalVideoTrack> camera;
        livekit::VideoFrame frame;
        using Clock = std::chrono::steady_clock;
        Clock::time_point startupEnd{}, repeatAt{};

        for (;;) {
            QByteArray pcm;
            QImage image;
            bool repeat = false;
            {
                std::unique_lock lock(mutex);
                const auto ready = [this] {
                    return !owner || disconnected || !outgoing.audio.empty() || !outgoing.video.isNull();
                };
                // A viewer can finish negotiating after the first stationary frame.
                // Reuse the prepared frame briefly, only in this newly authorized room.
                if (repeatAt < startupEnd && frame.dataSize())
                    repeat = !changed.wait_until(lock, repeatAt, ready);
                else
                    changed.wait(lock, ready);
                if (!owner || disconnected)
                    return;
                if (!outgoing.audio.empty()) {
                    pcm = std::move(outgoing.audio.front());
                    outgoing.audio.pop_front();
                }
                image.swap(outgoing.video);
            }
            if (!publish)
                continue;
            if (!pcm.isEmpty()) {
                for (int c = 0; c < channels && active(); ++c) {
                    auto& output = audio[c];
                    if (output.track)
                        continue;
                    output.source = std::make_shared<livekit::AudioSource>(rate, 1);
                    output.track =
                        livekit::LocalAudioTrack::createLocalAudioTrack(audioName(c == 1), output.source);
                    livekit::TrackPublishOptions settings;
                    settings.source = audioSource();
                    settings.dtx = !screenOwner;
                    settings.audio_encoding = livekit::AudioEncodingOptions{screenOwner ? 64000u : 32000u};
                    local->publishTrack(output.track, settings);
                }
                // The unbuffered SDK requires exactly 10 ms per capture call.
                const int samples = rate / 100;
                auto block = livekit::AudioFrame::create(rate, 1, samples);
                for (int i = 0; i < 2 && active(); ++i) {
                    for (int c = 0; c < channels; ++c) {
                        const char* src = pcm.constData() + 2 * (i * samples * channels + c);
                        if (channels == 1)
                            std::memcpy(block.data().data(), src, size_t(samples * 2));
                        else
                            for (int j = 0; j < samples; ++j)
                                std::memcpy(&block.data()[j], src + 4 * j, 2);
                        audio[c].source->captureFrame(block, 0);
                    }
                }
            }
            if ((repeat || !image.isNull()) && active()) {
                const int w = image.width(), h = image.height();
                if (!video) {
                    video = std::make_shared<livekit::VideoSource>(w, h);
                    camera = livekit::LocalVideoTrack::createLocalVideoTrack(videoName(), video);
                    livekit::TrackPublishOptions settings;
                    settings.source = videoSource();
                    settings.simulcast = false;
                    settings.video_encoding = screenOwner ? livekit::VideoEncodingOptions{12000000, 60}
                                                          : livekit::VideoEncodingOptions{1800000, 30};
                    local->publishTrack(camera, settings);
                    if (screenOwner)
                        startupEnd = Clock::now() + 1s;
                }
                if ((repeat || rtc::prepareFrame(image, frame)) && active()) {
                    video->captureFrame(frame);
                    repeatAt = Clock::now() + 150ms;
                }
            }
        }
    }
};

LiveKitRoom::LiveKitRoom(QString url, QString token, int screenOwner, QObject* parent)
    : QObject(parent), session_(std::make_shared<Session>(this, screenOwner)) {
    if (!initializeLiveKit()) {
        QMetaObject::invokeMethod(this, &LiveKitRoom::failed, Qt::QueuedConnection);
        return;
    }
    auto connectRoom = [session = session_, url = std::move(url), token = std::move(token)] {
        try {
            session->run(url, token);
        } catch (const std::exception&) {
            // Never log SDK exceptions that may contain a URL or bearer token.
        }
        std::lock_guard lock(session->mutex);
        if (session->owner)
            QMetaObject::invokeMethod(session->owner, &LiveKitRoom::failed, Qt::QueuedConnection);
    };
    // Membership and permissions can change together in a burst. Coalesce
    // superseded grants before starting a blocking ICE negotiation.
    QTimer::singleShot(30, this, [connectRoom = std::move(connectRoom)]() mutable {
        liveKitWorkers().start(std::move(connectRoom));
    });
}

LiveKitRoom::~LiveKitRoom() {
    std::lock_guard lock(session_->mutex);
    session_->owner = nullptr;
    session_->outgoing = {};
    session_->incoming.clear();
    session_->changed.notify_one();
}

void LiveKitRoom::sendAudio(QByteArray pcm) {
    if (pcm.size() != (session_->screenOwner ? 3840 : 960))
        return;
    std::lock_guard lock(session_->mutex);
    session_->outgoing.append(std::move(pcm), 3);
    session_->changed.notify_one();
}

void LiveKitRoom::sendVideo(QImage image) {
    if (!rtc::validSize(image.width(), image.height()))
        return;
    std::lock_guard lock(session_->mutex);
    session_->outgoing.video = std::move(image);
    session_->changed.notify_one();
}

void LiveKitRoom::deliver() {
    std::map<int, Frames> batch;
    {
        std::lock_guard lock(session_->mutex);
        batch.swap(session_->incoming);
    }
    QPointer<LiveKitRoom> room(this);
    for (auto& [id, frames] : batch) {
        for (auto& pcm : frames.audio) {
            if (!room)
                return;
            emit audioIn(id, std::move(pcm));
        }
        if (room && !frames.video.isNull())
            emit videoIn(id, std::move(frames.video));
    }
}
