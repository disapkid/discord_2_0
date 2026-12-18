#undef NDEBUG
#include <QCoreApplication>
#include <QImage>
#include <QObject>
#include <QString>
#include <cassert>
#include <cstdio>
#include <memory>
#include "application/media.hpp"
#include "application/detail/media_state.hpp"

struct MediaTest {
    static void playbackBuffering() {
        QAudioFormat stereo;
        stereo.setSampleRate(48000);
        stereo.setChannelCount(2);
        stereo.setSampleFormat(QAudioFormat::Float);
        const qsizetype frame = stereo.bytesPerFrame();
        const qsizetype capacity = stereo.bytesForDuration(160000);
        const qsizetype defaultTarget = playbackTarget(stereo, capacity, 0);
        assert(defaultTarget % frame == 0);
#ifdef Q_OS_LINUX
        // Default Linux target must exceed two 1024-frame PipeWire quanta (~42.7 ms).
        assert(defaultTarget >= 2 * 1024 * frame);
#else
        assert(defaultTarget >= stereo.bytesForDuration(20000));
#endif
        const qsizetype q1024 = playbackTarget(stereo, capacity, 1024);
        assert(q1024 % frame == 0 && q1024 >= 2 * 1024 * frame + stereo.bytesForDuration(10000));
        const qsizetype q2048 = playbackTarget(stereo, capacity, 2048);
        assert(q2048 % frame == 0 && q2048 >= 2 * 2048 * frame + stereo.bytesForDuration(10000) &&
               q2048 <= capacity - stereo.bytesForDuration(10000));
        const qsizetype tiny = playbackTarget(stereo, stereo.bytesForDuration(15000), 1024);
        assert(tiny % frame == 0 && tiny <= stereo.bytesForDuration(15000));

        // On-time packet arrival right after draining the last block must not
        // trigger a false 40 ms silence rebuffer.
        QByteArray tone(packetSize, Qt::Uninitialized);
        for (int i = 0; i < packetSize; i += 2)
            qToLittleEndian<qint16>(8000, tone.data() + i);
        Talker talker;
        talker.accept(tone.constData(), 0);
        std::array<int, block> sum{};
        assert(!talker.mix(sum, 10)); // initial 40 ms prebuffer
        assert(talker.mix(sum, 40));  // first 10 ms half
        sum.fill(0);
        assert(talker.mix(sum, 50)); // second 10 ms half empties queue, stays playing
        assert(talker.queue.isEmpty() && talker.playing);
        talker.accept(tone.constData(), 51); // arrives on time before next mix
        sum.fill(0);
        assert(talker.mix(sum, 60)); // must play immediately without 40 ms dropout
        assert(sum[0] == 8000 && sum[block - 1] == 8000);

        // Real underrun ramps down smoothly and rebuffers before resuming.
        sum.fill(0);
        assert(talker.mix(sum, 70)); // consumes second half
        sum.fill(0);
        assert(!talker.mix(sum, 80)); // real underrun: queue empty on mix
        assert(!talker.playing && sum[0] > 0 && sum[47] == 0);
        talker.accept(tone.constData(), 85);
        sum.fill(0);
        assert(!talker.mix(sum, 90)); // waits for 40 ms prebuffer after real stall
        sum.fill(0);
        assert(talker.mix(sum, 125)); // resumes with soft fade-in (no hard step)
        assert(sum[0] == 0 && sum[block - 1] == 8000);

        // StreamAudio also must not stall when a packet arrives right after emptying.
        StreamAudio sa;
        sa.source = 7;
        QByteArray ksa = QByteArray("\x07\0\0\0KSA1", 8) + QByteArray(DesktopAudio::pcmBytes, 1);
        sa.accept(ksa, 0);
        assert(sa.take(10).isEmpty());
        assert(sa.take(40).size() == StreamAudio::half);
        assert(sa.take(50).size() == StreamAudio::half);
        assert(sa.queue.isEmpty() && sa.started);
        sa.accept(ksa, 51);
        assert(sa.take(60).size() == StreamAudio::half);
        assert(sa.take(70).size() == StreamAudio::half);
        assert(sa.take(80).isEmpty() && !sa.started);

        // Multichannel fallback output with stream audio must remain frame-aligned.
        Media multi;
        multi.d->running = true;
        multi.d->outputFormat.setSampleRate(48000);
        multi.d->outputFormat.setChannelCount(6);
        multi.d->outputFormat.setSampleFormat(QAudioFormat::Float);
        multi.setStreamSource(7);
        for (int i = 0; i < 3; ++i)
            multi.receiveAudio(ksa);
        multi.d->mix();
        assert(multi.d->pending.size() == multi.d->outputFormat.bytesForDuration(10000));
        assert(multi.d->pending.size() % multi.d->outputFormat.bytesPerFrame() == 0);

        puts("Playback target, PipeWire quanta, continuous jitter playback and multichannel framing OK");
    }

    static void screenSound() {
        // No physical audio device. Feed the exact format used by the native callbacks.
        DesktopAudio input;
        QByteArray pcm(DesktopAudio::pcmBytes, Qt::Uninitialized);
        for (int i = 0; i < pcm.size(); i += 4) {
            qToLittleEndian<qint16>(12345, pcm.data() + i);
            qToLittleEndian<qint16>(-8140, pcm.data() + i + 2);
        }
        input.push(pcm.constData(), 140);
        assert(input.takePacket().isEmpty());
        input.push(pcm.constData() + 140, int(pcm.size()) - 140);
        const QByteArray packet = input.takePacket();
        assert(packet == "KSA1" + pcm && input.takePacket().isEmpty());
        for (int i = 0; i < 15; ++i)
            input.push(pcm.constData(), int(pcm.size()));
        assert(input.pending.size() == 5 * DesktopAudio::pcmBytes);
        input.fail("test");
        assert(input.takePacket().isEmpty() && input.takeError() == "test");
        Media m;
        auto& d = *m.d;
        d.running = true;
        d.outputFormat.setSampleRate(48000);
        d.outputFormat.setChannelCount(2);
        d.outputFormat.setSampleFormat(QAudioFormat::Int16);
        const auto data = QByteArray("\x05\0\0\0", 4) + packet;
        m.receiveAudio(data);
        m.setStreamSource(6);
        m.receiveAudio(data);
        m.setStreamSource(5);
        auto invalid = data;
        invalid[4] = '?';
        m.receiveAudio(invalid);
        assert(d.stream.queue.isEmpty());
        m.setStreamVolume(50);
        for (int i = 0; i < 3; i++)
            m.receiveAudio(data);
        assert(d.talkers.isEmpty() && !d.stream.queue.isEmpty());
        d.mix();
        assert(d.pending.size() == 1920 && d.speakingUntil.isEmpty());
        for (int i = 0; i < d.pending.size(); i += 4) {
            assert(std::abs(qFromLittleEndian<qint16>(d.pending.constData() + i) - 6172) <= 1);
            assert(std::abs(qFromLittleEndian<qint16>(d.pending.constData() + i + 2) + 4070) <= 1);
        }
        m.setStreamVolume(0);
        m.receiveAudio(data);
        assert(d.stream.queue.isEmpty());
        m.setStreamVolume(100);
        m.receiveAudio(data);
        m.setDeaf(true);
        m.receiveAudio(data);
        assert(d.stream.queue.isEmpty());
        m.setDeaf(false);
        m.receiveAudio(data);
        assert(!d.stream.queue.isEmpty());
        m.setStreamSource(0);
        assert(d.stream.queue.isEmpty());
        puts("System audio isolation, PCM packet boundaries, stereo levels, mute and stop OK");
    }
    static void screenAudience(bool vp8) {
        Media m;
        m.d->running = true;
        m.d->profile = vp8 ? screen::FullHD60 : screen::Auto;
        m.setScreenPeers(true, false, false, vp8, false);
        auto cast = m.d->prepare(screenKind);
        m.d->createSession(cast);
        int announced = 0, sent = 0;
        QImage shown;
        QObject::connect(&m, &Media::videoState, [&](int kind, bool active) {
            if (kind == screenKind && active)
                ++announced;
        });
        QObject::connect(&m, &Media::videoOut, [&](const QByteArray& packet) {
            ++sent;
            if (vp8) {
                assert(screen::isKeyframe(packet));
                shown = screen::VideoDecoder().decode(packet);
            } else {
                shown = readJpeg(packet.mid(1), screenKind);
            }
            assert(!shown.isNull());
        });
        auto pump = [&] {
            if (vp8)
                m.d->pumpScreen();
            else
                m.d->capture(screenKind, cast, m.d->clock.elapsed());
        };
        auto finish = [&] {
            m.d->pool.waitForDone();
            QCoreApplication::processEvents();
        };
        QImage source(640, 360, QImage::Format_RGB32);
        source.fill(Qt::red);
        cast->sink->setVideoFrame(QVideoFrame(source));
        pump();
        assert(announced == 1 && !cast->busy);
        // Even a waiting viewer must not receive frames until the server confirms.
        m.setScreenPeers(true, false, true, vp8, true);
        pump();
        assert(!cast->busy);
        m.setScreenPeers(true, true, false, vp8, false);
        pump();
        finish();
        assert(announced == 1 && sent == 0 && !cast->busy && cast->lastEncoded < 0 && cast->dueNs == 0);

        // The source is stationary. Joining must schedule a frame without a capture notification.
        m.setScreenPeers(true, true, true, vp8, true);
        assert(cast->busy);
        finish();
        assert(sent == 1 && qRed(shown.pixel(10, 10)) > 200);
        m.setScreenPeers(true, true, false, vp8, false);
        pump();
        assert(!cast->busy);
        m.setScreenPeers(true, true, false, vp8, true);
        assert(cast->busy);
        finish();
        assert(sent == 2 && !cast->busy);

        // Leave and rejoin before the queued encoder result is delivered.
        m.setScreenPeers(true, true, true, vp8, true);
        assert(cast->busy);
        m.d->pool.waitForDone();
        m.setScreenPeers(true, true, false, vp8, false);
        source.fill(Qt::blue);
        cast->sink->setVideoFrame(QVideoFrame(source));
        m.setScreenPeers(true, true, true, vp8, true);
        QCoreApplication::processEvents();
        finish();
        assert(sent == 3 && qBlue(shown.pixel(10, 10)) > 200);
        m.setScreenPeers(true, true, true, vp8, true);
        assert(cast->busy);
        m.setScreenPeers(true, true, false, vp8, false);
        finish();
        pump();
        assert(sent == 3 && announced == 1 && !cast->busy && !m.d->screenWake.isActive());
        m.stop();
    }

    static void repairViewer(const QByteArray& key, const QByteArray& delta, const QByteArray& gap,
                             const QByteArray& recovery) {
        Media m;
        m.d->running = true;
        int frames = 0, requests = 0, failures = 0;
        QObject::connect(&m, &Media::frame, [&](int id, int kind, const QImage& image) {
            assert(id == 1025 && kind == screenKind && !image.isNull());
            ++frames;
        });
        QObject::connect(&m, &Media::needKeyframe, [&](int id, bool h264Failed) {
            assert(id == 1025);
            ++requests;
            failures += h264Failed;
        });
        const auto prefix = QByteArray::fromHex("01040000");
        auto finish = [&] {
            m.d->pool.waitForDone();
            QCoreApplication::processEvents();
        };
        auto receive = [&](const QByteArray& packet) {
            m.receiveVideo(prefix + packet);
            finish();
        };
        receive(key);
        receive(delta);
        assert(frames == 2 && !requests);
        receive(gap);
        assert(frames == 2 && requests == 1 && !failures);
        receive(gap);
        assert(frames == 2 && requests == 1);
        receive(recovery);
        assert(frames == 3 && requests == 1);

        // Expire the cooldown without a sleep. A missing H.264 reference
        // requests another keyframe, never a codec downgrade.
        auto viewer = m.d->viewers.value(channel(1025, screenKind));
        viewer->lastRepair -= 1000;
        receive(QByteArray::fromHex("024b48323600090000000000000141e22001fe18"));
        assert(frames == 3 && requests == 2 && !failures);
        // A broken IDR (missing SPS/PPS) must be reported immediately, even
        // when the ordinary keyframe request was sent only moments ago.
        const auto badIdr = QByteArray::fromHex("024b483236010a0000000000000165b849");
        receive(badIdr);
        assert(requests == 3 && failures == 1);
        receive(badIdr);
        assert(requests == 3 && failures == 1 && frames == 3);
        receive(recovery);
        assert(frames == 4 && requests == 3);

        viewer->lastRepair -= 1000;
        m.receiveVideo(prefix + badIdr);
        m.removePeer(1025, screenKind);
        finish();
        assert(requests == 3); // Never repair a stream we stopped watching.
    }

    static void repairHost() {
        Media m;
        m.d->running = true;
        m.d->profile = screen::FullHD60;
        m.setScreenPeers(true, false, false, true, false, true);
        auto cast = m.d->prepare(screenKind);
        m.d->createSession(cast);
        QImage source(640, 360, QImage::Format_RGB32);
        source.fill(Qt::cyan);
        cast->sink->setVideoFrame(QVideoFrame(source));
        m.d->pumpScreen();
        m.repairScreen(true);
        assert(cast->announced && !cast->rejectH264 && !cast->busy);

        // Hold the first encode behind backpressure so this test does not
        // depend on the presence of a hardware encoder.
        m.setVideoBacklog([] { return 256 * 1024; });
        m.setScreenPeers(true, true, true, true, true, true);
        const auto version = cast->audienceVersion;
        assert(m.d->screenH264 && cast->draining && !cast->busy);
        m.repairScreen(false);
        assert(!cast->rejectH264 && cast->audienceVersion == version);
        m.repairScreen(true);
        assert(cast->rejectH264 && cast->audienceVersion != version);

        int sent = 0;
        QObject::connect(&m, &Media::videoOut, [&](const QByteArray& packet) {
            assert(screen::isVp8(packet) && screen::isKeyframe(packet));
            assert(!screen::VideoDecoder().decode(packet).isNull());
            ++sent;
        });
        m.setVideoBacklog({});
        m.d->pumpScreen();
        m.d->pool.waitForDone();
        QCoreApplication::processEvents();
        assert(sent == 1 && !cast->busy);
        cast->dueNs = 0;
        m.repairScreen(false); // A stationary source must still refresh.
        m.d->pool.waitForDone();
        QCoreApplication::processEvents();
        assert(sent == 2 && cast->rejectH264);
        m.stopVideo(screenKind);
        auto restarted = m.d->prepare(screenKind);
        assert(restarted && !restarted->rejectH264);
    }

    static void video() {
        screen::VideoEncoder enc;
        screen::VideoDecoder dec;
        const QSize hd(1920, 1080);
        QImage source(hd, QImage::Format_RGB32);
        source.fill(Qt::cyan);
        assert(enc.encode({}, 0, 0, false).isEmpty());
        auto key = enc.encode(source, 1, 0, false);
        assert(screen::isKeyframe(key) && key.size() <= screen::packetLimit);
        assert(dec.decode(key).size() == hd);
        auto delta = enc.encode(source, 17, 0, false);
        assert(screen::isVp8(delta) && !screen::isKeyframe(delta));
        assert(dec.decode(delta).size() == hd);
        // Lose one frame in transit. Never render a delta against a stale reference.
        assert(!enc.encode(source, 34, 0, false).isEmpty());
        const auto gap = enc.encode(source, 51, 0, false);
        assert(screen::isVp8(gap) && !screen::isKeyframe(gap) && dec.decode(gap).isNull());
        assert(dec.decode(delta).isNull());
        auto recovery = enc.encode(source, 68, 1, true);
        assert(screen::isKeyframe(recovery) && dec.decode(recovery).size() == hd);
        repairViewer(key, delta, gap, recovery);
        repairHost();
        auto bad = key;
        bad[5] = 0;
        assert(dec.decode(bad).isNull());
        bad = key;
        qToLittleEndian<quint16>(8192, bad.data() + screen::videoHeader + 6);
        assert(dec.decode(bad).isNull());
        assert(dec.decode(key.left(screen::videoHeader + 2)).isNull());
        assert(dec.decode(key + QByteArray(screen::packetLimit, 'x')).isNull());
        assert(dec.decode(key).size() == hd);
        // Resized input must leave black bars, not stale pixels from the previous screen.
        auto resized = enc.encode(source.copy(0, 0, 500, 700), 85, 2, false);
        assert(screen::isKeyframe(resized));
        auto shown = dec.decode(resized);
        assert(shown.size() == hd && qGray(shown.pixel(10, 540)) < 10 && qGray(shown.pixel(960, 540)) > 100);
        assert(screen::isKeyframe(enc.encode(source, 900, 0, false)));

        Media m;
        m.d->running = true;
        m.d->profile = screen::FullHD60;
        auto cast = m.d->prepare(screenKind);
        m.d->createSession(cast);
        cast->sink->setVideoFrame(QVideoFrame(source));
        qint64 backlog = 220 * 1024;
        m.setVideoBacklog([&] { return backlog; });
        m.setScreenPeers(true, false, false, true);
        m.d->pumpScreen();
        assert(cast->announced && !cast->busy);
        m.setScreenPeers(true, true, false, true);
        assert(cast->draining && !cast->busy && m.d->pressure == 1);
        backlog = 100 * 1024;
        m.d->pumpScreen();
        assert(!cast->busy);
        backlog = 0;
        m.d->pumpScreen();
        assert(cast->busy && !cast->draining);
        m.d->pool.waitForDone();
        QCoreApplication::processEvents();
        m.setScreenPeers(true, true, true, false);
        assert(!m.d->liveMode() && cast->refresh);
        m.stop();
        puts("VP8 1080p: gaps, key recovery, packet limits, resize, backpressure and fallback OK");
    }
    static void screenShare() {
        QImage still(1920, 1080, QImage::Format_RGB32);
        still.fill(QColor(21, 22, 30));
        for (int y = 16; y < still.height(); y += 25)
            for (int x = 20; x < still.width() - 40; x += 11)
                for (int row = 0; row < 12; ++row)
                    still.setPixel(x + row % 3, y + row, qRgb(200, 210, 230));

        screen::Encoder encoder;
        auto initial = encoder.encode(still, 0, screen::Auto, true, 0);
        assert(initial.resolution == still.size());
        assert(readJpeg(initial.packet.mid(1), screenKind).size() == still.size());
        auto repeated = encoder.encode(still, 60, screen::Auto, true, 0);
        assert(repeated.duplicate && repeated.packet == initial.packet);

        QImage changed(still.size(), still.format());
        changed.fill(Qt::cyan);
        auto moving = encoder.encode(changed, 100, screen::Auto, true, 0);
        assert(moving.resolution == QSize(1280, 720) && moving.interval == 33);
        auto settled = encoder.encode(changed, 450, screen::Auto, true, 0);
        assert(!settled.duplicate && settled.resolution == still.size());
        auto legacy = encoder.encode(changed, 500, screen::Auto, false, 0);
        assert(!legacy.duplicate && legacy.resolution == QSize(1280, 720));
        auto detail = encoder.encode(still, 600, screen::Detail, true, 0);
        assert(detail.resolution == still.size() && detail.interval >= 50);
        auto congested = encoder.encode(still, 700, screen::Detail, true, 2);
        assert(congested.resolution == QSize(800, 450));
        assert(encoder.encode(still, 800, screen::Economy, true, 0).interval >= 66);
        assert(encoder.encode({}, 900, screen::Auto, true, 0).packet.isEmpty());
        assert(screen::validProfile(9999) == screen::Auto);
        auto invalid = makeJpeg(QImage(1921, 200, QImage::Format_RGB32), screenKind);
        assert(readJpeg(invalid.mid(1), screenKind).isNull());

        // The first complete frame waits for the server to acknowledge /ws.
        Media m;
        m.d->running = true;
        m.setScreenPeers(true, false, false);
        auto c = m.d->prepare(screenKind);
        m.d->createSession(c);
        c->sink->setVideoFrame(QVideoFrame(still));
        int announced = 0, sent = 0;
        QSize size;
        QObject::connect(&m, &Media::videoState, [&](int kind, bool active) {
            if (active && kind == screenKind)
                ++announced;
        });
        QObject::connect(&m, &Media::videoOut, [&](QByteArray data) {
            ++sent;
            size = readJpeg(data.mid(1), screenKind).size();
        });
        auto capture = [&](qint64 now) {
            m.d->capture(screenKind, c, now);
            m.d->pool.waitForDone();
            QCoreApplication::processEvents();
        };
        capture(0);
        assert(announced == 1 && sent == 0);
        m.setScreenPeers(true, true, false);
        capture(50);
        assert(sent == 1 && size == still.size());
        capture(100);
        assert(sent == 1);
        m.setScreenPeers(false, true, true);
        capture(110);
        assert(sent == 2 && size == QSize(1280, 720));
        m.setScreenPeers(true, true, false);
        capture(200);
        assert(sent == 3 && size == still.size());
        m.videoCongested();
        assert(m.d->pressure == 1);
        m.stop();
        assert(!m.d->screenHD && !m.d->screenConfirmed);
        puts("Screen: motion, detail, congestion, stationary frames, startup, legacy mode OK");
    }
    static void run() {

        for (int hz : {8000, 16000, 22050, 24000, 44100, 48000, 88200, 96000}) {
            for (auto fmt :
                 {QAudioFormat::Int16, QAudioFormat::Int32, QAudioFormat::Float, QAudioFormat::UInt8}) {
                QAudioFormat f;
                f.setSampleRate(hz);
                f.setChannelCount(2);
                f.setSampleFormat(fmt);
                QByteArray rawAudio;
                for (int i = 0; i < hz; i++)
                    appendSample(rawAudio, f, .62f * std::sin(2 * 3.141592653589793 * 440 * i / hz));
                Media a, b;
                QBuffer input(&rawAudio);
                input.open(QIODevice::ReadOnly);
                a.d->running = b.d->running = true;
                a.d->inputFormat = f;
                b.d->outputFormat = f;
                a.d->microphone = &input;
                QByteArray pcm;
                int local = 0, remote = 0;
                QObject::connect(&a, &Media::speaking, [&](int id, bool on) {
                    assert(id == 0);
                    if (on)
                        local++;
                });
                QObject::connect(&b, &Media::speaking, [&](int id, bool on) {
                    assert(id == 1025);
                    if (on)
                        remote++;
                });
                QVector<QByteArray> packets;
                QObject::connect(&a, &Media::audioOut, [&](QByteArray data) {
                    assert(data.size() == 960);
                    pcm.append(data);
                    packets.append(QByteArray("\x01\x04\x00\x00", 4) + data);
                });
                a.d->collect();
                assert(pcm.size() == 48000);
                assert(packets.size() == 50);
                assert(local == 1);
                double rms = 0;
                int rising = 0, last = 0;
                for (int i = 0; i < 24000; i++) {
                    int sample = qFromLittleEndian<qint16>(pcm.constData() + 2 * i);
                    rms += double(sample) * sample / 32768 / 32768;
                    if (last <= 0 && sample > 0)
                        rising++;
                    last = sample;
                }
                rms = std::sqrt(rms / 24000);
                assert(rms > .40 && rms < .46);
                assert(std::abs(rising - 440) <= 1);
                b.receiveAudio(packets[0]);
                b.receiveAudio(packets[1]);
                b.receiveAudio(packets[2]);
                QByteArray output;
                for (int j = 0; j < 100; j++) {
                    if (j > 0 && j % 2 == 0 && j / 2 + 2 < packets.size())
                        b.receiveAudio(packets[j / 2 + 2]);
                    b.d->mix();
                    output.append(b.d->pending);
                    b.d->pending.clear();
                }
                assert(output.size() == rawAudio.size());
                assert(remote == 1);
                rms = 0;
                rising = last = 0;
                for (int i = 0; i < hz; i++) {
                    double sample = f.normalizedSampleValue(output.constData() + i * f.bytesPerFrame());
                    rms += sample * sample;
                    if (last <= 0 && sample > 0)
                        rising++;
                    last = sample > 0;
                }
                rms = std::sqrt(rms / hz);
                assert(rms > .37 && rms < .48);
                assert(std::abs(rising - 440) <= 1);
                b.setDeaf(true);
                b.receiveAudio(packets[0]);
                assert(b.d->talkers.isEmpty());
                b.setDeaf(false);
                for (const auto& p : packets)
                    b.receiveAudio(p);
                assert(b.d->talkers[1025].queue.size() <= 7 * 960);
                b.removePeer(1025);
                assert(b.d->talkers.isEmpty());
                a.setMuted(true);
                input.seek(0);
                a.d->collect();
                assert(pcm.size() == 48000);
            }
            printf("%d Hz x4 formats ok\n", hz);
        }
        Media v;
        v.d->running = true;
        int delivered = 0;
        QObject::connect(&v, &Media::frame, [&](int id, int kind, QImage image) {
            assert(id == 1025);
            assert(kind == 2);
            assert(image.size() == QSize(1280, 720));
            delivered++;
        });
        QImage large(1280, 720, QImage::Format_RGB32);
        large.fill(Qt::red);
        auto jpeg = makeJpeg(large, 2);
        assert(jpeg.size() > 500);
        assert(jpeg[0] == 2);
        assert(quint8(jpeg[1]) == 255 && quint8(jpeg[2]) == 216);
        assert(!readJpeg(jpeg.mid(1), 2).isNull());
        assert(readJpeg(jpeg.mid(1), 1).isNull());
        assert(readJpeg("not a jpeg", 2).isNull());
        QByteArray packet = QByteArray("\x01\x04\x00\x00", 4) + jpeg;
        for (int i = 0; i < 1000; i++)
            v.receiveVideo(packet);
        v.d->pool.waitForDone();
        QCoreApplication::processEvents();
        v.d->pool.waitForDone();
        QCoreApplication::processEvents();
        assert(delivered == 2);
        v.receiveVideo(packet);
        v.removePeer(1025, 2);
        v.d->pool.waitForDone();
        QCoreApplication::processEvents();
        assert(delivered == 2);
        v.receiveVideo(packet);
        v.stop();
        v.d->pool.waitForDone();
        QCoreApplication::processEvents();
        assert(delivered == 2);
        puts("JPEG header, limits, coalescing, cleanup passed.");
    }
};
int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    MediaTest::run();
    MediaTest::playbackBuffering();
    MediaTest::screenSound();
    MediaTest::screenShare();
    MediaTest::video();
    MediaTest::screenAudience(false);
    MediaTest::screenAudience(true);
    puts("Screen: no viewers, immediate join, static rejoin and stale frame cancellation OK");
}
