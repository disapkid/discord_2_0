#include <gtest/gtest.h>
#include <QCoreApplication>
#include <QImage>
#include <QObject>
#include <QString>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <random>
#include "application/media.hpp"
#include "application/detail/media_state.hpp"
#include "domain/window_filter.hpp"
#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <qt_windows.h>
#ifdef small
#undef small
#endif
#endif

struct MediaTest {
    static void downsampledStream() {
        Media m;
        auto& d = *m.d;
        d.running = true;
        d.outputFormat.setChannelCount(2);
        d.outputFormat.setSampleRate(16000);
        d.outputFormat.setSampleFormat(QAudioFormat::Float);
        m.setRtc(true);
        m.setStreamSource(7);
        m.setStreamVolume(100);
        QByteArray pcm(1920, Qt::Uninitialized);
        for (int i = 0; i < 480; ++i) {
            const double angle = 2 * 3.141592653589793 * i / 48000;
            qToLittleEndian<qint16>(qint16(16000 * std::sin(500 * angle)), pcm.data() + i * 4);
            qToLittleEndian<qint16>(qint16(16000 * std::sin(14000 * angle)), pcm.data() + i * 4 + 2);
        }
        m.receiveRtcAudio(7, true, pcm);
        d.mix();
        ASSERT_EQ(d.pending.size(), 160 * d.outputFormat.bytesPerFrame());
        double left = 0, right = 0;
        // A nearest-neighbour conversion would alias the right channel into a loud 2 kHz tone.
        for (int i = 16; i < 160; ++i) {
            const auto* frame = d.pending.constData() + i * d.outputFormat.bytesPerFrame();
            left += std::pow(d.outputFormat.normalizedSampleValue(frame), 2);
            right += std::pow(d.outputFormat.normalizedSampleValue(frame + sizeof(float)), 2);
        }
        EXPECT_NEAR(std::sqrt(left / 144), .345, .01);
        EXPECT_LT(std::sqrt(right / 144), .005);
        m.setDeaf(true);
        m.setDeaf(false);
        d.mix();
        EXPECT_EQ(d.pending, QByteArray(160 * d.outputFormat.bytesPerFrame(), 0));
    }

    static void streamFilterReset() {
        Media m;
        auto& d = *m.d;
        d.running = true;
        d.outputFormat.setChannelCount(2);
        d.outputFormat.setSampleRate(44100);
        d.outputFormat.setSampleFormat(QAudioFormat::Float);
        m.setRtc(true);
        m.setStreamSource(7);
        const QByteArray silence(d.outputFormat.bytesForDuration(10000), 0);
        auto play = [&](int source) {
            m.receiveRtcAudio(source, true, QByteArray(1920, 32));
            d.pending.clear();
            d.mix();
            EXPECT_NE(d.pending, silence);
            d.pending.clear();
        };
        play(7);
        m.setStreamSource(8);
        d.mix();
        EXPECT_EQ(d.pending, silence);
        play(8);
        m.setStreamVolume(0);
        d.mix();
        EXPECT_EQ(d.pending, silence);
    }

    static void fractionalCapture() {
        Media m;
        auto& d = *m.d;
        d.running = true;
        d.inputFormat.setChannelCount(2);
        d.inputFormat.setSampleRate(44100);
        d.inputFormat.setSampleFormat(QAudioFormat::Int16);
        d.startProcessing(false);
        ASSERT_TRUE(d.processing.enabled());
        QBuffer mic;
        ASSERT_TRUE(mic.open(QIODevice::ReadWrite));
        d.microphone = &mic;
        int packets = 0;
        QObject::connect(&m, &Media::audioOut, [&](QByteArray pcm) {
            EXPECT_EQ(pcm.size(), 960);
            ++packets;
        });
        const int bytes = d.inputFormat.bytesPerFrame() * 882;
        for (int n = 1; n <= 50; ++n) {
            // Split the last stereo frame across reads, including a partial Int16 sample.
            mic.buffer().append(QByteArray(bytes - 1, 1));
            d.collect();
            EXPECT_EQ(packets, n - 1);
            mic.buffer().append(char(1));
            d.collect();
            EXPECT_EQ(packets, n);
        }
    }

    static void processedMicrophone() {
        Media m;
        auto& d = *m.d;
        d.running = true;
        d.inputFormat.setChannelCount(1);
        d.inputFormat.setSampleRate(48000);
        d.inputFormat.setSampleFormat(QAudioFormat::Int16);
        d.outputFormat = d.inputFormat;
        d.startProcessing(true);
        ASSERT_TRUE(d.processing.enabled());
        QBuffer mic;
        ASSERT_TRUE(mic.open(QIODevice::ReadWrite));
        d.microphone = &mic;
        int sent = 0;
        QObject::connect(&m, &Media::audioOut, [&](QByteArray pcm) {
            EXPECT_EQ(pcm.size(), 960);
            ++sent;
        });
        auto feed = [&](int samples) {
            d.pending.clear();
            d.mix();
            mic.buffer().append(QByteArray(2 * samples, 1));
            d.collect();
        };
        feed(479);
        EXPECT_EQ(sent, 0);
        feed(481);
        EXPECT_EQ(sent, 1);
        feed(720);
        m.setMuted(true);
        feed(960);
        EXPECT_EQ(sent, 1);
        m.setMuted(false);
        ASSERT_TRUE(d.processing.enabled());
        feed(240);
        EXPECT_EQ(sent, 1);
        feed(720);
        EXPECT_EQ(sent, 2);
        m.applySettings(false, screen::Auto, 100);
        ASSERT_TRUE(d.processing.enabled());
        EXPECT_FALSE(d.suppressNoise);
        // With silent far-end audio, a local tone must survive the entire
        // render -> capture -> packet path, even with AEC and AGC enabled.
        double energy = 0;
        QObject::connect(&m, &Media::audioOut, [&](const QByteArray& pcm) {
            for (int i = 0; i < pcm.size(); i += 2) {
                const double x = qFromLittleEndian<qint16>(pcm.constData() + i) / 32768.;
                energy += x * x;
            }
        });
        QByteArray tone(960, 0);
        for (int i = 0; i < 480; ++i)
            qToLittleEndian<qint16>(qint16(7000 * std::sin(2 * 3.141592653589793 * i / 96)),
                                    tone.data() + 2 * i);
        for (int i = 0; i < 100; ++i) {
            d.pending.clear();
            d.mix();
            mic.buffer().append(tone);
            d.collect();
        }
        EXPECT_EQ(sent, 52);
        EXPECT_GT(energy, 1.);
        m.stop();
        EXPECT_FALSE(d.processing.enabled());
    }

    static void rtcPlayback() {
        Media m;
        m.d->running = true;
        m.d->outputFormat.setChannelCount(2);
        m.d->outputFormat.setSampleRate(48000);
        m.d->outputFormat.setSampleFormat(QAudioFormat::Float);
        m.setRtc(true);
        m.setStreamSource(8);
        auto left = [&] {
            m.d->pending.clear();
            m.d->mix();
            EXPECT_EQ(m.d->pending.size(), 480 * 2 * qsizetype(sizeof(float)));
            return m.d->outputFormat.normalizedSampleValue(m.d->pending.constData());
        };
        QByteArray tone(960, 0);
        for (int at = 0; at < 960; at += 2)
            qToLittleEndian<qint16>(4096, tone.data() + at);
        m.receiveRtcAudio(7, false, tone);
        EXPECT_FLOAT_EQ(left(), 0.375f); // decoded NetEq output is immediately playable
        EXPECT_FLOAT_EQ(left(), 0.f);
        m.setPeerVolume(7, 50);
        m.receiveRtcAudio(7, false, tone);
        EXPECT_FLOAT_EQ(left(), 0.1875f);
        m.receiveRtcAudio(7, true, tone + tone);
        EXPECT_FLOAT_EQ(left(), 0.f);
        m.receiveRtcAudio(8, true, tone + tone);
        EXPECT_GT(left(), 0.f);
        m.receiveRtcAudio(7, false, tone);
        m.receiveRtcAudio(8, true, tone + tone);
        m.setRtc(false);
        m.setRtc(true);
        EXPECT_FLOAT_EQ(left(), 0.f);
        m.setDeaf(true);
        m.receiveRtcAudio(7, false, tone);
        EXPECT_FLOAT_EQ(left(), 0.f);
    }
    static void rtcShare() {
        Media m;
        m.d->running = true;
        m.setRtc(true);
        m.d->profile = screen::FullHD60;
        auto cast = m.d->prepare(screenKind);
        m.d->createSession(cast);
        int rtc = 0, legacy = 0;
        QObject::connect(&m, &Media::rtcVideoOut, [&](int kind, QImage image) {
            EXPECT_EQ(kind, screenKind);
            EXPECT_EQ(image.size(), QSize(1920, 1080));
            ++rtc;
        });
        QObject::connect(&m, &Media::videoOut, [&] { ++legacy; });
        QImage frame(2560, 1440, QImage::Format_RGB32);
        frame.fill(Qt::red);
        cast->sink->setVideoFrame(QVideoFrame(frame));
        auto finish = [&] {
            m.d->pool.waitForDone();
            QCoreApplication::processEvents();
        };
        m.d->capture(screenKind, cast, 0);
        finish();
        EXPECT_TRUE(cast->announced);
        EXPECT_EQ(rtc, 0);
        m.setScreenPeers(true, true, true, true, true);
        finish();
        EXPECT_EQ(rtc, 1);
        m.setScreenPeers(true, true, true, true, true);
        m.setScreenPeers(true, true, false, true, false);
        finish();
        EXPECT_EQ(rtc, 1);
        EXPECT_EQ(legacy, 0);

        // DXGI desktop capture in Auto has the same 60 Hz budget as Full HD.
        m.d->nativeAuto = true;
        m.d->profile = screen::Auto;
        m.setScreenPeers(true, true, true, true, true);
        finish();
        EXPECT_EQ(rtc, 2);
        EXPECT_EQ(cast->next - cast->lastEncoded, 1000 / 60);
    }
    static void multichannelStreamFrames() {
        QByteArray ksa = QByteArray("\x07\0\0\0KSA1", 8) + QByteArray(DesktopAudio::pcmBytes, 1);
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
        ASSERT_EQ(multi.d->pending.size(), multi.d->outputFormat.bytesForDuration(10000));
        EXPECT_EQ(multi.d->pending.size() % multi.d->outputFormat.bytesPerFrame(), 0);
    }

    static void voiceGainAndPeerVolume() {
        // Soft limiter is linear below the knee and bounded for loud inputs.
        EXPECT_FLOAT_EQ(softLimit(0.5f), 0.5f);
        EXPECT_FLOAT_EQ(softLimit(-0.75f), -0.75f);
        EXPECT_GT(softLimit(2.0f), 0.95f);
        EXPECT_LT(softLimit(2.0f), 1.0f);
        EXPECT_FLOAT_EQ(softLimit(-2.0f), -softLimit(2.0f));
        EXPECT_FLOAT_EQ(softLimit(std::numeric_limits<float>::quiet_NaN()), 0.0f);

        auto makePacket = [](int id, float amp) {
            QByteArray data(4 + packetSize, Qt::Uninitialized);
            qToLittleEndian<qint32>(id, data.data());
            for (int i = 0; i < packetSize / 2; ++i) {
                const float s = amp * std::sin(2 * 3.141592653589793 * 440 * i / rate);
                qToLittleEndian<qint16>(qint16(std::clamp(s, -1.0f, 1.0f) * 32767), data.data() + 4 + 2 * i);
            }
            return data;
        };
        auto measureRms = [&](Media& m, int id, float amp) {
            const auto pkt = makePacket(id, amp);
            for (int i = 0; i < 3; ++i)
                m.receiveAudio(pkt);
            m.d->up = {};
            m.d->pending.clear();
            m.d->mix();
            double sumSq = 0;
            const int frames = m.d->pending.size() / m.d->outputFormat.bytesPerFrame();
            for (int i = 0; i < frames; ++i) {
                const double x = m.d->outputFormat.normalizedSampleValue(
                    m.d->pending.constData() + i * m.d->outputFormat.bytesPerFrame());
                EXPECT_LE(std::abs(x), 1.0);
                sumSq += x * x;
            }
            m.removePeer(id);
            return std::sqrt(sumSq / frames);
        };

        Media m;
        m.d->running = true;
        m.d->outputFormat.setSampleRate(48000);
        m.d->outputFormat.setChannelCount(2);
        m.d->outputFormat.setSampleFormat(QAudioFormat::Float);
        EXPECT_EQ(m.peerVolume(42), 100);
        m.setPeerVolume(42, -25);
        EXPECT_EQ(m.peerVolume(42), 0);
        m.setPeerVolume(42, 350);
        EXPECT_EQ(m.peerVolume(42), 200);
        m.setPeerVolume(42, 100);
        EXPECT_EQ(m.peerVolume(42), 100);

        // Quiet speech (0.08 amplitude) gets the default voiceGain boost cleanly.
        const double at100 = measureRms(m, 42, 0.08f);
        const double expected100 = 0.08 * voiceGain / std::sqrt(2.0);
        EXPECT_NEAR(at100, expected100, 0.015);

        m.setPeerVolume(42, 50);
        const double at50 = measureRms(m, 42, 0.08f);
        EXPECT_NEAR(at50, at100 * 0.5, 0.01);

        m.setPeerVolume(42, 200);
        const double at200 = measureRms(m, 42, 0.08f);
        EXPECT_NEAR(at200, at100 * 2.0, 0.02);

        // 0% silences audio while still reporting speaking activity on raw PCM.
        int spoke = 0;
        QObject::connect(&m, &Media::speaking, [&](int id, bool on) {
            if (id == 42 && on)
                ++spoke;
        });
        m.setPeerVolume(42, 0);
        const double at0 = measureRms(m, 42, 0.25f);
        EXPECT_DOUBLE_EQ(at0, 0.0);
        EXPECT_EQ(spoke, 1);

        // Loud peer at 200% stays bounded without wraparound.
        m.setPeerVolume(42, 200);
        const double loud200 = measureRms(m, 42, 0.60f);
        EXPECT_GT(loud200, 0.70);
        EXPECT_LE(loud200, 1.0);

        // Silent KSA1 stream audio must not double-limit loud voice in mono or stereo.
        const auto loudPkt = makePacket(42, 0.60f);
        const QByteArray silentKsa =
            QByteArray("\x07\0\0\0KSA1", 8) + QByteArray(DesktopAudio::pcmBytes, '\0');
        for (int channels : {1, 2}) {
            SCOPED_TRACE(channels);
            auto render = [&](bool withStream) {
                Media peer;
                peer.d->running = true;
                peer.d->outputFormat.setSampleRate(48000);
                peer.d->outputFormat.setChannelCount(channels);
                peer.d->outputFormat.setSampleFormat(QAudioFormat::Float);
                if (withStream) {
                    peer.setStreamSource(7);
                    peer.setStreamVolume(100);
                    for (int i = 0; i < 3; ++i)
                        peer.receiveAudio(silentKsa);
                }
                for (int i = 0; i < 3; ++i)
                    peer.receiveAudio(loudPkt);
                peer.d->mix();
                return peer.d->pending;
            };
            const auto plain = render(false);
            const auto withSilent = render(true);
            ASSERT_EQ(plain.size(), withSilent.size());
            EXPECT_EQ(plain, withSilent);
        }

        // Per-user volume survives peer leave/rejoin and stop(), cleared only explicitly.
        m.setPeerVolume(42, 150);
        m.removePeer(42);
        EXPECT_EQ(m.peerVolume(42), 150);
        m.stop();
        EXPECT_EQ(m.peerVolume(42), 150);
        m.clearPeerVolumes();
        EXPECT_EQ(m.peerVolume(42), 100);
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
        ASSERT_TRUE(input.takePacket().isEmpty());
        input.push(pcm.constData() + 140, int(pcm.size()) - 140);
        const QByteArray packet = input.takePacket();
        ASSERT_TRUE(packet == "KSA1" + pcm && input.takePacket().isEmpty());
        for (int i = 0; i < 15; ++i)
            input.push(pcm.constData(), int(pcm.size()));
        ASSERT_TRUE(input.pending.size() == 5 * DesktopAudio::pcmBytes);
        input.fail("test");
        ASSERT_TRUE(input.takePacket().isEmpty() && input.takeError() == "test");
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
        ASSERT_TRUE(d.stream.queue.isEmpty());
        m.setStreamVolume(50);
        for (int i = 0; i < 3; i++)
            m.receiveAudio(data);
        ASSERT_TRUE(d.talkers.isEmpty() && !d.stream.queue.isEmpty());
        d.mix();
        ASSERT_TRUE(d.pending.size() == 1920 && d.speakingUntil.isEmpty());
        for (int i = 0; i < d.pending.size(); i += 4) {
            ASSERT_TRUE(std::abs(qFromLittleEndian<qint16>(d.pending.constData() + i) - 6172) <= 1);
            ASSERT_TRUE(std::abs(qFromLittleEndian<qint16>(d.pending.constData() + i + 2) + 4070) <= 1);
        }
        m.setStreamVolume(0);
        m.receiveAudio(data);
        ASSERT_TRUE(d.stream.queue.isEmpty());
        m.setStreamVolume(100);
        m.receiveAudio(data);
        m.setDeaf(true);
        m.receiveAudio(data);
        ASSERT_TRUE(d.stream.queue.isEmpty());
        m.setDeaf(false);
        m.receiveAudio(data);
        ASSERT_TRUE(!d.stream.queue.isEmpty());
        m.setStreamSource(0);
        ASSERT_TRUE(d.stream.queue.isEmpty());
        puts("System audio isolation, PCM packet boundaries, stereo levels, mute and stop OK");
    }
    static void screenPreview() {
        Media m;
        m.d->running = true;
        auto cast = m.d->prepare(screenKind);
        m.d->createSession(cast);
        int previews = 0, sent = 0;
        QImage shown;
        QObject::connect(&m, &Media::screenPreview, [&](QImage image) {
            ++previews;
            shown = image;
        });
        QObject::connect(&m, &Media::videoOut, [&](const QByteArray&) { ++sent; });
        auto finish = [&] {
            m.d->pool.waitForDone();
            QCoreApplication::processEvents();
        };
        QImage source(1920, 1080, QImage::Format_RGB32);
        source.fill(Qt::green);
        cast->sink->setVideoFrame(QVideoFrame(source));
        // Disabled by the user: no local copies, even after the source is announced.
        m.d->capture(screenKind, cast, m.d->clock.elapsed());
        ASSERT_TRUE(cast->announced);
        m.d->previewScreen(cast, m.d->clock.elapsed());
        finish();
        EXPECT_EQ(previews, 0);
        // Without viewers the preview still updates, nothing is transmitted.
        m.setScreenPreview(true);
        m.d->previewScreen(cast, m.d->clock.elapsed());
        ASSERT_TRUE(cast->previewBusy);
        m.d->previewScreen(cast, m.d->clock.elapsed());
        finish();
        ASSERT_EQ(previews, 1);
        EXPECT_EQ(sent, 0);
        EXPECT_FALSE(cast->previewBusy);
        ASSERT_EQ(shown.size(), QSize(480, 270));
        EXPECT_GT(qGreen(shown.pixel(10, 10)), 200);
        // The rate is limited independently of the encoder.
        m.d->previewScreen(cast, cast->previewAt - 1);
        finish();
        EXPECT_EQ(previews, 1);
        m.d->previewScreen(cast, cast->previewAt);
        finish();
        EXPECT_EQ(previews, 2);
        // A result that finishes after the show stops is discarded.
        m.d->previewScreen(cast, cast->previewAt);
        m.stopVideo(screenKind);
        finish();
        EXPECT_EQ(previews, 2);
        EXPECT_EQ(sent, 0);
        m.stop();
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
                ASSERT_TRUE(screen::isKeyframe(packet));
                shown = screen::VideoDecoder().decode(packet);
            } else {
                shown = readJpeg(packet.mid(1), screenKind);
            }
            ASSERT_TRUE(!shown.isNull());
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
        ASSERT_TRUE(announced == 1 && !cast->busy);
        // Even a waiting viewer must not receive frames until the server confirms.
        m.setScreenPeers(true, false, true, vp8, true);
        pump();
        ASSERT_TRUE(!cast->busy);
        m.setScreenPeers(true, true, false, vp8, false);
        pump();
        finish();
        ASSERT_TRUE(announced == 1 && sent == 0 && !cast->busy && cast->lastEncoded < 0 && cast->dueNs == 0);

        // The source is stationary. Joining must schedule a frame without a capture notification.
        m.setScreenPeers(true, true, true, vp8, true);
        ASSERT_TRUE(cast->busy);
        finish();
        ASSERT_TRUE(sent == 1 && qRed(shown.pixel(10, 10)) > 200);
        m.setScreenPeers(true, true, false, vp8, false);
        pump();
        ASSERT_TRUE(!cast->busy);
        m.setScreenPeers(true, true, false, vp8, true);
        ASSERT_TRUE(cast->busy);
        finish();
        ASSERT_TRUE(sent == 2 && !cast->busy);

        // Leave and rejoin before the queued encoder result is delivered.
        m.setScreenPeers(true, true, true, vp8, true);
        ASSERT_TRUE(cast->busy);
        m.d->pool.waitForDone();
        m.setScreenPeers(true, true, false, vp8, false);
        source.fill(Qt::blue);
        cast->sink->setVideoFrame(QVideoFrame(source));
        m.setScreenPeers(true, true, true, vp8, true);
        QCoreApplication::processEvents();
        finish();
        ASSERT_TRUE(sent == 3 && qBlue(shown.pixel(10, 10)) > 200);
        m.setScreenPeers(true, true, true, vp8, true);
        ASSERT_TRUE(cast->busy);
        m.setScreenPeers(true, true, false, vp8, false);
        finish();
        pump();
        ASSERT_TRUE(sent == 3 && announced == 1 && !cast->busy && !m.d->screenWake.isActive());
        m.stop();
    }

    static void qtWindowRetainsLastValidFrame() {
        Media m;
        m.d->running = true;
        auto cast = m.d->prepare(screenKind);
        m.d->createSession(cast);
        cast->qtWindowCapture = true;

        QImage source(320, 180, QImage::Format_RGB32);
        source.fill(QColor(40, 180, 90));
        cast->sink->setVideoFrame(QVideoFrame(source));
        auto first = cast->currentFrame(0);
        ASSERT_TRUE(first.isValid());
        EXPECT_GT(qGreen(first.toImage().pixel(16, 16)), 150);

        // Brief invalid frames hold the last valid frame instead of turning black.
        cast->sink->setVideoFrame(QVideoFrame{});
        auto held1 = cast->currentFrame(1000);
        ASSERT_TRUE(held1.isValid());
        EXPECT_GT(qGreen(held1.toImage().pixel(16, 16)), 150);
        auto held2 = cast->currentFrame(5999);
        ASSERT_TRUE(held2.isValid());

        // Recovery before the timeout expires resets the failure streak.
        QImage recovered(320, 180, QImage::Format_RGB32);
        recovered.fill(QColor(30, 80, 210));
        cast->sink->setVideoFrame(QVideoFrame(recovered));
        auto live = cast->currentFrame(6000);
        ASSERT_TRUE(live.isValid());
        EXPECT_GT(qBlue(live.toImage().pixel(16, 16)), 180);

        // Continuous invalid frames past the 5s limit must stop substituting the cache
        // so stream.cpp can detect the dead source and raise a timeout error.
        cast->sink->setVideoFrame(QVideoFrame{});
        ASSERT_TRUE(cast->currentFrame(7000).isValid());
        ASSERT_TRUE(cast->currentFrame(11999).isValid());
        EXPECT_FALSE(cast->currentFrame(12000).isValid());

        // Pausing the source clears cached Qt window frames so a future viewer
        // never receives stale pre-pause imagery if the source later fails.
        cast->sink->setVideoFrame(QVideoFrame(recovered));
        ASSERT_TRUE(cast->currentFrame(13000).isValid());
        cast->pauseSource(true);
        cast->sink->setVideoFrame(QVideoFrame{});
        EXPECT_FALSE(cast->currentFrame(14000).isValid());
        m.stop();

        // Audience changes (with preview active OR with an existing viewer) must
        // never re-encode cached Qt frames while the sink is invalid, on either transport.
        auto verifyAudienceInvalidatesCache = [](bool useRtc, bool withPreview) {
            Media media;
            media.d->running = true;
            media.setRtc(useRtc);
            media.d->profile = screen::FullHD60;
            auto bcast = media.d->prepare(screenKind);
            media.d->createSession(bcast);
            bcast->qtWindowCapture = true;
            if (withPreview)
                media.setScreenPreview(true);

            int rtcOut = 0, wsOut = 0;
            QImage lastRtc;
            QObject::connect(&media, &Media::rtcVideoOut, [&](int kind, const QImage& img) {
                if (kind == screenKind && !img.isNull()) {
                    ++rtcOut;
                    lastRtc = img;
                }
            });
            QObject::connect(&media, &Media::videoOut, [&](const QByteArray& packet) {
                if (!packet.isEmpty())
                    ++wsOut;
            });

            auto pump = [&] {
                if (media.d->liveMode())
                    media.d->pumpScreen();
                else
                    media.d->capture(screenKind, bcast, media.d->clock.elapsed());
                media.d->pool.waitForDone();
                QCoreApplication::processEvents();
            };

            QImage oldImg(320, 180, QImage::Format_RGB32);
            oldImg.fill(QColor(210, 40, 40));
            bcast->sink->setVideoFrame(QVideoFrame(oldImg));
            pump();
            ASSERT_TRUE(bcast->announced);

            if (withPreview) {
                // Local preview keeps sourceNeeded() == true while nobody is subscribed.
                media.setScreenPeers(true, true, false, !useRtc, false);
                media.d->previewScreen(bcast, media.d->clock.elapsed() + 200);
                media.d->pool.waitForDone();
                QCoreApplication::processEvents();
                ASSERT_EQ(rtcOut, 0);
                ASSERT_EQ(wsOut, 0);
            } else {
                // Existing viewer receives the initial red frame.
                media.setScreenPeers(true, true, true, !useRtc, true);
                pump();
                ASSERT_EQ(useRtc ? rtcOut : wsOut, 1);
            }

            // Sink starts emitting invalid frames; then a new viewer subscribes.
            bcast->sink->setVideoFrame(QVideoFrame{});
            const int beforeNewViewer = useRtc ? rtcOut : wsOut;
            media.setScreenPeers(true, true, true, !useRtc, true);
            pump();
            EXPECT_EQ(useRtc ? rtcOut : wsOut, beforeNewViewer);
            EXPECT_EQ(useRtc ? wsOut : rtcOut, 0);

            // Once the sink recovers with a fresh green frame, delivery resumes.
            QImage freshImg(320, 180, QImage::Format_RGB32);
            freshImg.fill(QColor(30, 200, 70));
            bcast->sink->setVideoFrame(QVideoFrame(freshImg));
            bcast->next = 0;
            bcast->dueNs = 0;
            bcast->refresh = true;
            pump();
            EXPECT_EQ(useRtc ? rtcOut : wsOut, beforeNewViewer + 1);
            if (useRtc)
                EXPECT_GT(qGreen(lastRtc.pixel(16, 16)), 150);
            media.stop();
        };

        verifyAudienceInvalidatesCache(true, true);
        verifyAudienceInvalidatesCache(false, true);
        verifyAudienceInvalidatesCache(true, false);
        verifyAudienceInvalidatesCache(false, false);
    }

#ifdef Q_OS_WIN
    static LRESULT CALLBACK krugTestWindowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_PAINT) {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            RECT client{};
            GetClientRect(hwnd, &client);
            const auto color = static_cast<COLORREF>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            HBRUSH brush = CreateSolidBrush(color);
            FillRect(dc, &client, brush);
            DeleteObject(brush);
            if (color == RGB(40, 120, 220)) {
                HBRUSH marker = CreateSolidBrush(RGB(240, 220, 20));
                RECT rightEdge{std::max<LONG>(client.left, client.right - 24), client.top, client.right,
                               client.bottom};
                RECT bottomEdge{client.left, std::max<LONG>(client.top, client.bottom - 24), client.right,
                                client.bottom};
                FillRect(dc, &rightEdge, marker);
                FillRect(dc, &bottomEdge, marker);
                DeleteObject(marker);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    static void nativeWindowsFullCycle() {
        const wchar_t* clsName = L"KrugNativeCaptureTestWnd";
        WNDCLASSW wc{};
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = krugTestWindowProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = clsName;
        RegisterClassW(&wc);

        auto createColoredWindow = [&](const wchar_t* title, COLORREF color) {
            HWND w = CreateWindowExW(0, clsName, title, WS_OVERLAPPEDWINDOW, 40, 40, 240, 160, nullptr,
                                     nullptr, wc.hInstance, nullptr);
            if (w) {
                SetWindowLongPtrW(w, GWLP_USERDATA, static_cast<LONG_PTR>(color));
                ShowWindow(w, SW_SHOWNOACTIVATE);
                UpdateWindow(w);
            }
            return w;
        };

        auto pumpEvents = [] {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        };

        auto waitForNativeWindow = [&](HWND target, const QString& expectedTitle) {
            std::shared_ptr<void> found;
            QElapsedTimer timer;
            timer.start();
            while (!found && timer.elapsed() < 2000) {
                pumpEvents();
                for (const auto& entry : Media::nativeWindows()) {
                    if (entry.id == reinterpret_cast<quintptr>(target)) {
                        EXPECT_EQ(entry.title, expectedTitle);
                        found = entry.handle;
                        break;
                    }
                }
                if (!found)
                    Sleep(15);
            }
            return found;
        };

        HWND hwnd1 = createColoredWindow(L"Krug Native Capture Test", RGB(30, 200, 70));
        ASSERT_TRUE(hwnd1 != nullptr);
        auto handle1 = waitForNativeWindow(hwnd1, "Krug Native Capture Test");
        ASSERT_TRUE(handle1 != nullptr);

        Media m;
        m.setRtc(true);
        m.d->running = true;
        bool announced = false, stopped = false;
        QString errMsg;
        QImage received;
        int framesReceived = 0;
        QObject::connect(&m, &Media::videoState, [&](int kind, bool active) {
            if (kind == screenKind) {
                if (active)
                    announced = true;
                else
                    stopped = true;
            }
        });
        QObject::connect(&m, &Media::error, [&](const QString& msg) { errMsg = msg; });
        QObject::connect(&m, &Media::rtcVideoOut, [&](int kind, const QImage& img) {
            if (kind == screenKind && !img.isNull()) {
                received = img;
                ++framesReceived;
            }
        });

        auto cast = m.d->prepare(screenKind);
        ASSERT_TRUE(cast != nullptr);
        m.selectWindow(handle1, screen::FullHD60);

        QElapsedTimer wait;
        wait.start();
        while (!announced && wait.elapsed() < 5000) {
            pumpEvents();
            if (cast->sink && !cast->busy)
                m.d->capture(screenKind, cast, m.d->clock.elapsed());
        }
        ASSERT_TRUE(announced);

        // 1. Live capture delivers the green window surface.
        m.setScreenPeers(true, true, true, true, true, false);
        wait.restart();
        while (received.isNull() && wait.elapsed() < 5000) {
            pumpEvents();
            if (cast->sink && !cast->busy)
                m.d->capture(screenKind, cast, m.d->clock.elapsed());
        }
        ASSERT_FALSE(received.isNull());
        const QRgb greenPx = received.pixel(received.width() / 2, received.height() / 2);
        EXPECT_GT(qGreen(greenPx), 140);
        EXPECT_LT(qRed(greenPx), 90);

        // 2. Legitimate solid-black content must be delivered, not suppressed.
        SetWindowLongPtrW(hwnd1, GWLP_USERDATA, static_cast<LONG_PTR>(RGB(0, 0, 0)));
        InvalidateRect(hwnd1, nullptr, TRUE);
        UpdateWindow(hwnd1);
        const int beforeBlack = framesReceived;
        bool gotBlack = false;
        wait.restart();
        while (!gotBlack && wait.elapsed() < 5000) {
            pumpEvents();
            if (cast->sink && !cast->busy)
                m.d->capture(screenKind, cast, m.d->clock.elapsed());
            if (framesReceived > beforeBlack && !received.isNull()) {
                const QRgb px = received.pixel(received.width() / 2, received.height() / 2);
                if (qRed(px) < 20 && qGreen(px) < 20 && qBlue(px) < 20)
                    gotBlack = true;
            }
        }
        EXPECT_TRUE(gotBlack);

        // 2a. Enlarging the window without pausing must recreate the WGC pool
        // before publishing so no cropped frame (missing right/bottom edge markers)
        // is ever delivered.
        auto hasYellowMarker = [](const QImage& img) {
            if (img.width() < 40 || img.height() < 40)
                return false;
            auto isYellow = [](QRgb px) {
                return qRed(px) > 180 && qGreen(px) > 160 && qBlue(px) < 90;
            };
            bool rightFound = false, bottomFound = false;
            const int midY = img.height() / 2;
            for (int x = std::max(0, img.width() - 48); x < img.width(); ++x) {
                if (isYellow(img.pixel(x, midY))) {
                    rightFound = true;
                    break;
                }
            }
            const int midX = img.width() / 2;
            for (int y = std::max(0, img.height() - 48); y < img.height(); ++y) {
                if (isYellow(img.pixel(midX, y))) {
                    bottomFound = true;
                    break;
                }
            }
            return rightFound && bottomFound;
        };

        SetWindowLongPtrW(hwnd1, GWLP_USERDATA, static_cast<LONG_PTR>(RGB(40, 120, 220)));
        InvalidateRect(hwnd1, nullptr, TRUE);
        UpdateWindow(hwnd1);
        auto waitForColor = [&](auto matches) {
            const int startCount = framesReceived;
            bool matched = false;
            wait.restart();
            while (!matched && !stopped && wait.elapsed() < 5000) {
                pumpEvents();
                if (cast->sink && !cast->busy)
                    m.d->capture(screenKind, cast, m.d->clock.elapsed());
                if (framesReceived > startCount && !received.isNull()) {
                    const QRgb px = received.pixel(received.width() / 2, received.height() / 2);
                    if (matches(px))
                        matched = true;
                }
            }
            return matched;
        };
        EXPECT_TRUE(waitForColor([](QRgb px) { return qBlue(px) > 150 && qRed(px) < 100; }));
        EXPECT_TRUE(hasYellowMarker(received));

        int lastCheckedFrame = framesReceived;
        bool sawCroppedEnlarge = false;
        bool sawFullEnlarged = false;
        SetWindowPos(hwnd1, nullptr, 0, 0, 420, 280, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(hwnd1, nullptr, TRUE);
        UpdateWindow(hwnd1);
        wait.restart();
        while (!sawFullEnlarged && !stopped && wait.elapsed() < 5000) {
            pumpEvents();
            if (cast->sink && !cast->busy)
                m.d->capture(screenKind, cast, m.d->clock.elapsed());
            if (framesReceived > lastCheckedFrame && !received.isNull()) {
                lastCheckedFrame = framesReceived;
                if (!hasYellowMarker(received))
                    sawCroppedEnlarge = true;
                if (received.width() >= 380 && received.height() >= 240 && hasYellowMarker(received))
                    sawFullEnlarged = true;
            }
        }
        EXPECT_FALSE(sawCroppedEnlarge);
        EXPECT_TRUE(sawFullEnlarged);

        // 2b. Resizing while toggling pause/resume must not fail the active capture
        // with RO_E_CLOSED or out-of-order frames from a superseded frame pool.
        for (int i = 0; i < 3; ++i) {
            SetWindowPos(hwnd1, nullptr, 0, 0, 260 + i * 24, 170 + i * 16,
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            InvalidateRect(hwnd1, nullptr, TRUE);
            UpdateWindow(hwnd1);
            m.setScreenPeers(true, true, false, true, false, false);
            m.setScreenPeers(true, true, true, true, true, false);
            pumpEvents();
        }
        EXPECT_TRUE(waitForColor([](QRgb px) { return qBlue(px) > 150 && qRed(px) < 100; }));
        SetWindowLongPtrW(hwnd1, GWLP_USERDATA, static_cast<LONG_PTR>(RGB(220, 170, 30)));
        InvalidateRect(hwnd1, nullptr, TRUE);
        UpdateWindow(hwnd1);
        EXPECT_TRUE(waitForColor([](QRgb px) { return qRed(px) > 160 && qGreen(px) > 120 && qBlue(px) < 90; }));
        EXPECT_FALSE(stopped);
        EXPECT_TRUE(errMsg.isEmpty());

        // 2c. Minimizing the window keeps the broadcast alive for existing viewers,
        // blocks stale frames for a newly subscribed viewer on both transports even
        // if WGC emits no 0x0 frame, suspends the scheduler deadline, and restores cleanly.
        ShowWindow(hwnd1, SW_MINIMIZE);
        pumpEvents();
        const int beforeMinSub = framesReceived;
        m.setScreenPeers(true, true, true, true, true, false);
        EXPECT_TRUE(cast->sourceSuspended());
        {
            std::lock_guard<std::mutex> lock(cast->frameLock);
            EXPECT_TRUE(cast->latest.isNull());
        }
        cast->deadline = m.d->clock.elapsed() - 1;
        m.d->capture(screenKind, cast, m.d->clock.elapsed());
        pumpEvents();
        EXPECT_FALSE(stopped);
        EXPECT_EQ(framesReceived, beforeMinSub);
        EXPECT_GT(cast->deadline, m.d->clock.elapsed());

        // Also verify WebSocket liveMode (pumpScreen) suspends deadline without sending stale frames.
        int wsOutWhileMin = 0;
        auto wsConn = QObject::connect(&m, &Media::videoOut, [&](const QByteArray& packet) {
            if (!packet.isEmpty())
                ++wsOutWhileMin;
        });
        m.setRtc(false);
        cast->deadline = m.d->clock.elapsed() - 1;
        m.d->pumpScreen();
        m.d->pool.waitForDone();
        pumpEvents();
        EXPECT_FALSE(stopped);
        EXPECT_EQ(wsOutWhileMin, 0);
        EXPECT_GT(cast->deadline, m.d->clock.elapsed());
        QObject::disconnect(wsConn);
        m.setRtc(true);

        // Change window content while minimized, then restore: reopening the WGC
        // pool must deliver the updated cyan content across both transports.
        SetWindowLongPtrW(hwnd1, GWLP_USERDATA, static_cast<LONG_PTR>(RGB(30, 190, 180)));
        ShowWindow(hwnd1, SW_RESTORE);
        InvalidateRect(hwnd1, nullptr, TRUE);
        UpdateWindow(hwnd1);
        EXPECT_TRUE(waitForColor([](QRgb px) { return qGreen(px) > 140 && qBlue(px) > 130 && qRed(px) < 90; }));
        EXPECT_FALSE(cast->sourceSuspended());

        int wsOutAfterRestore = 0;
        auto wsAfterRestoreConn = QObject::connect(&m, &Media::videoOut, [&](const QByteArray& packet) {
            if (!packet.isEmpty())
                ++wsOutAfterRestore;
        });
        m.setRtc(false);
        wait.restart();
        while (wsOutAfterRestore == 0 && !stopped && wait.elapsed() < 5000) {
            pumpEvents();
            m.d->pumpScreen();
        }
        m.d->pool.waitForDone();
        pumpEvents();
        EXPECT_GT(wsOutAfterRestore, 0);
        QObject::disconnect(wsAfterRestoreConn);
        m.setRtc(true);

        EXPECT_FALSE(stopped);
        EXPECT_TRUE(errMsg.isEmpty());

        // 3. Pausing clears cached frames; closing hwnd1 and immediately creating a
        // same-class/same-thread replacement window must stop the stream without
        // emitting stale pre-pause imagery or frames from the replacement window.
        m.setScreenPeers(true, true, false, true, false, false);
        {
            std::lock_guard<std::mutex> lock(cast->frameLock);
            EXPECT_TRUE(cast->latest.isNull());
        }
        const int framesBeforeClose = framesReceived;
        DestroyWindow(hwnd1);
        HWND hwnd2 = createColoredWindow(L"Krug Replacement Window", RGB(220, 20, 20));
        ASSERT_TRUE(hwnd2 != nullptr);

        wait.restart();
        while (!stopped && wait.elapsed() < 1500)
            pumpEvents();
        if (!stopped) {
            m.setScreenPeers(true, true, true, true, true, false);
            wait.restart();
            while (!stopped && wait.elapsed() < 3000) {
                pumpEvents();
                if (cast->sink && !cast->busy)
                    m.d->capture(screenKind, cast, m.d->clock.elapsed());
            }
        }
        EXPECT_TRUE(stopped);
        EXPECT_FALSE(errMsg.isEmpty());
        EXPECT_EQ(framesReceived, framesBeforeClose);

        // 4. Selecting a freshly enumerated handle whose window was destroyed before
        // confirmation (while a same-class/same-thread replacement exists) must fail
        // closed without emitting any frames.
        HWND hwnd3 = createColoredWindow(L"Krug Closed Before Confirm", RGB(200, 180, 30));
        ASSERT_TRUE(hwnd3 != nullptr);
        auto handle3 = waitForNativeWindow(hwnd3, "Krug Closed Before Confirm");
        ASSERT_TRUE(handle3 != nullptr);
        DestroyWindow(hwnd3);
        HWND hwnd4 = createColoredWindow(L"Krug Replacement Before Confirm", RGB(220, 20, 20));
        ASSERT_TRUE(hwnd4 != nullptr);
        pumpEvents();

        stopped = false;
        errMsg.clear();
        auto cast2 = m.d->prepare(screenKind);
        ASSERT_TRUE(cast2 != nullptr);
        m.selectWindow(handle3, screen::FullHD60);
        wait.restart();
        while (!stopped && wait.elapsed() < 3000) {
            pumpEvents();
            if (cast2->sink && !cast2->busy)
                m.d->capture(screenKind, cast2, m.d->clock.elapsed());
        }
        EXPECT_TRUE(stopped);
        EXPECT_FALSE(errMsg.isEmpty());
        EXPECT_EQ(cast2->captured.load(), 0);
        EXPECT_FALSE(cast2->announced);
        EXPECT_EQ(framesReceived, framesBeforeClose);

        // 5. Selecting an already-minimized window must suspend the startup deadline
        // before announcement across both WebRTC and WebSocket transports, then
        // announce and stream once the window is restored.
        HWND hwnd5 = createColoredWindow(L"Krug Initially Minimized Window", RGB(180, 40, 200));
        ASSERT_TRUE(hwnd5 != nullptr);
        pumpEvents();
        ShowWindow(hwnd5, SW_MINIMIZE);
        pumpEvents();
        auto handle5 = waitForNativeWindow(hwnd5, "Krug Initially Minimized Window");
        ASSERT_TRUE(handle5 != nullptr);

        announced = false;
        stopped = false;
        errMsg.clear();
        received = {};
        const int beforeInitMinFrames = framesReceived;
        int wsPacketsAfterRestore = 0;
        auto wsRestoreConn = QObject::connect(&m, &Media::videoOut, [&](const QByteArray& packet) {
            if (!packet.isEmpty())
                ++wsPacketsAfterRestore;
        });

        m.setRtc(true);
        auto cast3 = m.d->prepare(screenKind);
        ASSERT_TRUE(cast3 != nullptr);
        m.selectWindow(handle5, screen::FullHD60);
        pumpEvents();
        EXPECT_FALSE(announced);
        EXPECT_FALSE(stopped);
        EXPECT_TRUE(cast3->sourceSuspended());

        // Exceed the 10-second startup deadline on WebRTC while still minimized.
        cast3->deadline = m.d->clock.elapsed() - 1;
        m.d->capture(screenKind, cast3, m.d->clock.elapsed());
        pumpEvents();
        EXPECT_FALSE(stopped);
        EXPECT_FALSE(announced);
        EXPECT_TRUE(errMsg.isEmpty());
        EXPECT_GT(cast3->deadline, m.d->clock.elapsed());

        // Exceed the 10-second startup deadline on WebSocket liveMode while still minimized.
        m.setRtc(false);
        m.d->screenHD = true;
        m.d->screenVP8 = true;
        cast3->deadline = m.d->clock.elapsed() - 1;
        m.d->pumpScreen();
        m.d->pool.waitForDone();
        pumpEvents();
        EXPECT_FALSE(stopped);
        EXPECT_FALSE(announced);
        EXPECT_TRUE(errMsg.isEmpty());
        EXPECT_EQ(wsPacketsAfterRestore, 0);
        EXPECT_GT(cast3->deadline, m.d->clock.elapsed());

        // Restore the window: WebSocket liveMode must announce and emit real packets.
        ShowWindow(hwnd5, SW_RESTORE);
        InvalidateRect(hwnd5, nullptr, TRUE);
        UpdateWindow(hwnd5);
        wait.restart();
        while (!announced && !stopped && wait.elapsed() < 5000) {
            pumpEvents();
            m.d->pumpScreen();
        }
        EXPECT_TRUE(announced);
        EXPECT_FALSE(stopped);
        EXPECT_FALSE(cast3->sourceSuspended());
        EXPECT_TRUE(errMsg.isEmpty());

        m.setScreenPeers(true, true, true, true, true, false);
        wait.restart();
        while (wsPacketsAfterRestore == 0 && !stopped && wait.elapsed() < 5000) {
            pumpEvents();
            m.d->pumpScreen();
        }
        m.d->pool.waitForDone();
        pumpEvents();
        EXPECT_GT(wsPacketsAfterRestore, 0);
        QObject::disconnect(wsRestoreConn);

        // Switch to WebRTC and confirm the restored purple window renders cleanly.
        m.setRtc(true);
        wait.restart();
        bool sawPurple = false;
        while (!sawPurple && !stopped && wait.elapsed() < 5000) {
            pumpEvents();
            if (cast3->sink && !cast3->busy)
                m.d->capture(screenKind, cast3, m.d->clock.elapsed());
            if (framesReceived > beforeInitMinFrames && !received.isNull()) {
                const QRgb px = received.pixel(received.width() / 2, received.height() / 2);
                if (qRed(px) > 130 && qBlue(px) > 140 && qGreen(px) < 90)
                    sawPurple = true;
            }
        }
        EXPECT_TRUE(sawPurple);
        EXPECT_FALSE(stopped);
        EXPECT_TRUE(errMsg.isEmpty());

        m.stopVideo(screenKind);
        DestroyWindow(hwnd5);

        // 6. Regular desktop windows with genuine titles like "Window 0x1234" or
        // "Program Manager" must be enumerated and capturable, while untitled helper
        // windows and the real Windows shell window remain excluded.
        HWND hwndUntitled = createColoredWindow(L"", RGB(200, 200, 200));
        HWND hwndHexTitle = createColoredWindow(L"Window 0x1234", RGB(30, 200, 70));
        HWND hwndProgTitle = createColoredWindow(L"Program Manager", RGB(20, 100, 220));
        ASSERT_TRUE(hwndUntitled != nullptr);
        ASSERT_TRUE(hwndHexTitle != nullptr);
        ASSERT_TRUE(hwndProgTitle != nullptr);

        auto handleHex = waitForNativeWindow(hwndHexTitle, "Window 0x1234");
        auto handleProg = waitForNativeWindow(hwndProgTitle, "Program Manager");
        ASSERT_TRUE(handleHex != nullptr);
        ASSERT_TRUE(handleProg != nullptr);

        const quintptr untitledId = reinterpret_cast<quintptr>(hwndUntitled);
        const quintptr shellId = reinterpret_cast<quintptr>(GetShellWindow());
        for (const auto& entry : Media::nativeWindows()) {
            EXPECT_NE(entry.id, untitledId);
            if (shellId != 0)
                EXPECT_NE(entry.id, shellId);
        }

        auto verifyCaptureTitle = [&](const std::shared_ptr<void>& handle, auto matchesColor) {
            announced = false;
            stopped = false;
            errMsg.clear();
            received = {};
            const int startFrames = framesReceived;
            m.setRtc(true);
            auto c = m.d->prepare(screenKind);
            ASSERT_TRUE(c != nullptr);
            m.selectWindow(handle, screen::FullHD60);
            wait.restart();
            while (!announced && !stopped && wait.elapsed() < 5000) {
                pumpEvents();
                if (c->sink && !c->busy)
                    m.d->capture(screenKind, c, m.d->clock.elapsed());
            }
            EXPECT_TRUE(announced);
            EXPECT_FALSE(stopped);
            EXPECT_TRUE(errMsg.isEmpty());
            m.setScreenPeers(true, true, true, true, true, false);
            bool gotExpected = false;
            wait.restart();
            while (!gotExpected && !stopped && wait.elapsed() < 5000) {
                pumpEvents();
                if (c->sink && !c->busy)
                    m.d->capture(screenKind, c, m.d->clock.elapsed());
                if (framesReceived > startFrames && !received.isNull())
                    gotExpected = matchesColor(received.pixel(received.width() / 2, received.height() / 2));
            }
            EXPECT_TRUE(gotExpected);
            EXPECT_FALSE(stopped);
            EXPECT_TRUE(errMsg.isEmpty());
            m.stopVideo(screenKind);
        };

        verifyCaptureTitle(handleHex, [](QRgb px) { return qGreen(px) > 140 && qRed(px) < 90; });
        verifyCaptureTitle(handleProg, [](QRgb px) { return qBlue(px) > 150 && qRed(px) < 90; });

        DestroyWindow(hwndProgTitle);
        DestroyWindow(hwndHexTitle);
        DestroyWindow(hwndUntitled);
        DestroyWindow(hwnd4);
        DestroyWindow(hwnd2);
        m.stop();
        UnregisterClassW(clsName, wc.hInstance);
    }
#endif

    static void repairViewer(const QByteArray& key, const QByteArray& delta, const QByteArray& gap,
                             const QByteArray& recovery) {
        Media m;
        m.d->running = true;
        int frames = 0, requests = 0, failures = 0;
        QObject::connect(&m, &Media::frame, [&](int id, int kind, const QImage& image) {
            ASSERT_TRUE(id == 1025 && kind == screenKind && !image.isNull());
            ++frames;
        });
        QObject::connect(&m, &Media::needKeyframe, [&](int id, bool h264Failed) {
            ASSERT_TRUE(id == 1025);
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
        ASSERT_TRUE(frames == 2 && !requests);
        receive(gap);
        ASSERT_TRUE(frames == 2 && requests == 1 && !failures);
        receive(gap);
        ASSERT_TRUE(frames == 2 && requests == 1);
        receive(recovery);
        ASSERT_TRUE(frames == 3 && requests == 1);

        // Expire the cooldown without a sleep. A missing H.264 reference
        // requests another keyframe, never a codec downgrade.
        auto viewer = m.d->viewers.value(channel(1025, screenKind));
        viewer->lastRepair -= 1000;
        receive(QByteArray::fromHex("024b48323600090000000000000141e22001fe18"));
        ASSERT_TRUE(frames == 3 && requests == 2 && !failures);
        // A broken IDR (missing SPS/PPS) must be reported immediately, even
        // when the ordinary keyframe request was sent only moments ago.
        const auto badIdr = QByteArray::fromHex("024b483236010a0000000000000165b849");
        receive(badIdr);
        ASSERT_TRUE(requests == 3 && failures == 1);
        receive(badIdr);
        ASSERT_TRUE(requests == 3 && failures == 1 && frames == 3);
        receive(recovery);
        ASSERT_TRUE(frames == 4 && requests == 3);

        viewer->lastRepair -= 1000;
        m.receiveVideo(prefix + badIdr);
        m.removePeer(1025, screenKind);
        finish();
        ASSERT_TRUE(requests == 3); // Never repair a stream we stopped watching.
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
        ASSERT_TRUE(cast->announced && !cast->rejectH264 && !cast->busy);

        // Hold the first encode behind backpressure so this test does not
        // depend on the presence of a hardware encoder.
        m.setVideoBacklog([] { return 256 * 1024; });
        m.setScreenPeers(true, true, true, true, true, true);
        const auto version = cast->audienceVersion;
        ASSERT_TRUE(m.d->screenH264 && cast->draining && !cast->busy);
        m.repairScreen(false);
        ASSERT_TRUE(!cast->rejectH264 && cast->audienceVersion == version);
        m.repairScreen(true);
        ASSERT_TRUE(cast->rejectH264 && cast->audienceVersion != version);

        int sent = 0;
        QObject::connect(&m, &Media::videoOut, [&](const QByteArray& packet) {
            ASSERT_TRUE(screen::isVp8(packet) && screen::isKeyframe(packet));
            ASSERT_TRUE(!screen::VideoDecoder().decode(packet).isNull());
            ++sent;
        });
        m.setVideoBacklog({});
        m.d->pumpScreen();
        m.d->pool.waitForDone();
        QCoreApplication::processEvents();
        ASSERT_TRUE(sent == 1 && !cast->busy);
        cast->dueNs = 0;
        m.repairScreen(false); // A stationary source must still refresh.
        m.d->pool.waitForDone();
        QCoreApplication::processEvents();
        ASSERT_TRUE(sent == 2 && cast->rejectH264);
        m.stopVideo(screenKind);
        auto restarted = m.d->prepare(screenKind);
        ASSERT_TRUE(restarted && !restarted->rejectH264);
    }

    static void video() {
        screen::VideoEncoder enc;
        screen::VideoDecoder dec;
        const QSize hd(1920, 1080);
        QImage source(hd, QImage::Format_RGB32);
        source.fill(Qt::cyan);
        ASSERT_TRUE(enc.encode({}, 0, 0, false).isEmpty());
        auto key = enc.encode(source, 1, 0, false);
        ASSERT_TRUE(screen::isKeyframe(key) && key.size() <= screen::packetLimit);
        ASSERT_TRUE(dec.decode(key).size() == hd);
        auto delta = enc.encode(source, 17, 0, false);
        ASSERT_TRUE(screen::isVp8(delta) && !screen::isKeyframe(delta));
        ASSERT_TRUE(dec.decode(delta).size() == hd);
        // Lose one frame in transit. Never render a delta against a stale reference.
        ASSERT_TRUE(!enc.encode(source, 34, 0, false).isEmpty());
        const auto gap = enc.encode(source, 51, 0, false);
        ASSERT_TRUE(screen::isVp8(gap) && !screen::isKeyframe(gap) && dec.decode(gap).isNull());
        ASSERT_TRUE(dec.decode(delta).isNull());
        auto recovery = enc.encode(source, 68, 1, true);
        ASSERT_TRUE(screen::isKeyframe(recovery) && dec.decode(recovery).size() == hd);
        repairViewer(key, delta, gap, recovery);

        auto bad = key;
        bad[5] = 0;
        ASSERT_TRUE(dec.decode(bad).isNull());
        bad = key;
        qToLittleEndian<quint16>(8192, bad.data() + screen::videoHeader + 6);
        ASSERT_TRUE(dec.decode(bad).isNull());
        ASSERT_TRUE(dec.decode(key.left(screen::videoHeader + 2)).isNull());
        ASSERT_TRUE(dec.decode(key + QByteArray(screen::packetLimit, 'x')).isNull());
        ASSERT_TRUE(dec.decode(key).size() == hd);
        // Resized input must leave black bars, not stale pixels from the previous screen.
        auto resized = enc.encode(source.copy(0, 0, 500, 700), 85, 2, false);
        ASSERT_TRUE(screen::isKeyframe(resized));
        auto shown = dec.decode(resized);
        ASSERT_TRUE(shown.size() == hd && qGray(shown.pixel(10, 540)) < 10 &&
                    qGray(shown.pixel(960, 540)) > 100);
        ASSERT_TRUE(screen::isKeyframe(enc.encode(source, 900, 0, false)));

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
        ASSERT_TRUE(cast->announced && !cast->busy);
        m.setScreenPeers(true, true, false, true);
        ASSERT_TRUE(cast->draining && !cast->busy && m.d->pressure == 1);
        backlog = 100 * 1024;
        m.d->pumpScreen();
        ASSERT_TRUE(!cast->busy);
        backlog = 0;
        m.d->pumpScreen();
        ASSERT_TRUE(cast->busy && !cast->draining);
        m.d->pool.waitForDone();
        QCoreApplication::processEvents();
        m.setScreenPeers(true, true, true, false);
        ASSERT_TRUE(!m.d->liveMode() && cast->refresh);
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
        ASSERT_TRUE(initial.resolution == still.size());
        ASSERT_TRUE(readJpeg(initial.packet.mid(1), screenKind).size() == still.size());
        auto repeated = encoder.encode(still, 60, screen::Auto, true, 0);
        ASSERT_TRUE(repeated.duplicate && repeated.packet == initial.packet);

        QImage changed(still.size(), still.format());
        changed.fill(Qt::cyan);
        auto moving = encoder.encode(changed, 100, screen::Auto, true, 0);
        ASSERT_TRUE(moving.resolution == QSize(1280, 720) && moving.interval == 33);
        auto settled = encoder.encode(changed, 450, screen::Auto, true, 0);
        ASSERT_TRUE(!settled.duplicate && settled.resolution == still.size());
        auto legacy = encoder.encode(changed, 500, screen::Auto, false, 0);
        ASSERT_TRUE(!legacy.duplicate && legacy.resolution == QSize(1280, 720));
        auto detail = encoder.encode(still, 600, screen::Detail, true, 0);
        ASSERT_TRUE(detail.resolution == still.size() && detail.interval >= 50);
        auto congested = encoder.encode(still, 700, screen::Detail, true, 2);
        ASSERT_TRUE(congested.resolution == QSize(800, 450));
        ASSERT_TRUE(encoder.encode(still, 800, screen::Economy, true, 0).interval >= 66);
        ASSERT_TRUE(encoder.encode({}, 900, screen::Auto, true, 0).packet.isEmpty());
        ASSERT_TRUE(screen::validProfile(9999) == screen::Auto);
        auto invalid = makeJpeg(QImage(1921, 200, QImage::Format_RGB32), screenKind);
        ASSERT_TRUE(readJpeg(invalid.mid(1), screenKind).isNull());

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
        ASSERT_TRUE(announced == 1 && sent == 0);
        m.setScreenPeers(true, true, false);
        capture(50);
        ASSERT_TRUE(sent == 1 && size == still.size());
        capture(100);
        ASSERT_TRUE(sent == 1);
        m.setScreenPeers(false, true, true);
        capture(110);
        ASSERT_TRUE(sent == 2 && size == QSize(1280, 720));
        m.setScreenPeers(true, true, false);
        capture(200);
        ASSERT_TRUE(sent == 3 && size == still.size());
        m.videoCongested();
        ASSERT_TRUE(m.d->pressure == 1);
        m.stop();
        ASSERT_TRUE(!m.d->screenHD && !m.d->screenConfirmed);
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
                    ASSERT_TRUE(id == 0);
                    if (on)
                        local++;
                });
                QObject::connect(&b, &Media::speaking, [&](int id, bool on) {
                    ASSERT_TRUE(id == 1025);
                    if (on)
                        remote++;
                });
                QVector<QByteArray> packets;
                QObject::connect(&a, &Media::audioOut, [&](QByteArray data) {
                    ASSERT_TRUE(data.size() == 960);
                    pcm.append(data);
                    packets.append(QByteArray("\x01\x04\x00\x00", 4) + data);
                });
                a.d->collect();
                ASSERT_TRUE(pcm.size() == 48000);
                ASSERT_TRUE(packets.size() == 50);
                ASSERT_TRUE(local == 1);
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
                ASSERT_TRUE(rms > .40 && rms < .46);
                ASSERT_TRUE(std::abs(rising - 440) <= 1);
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
                ASSERT_TRUE(output.size() == rawAudio.size());
                ASSERT_TRUE(remote == 1);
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
                ASSERT_TRUE(rms > .65 && rms <= 1.0);
                ASSERT_TRUE(std::abs(rising - 440) <= 1);
                b.setDeaf(true);
                b.receiveAudio(packets[0]);
                ASSERT_TRUE(b.d->talkers.isEmpty());
                b.setDeaf(false);
                for (const auto& p : packets)
                    b.receiveAudio(p);
                ASSERT_TRUE(b.d->talkers[1025].queue.size() <= 7 * 960);
                b.removePeer(1025);
                ASSERT_TRUE(b.d->talkers.isEmpty());
                a.setMuted(true);
                input.seek(0);
                a.d->collect();
                ASSERT_TRUE(pcm.size() == 48000);
            }
            printf("%d Hz x4 formats ok\n", hz);
        }
        Media v;
        v.d->running = true;
        int delivered = 0;
        QObject::connect(&v, &Media::frame, [&](int id, int kind, QImage image) {
            ASSERT_TRUE(id == 1025);
            ASSERT_TRUE(kind == 2);
            ASSERT_TRUE(image.size() == QSize(1280, 720));
            delivered++;
        });
        QImage large(1280, 720, QImage::Format_RGB32);
        large.fill(Qt::red);
        auto jpeg = makeJpeg(large, 2);
        ASSERT_TRUE(jpeg.size() > 500);
        ASSERT_TRUE(jpeg[0] == 2);
        ASSERT_TRUE(quint8(jpeg[1]) == 255 && quint8(jpeg[2]) == 216);
        ASSERT_TRUE(!readJpeg(jpeg.mid(1), 2).isNull());
        ASSERT_TRUE(readJpeg(jpeg.mid(1), 1).isNull());
        ASSERT_TRUE(readJpeg("not a jpeg", 2).isNull());
        QByteArray packet = QByteArray("\x01\x04\x00\x00", 4) + jpeg;
        for (int i = 0; i < 1000; i++)
            v.receiveVideo(packet);
        v.d->pool.waitForDone();
        QCoreApplication::processEvents();
        v.d->pool.waitForDone();
        QCoreApplication::processEvents();
        ASSERT_TRUE(delivered == 2);
        v.receiveVideo(packet);
        v.removePeer(1025, 2);
        v.d->pool.waitForDone();
        QCoreApplication::processEvents();
        ASSERT_TRUE(delivered == 2);
        v.receiveVideo(packet);
        v.stop();
        v.d->pool.waitForDone();
        QCoreApplication::processEvents();
        ASSERT_TRUE(delivered == 2);
        puts("JPEG header, limits, coalescing, cleanup passed.");
    }
};

TEST(MediaPipeline, PlaybackTarget) {
    QAudioFormat stereo;
    stereo.setSampleRate(48000);
    stereo.setChannelCount(2);
    stereo.setSampleFormat(QAudioFormat::Float);
    const qsizetype frame = stereo.bytesPerFrame();
    const qsizetype capacity = stereo.bytesForDuration(160000);
    const qsizetype defaultTarget = playbackTarget(stereo, capacity, 0);
    EXPECT_EQ(defaultTarget % frame, 0);
#ifdef Q_OS_LINUX
    // Default Linux target must exceed two 1024-frame PipeWire quanta (~42.7 ms).
    EXPECT_GE(defaultTarget, 2 * 1024 * frame);
#else
    EXPECT_GE(defaultTarget, stereo.bytesForDuration(20000));
#endif

    const qsizetype tick = stereo.bytesForDuration(10000);
    for (int period : {1024, 2048}) {
        const auto target = playbackTarget(stereo, capacity, period);
        EXPECT_EQ(target % frame, 0);
        EXPECT_GE(target, 2 * period * frame + tick);
        EXPECT_LE(target, capacity - tick);
    }
    // A sink that can fit one tick must not stop refilling below that tick.
    for (int ms : {5, 10, 11, 15, 19, 20}) {
        SCOPED_TRACE(ms);
        const qsizetype small = stereo.bytesForDuration(ms * 1000);
        const auto target = playbackTarget(stereo, small, 240);
        EXPECT_GE(target, std::min(tick, small));
        EXPECT_LE(target, small);
        EXPECT_EQ(target % frame, 0);
    }
}

TEST(MediaPipeline, VoiceRebuffering) {
    // On-time packet arrival right after draining the last block must not
    // trigger a false 40 ms silence rebuffer.
    QByteArray tone(packetSize, Qt::Uninitialized);
    for (int i = 0; i < packetSize; i += 2)
        qToLittleEndian<qint16>(8000, tone.data() + i);
    const float expected = 8000.0f / 32768.0f;
    Talker talker;
    talker.accept(tone.constData(), 0);
    std::array<float, block> sum{};
    ASSERT_FALSE(talker.mix(sum, 10)); // initial 40 ms prebuffer
    ASSERT_TRUE(talker.mix(sum, 40));  // first 10 ms half
    sum.fill(0);
    ASSERT_TRUE(talker.mix(sum, 50)); // second 10 ms half empties queue, stays playing
    EXPECT_TRUE(talker.queue.isEmpty() && talker.playing);
    talker.accept(tone.constData(), 51); // arrives on time before next mix
    sum.fill(0);
    ASSERT_TRUE(talker.mix(sum, 60)); // must play immediately without 40 ms dropout
    EXPECT_NEAR(sum.front(), expected, 1e-5f);
    EXPECT_NEAR(sum.back(), expected, 1e-5f);

    // Real underrun ramps down smoothly and rebuffers before resuming.
    sum.fill(0);
    ASSERT_TRUE(talker.mix(sum, 70)); // consumes second half
    sum.fill(0);
    ASSERT_FALSE(talker.mix(sum, 80)); // real underrun: queue empty on mix
    EXPECT_TRUE(!talker.playing && sum[0] > 0.0f && sum[47] == 0.0f);
    talker.accept(tone.constData(), 85);
    sum.fill(0);
    ASSERT_FALSE(talker.mix(sum, 90)); // waits for 40 ms prebuffer after real stall
    sum.fill(0);
    ASSERT_TRUE(talker.mix(sum, 125)); // resumes with soft fade-in (no hard step)
    EXPECT_FLOAT_EQ(sum.front(), 0.0f);
    EXPECT_NEAR(sum.back(), expected, 1e-5f);
}

TEST(MediaPipeline, StreamRebuffering) {
    // StreamAudio also must not stall when a packet arrives right after emptying.
    StreamAudio sa;
    sa.source = 7;
    QByteArray ksa = QByteArray("\x07\0\0\0KSA1", 8) + QByteArray(DesktopAudio::pcmBytes, 1);
    sa.accept(ksa, 0);
    ASSERT_TRUE(sa.take(10).isEmpty());
    ASSERT_EQ(sa.take(40).size(), StreamAudio::half);
    ASSERT_EQ(sa.take(50).size(), StreamAudio::half);
    ASSERT_TRUE(sa.queue.isEmpty() && sa.started);
    sa.accept(ksa, 51);
    ASSERT_EQ(sa.take(60).size(), StreamAudio::half);
    ASSERT_EQ(sa.take(70).size(), StreamAudio::half);
    ASSERT_TRUE(sa.take(80).isEmpty());
    EXPECT_FALSE(sa.started);
}

TEST(MediaPipeline, MultichannelStreamFrames) {
    MediaTest::multichannelStreamFrames();
}

TEST(MediaPipeline, VoiceAndJpeg) {
    MediaTest::run();
}

TEST(MediaPipeline, VoiceGainAndPeerVolume) {
    MediaTest::voiceGainAndPeerVolume();
}

TEST(MediaPipeline, ScreenAudio) {
    MediaTest::screenSound();
}

TEST(MediaPipeline, ScreenCapture) {
    MediaTest::screenShare();
}

TEST(MediaPipeline, ScreenPreviewWithoutViewersRespectsRateAndStop) {
    MediaTest::screenPreview();
}

TEST(MediaPipeline, VideoAndRepair) {
    MediaTest::video();
}

TEST(MediaPipeline, RepairHost) {
    MediaTest::repairHost();
}

TEST(MediaPipeline, JpegAudience) {
    MediaTest::screenAudience(false);
}

TEST(MediaPipeline, Vp8Audience) {
    MediaTest::screenAudience(true);
}

TEST(MediaPipeline, NetEqBlocksPlayImmediatelyAndRespectVolume) {
    MediaTest::rtcPlayback();
}

TEST(MediaPipeline, RtcCaptureRequiresCurrentAudience) {
    MediaTest::rtcShare();
}

TEST(MediaPipeline, WebRtcCancelsDelayedPlayback) {
    VoiceProcessing voice;
    ASSERT_TRUE(voice.start(false));
    std::mt19937 random(0xacab);
    VoiceProcessing::Block current{};
    std::array<VoiceProcessing::Block, 5> delay{};
    double before = 0, after = 0;
    for (int frame = 0; frame < 600; ++frame) {
        for (auto& sample : current)
            sample = (int(random() % 20000) - 10000) / 32768.f;
        auto mic = delay[frame % 5];
        delay[frame % 5] = current;
        for (auto& sample : mic) {
            sample *= .5f;
            if (frame >= 400)
                before += sample * sample;
        }
        ASSERT_TRUE(voice.render(current, 50));
        ASSERT_TRUE(voice.capture(mic));
        if (frame >= 400)
            for (auto sample : mic)
                after += sample * sample;
    }
    EXPECT_GT(before, 1.);
    EXPECT_LT(after, before * .1);
    voice.stop();
    EXPECT_FALSE(voice.capture(current));
}

TEST(MediaPipeline, WebRtcMicrophonePreservesPacketTimingAndClearsOnMute) {
    MediaTest::processedMicrophone();
}

TEST(MediaPipeline, FractionalCapturePreservesApmPacketTiming) {
    MediaTest::fractionalCapture();
}

TEST(MediaPipeline, ScreenDownsamplingRejectsAliasingAndClearsOnDeaf) {
    MediaTest::downsampledStream();
}

TEST(AudioResampler, FragmentedInputPreservesPhaseAndFrameCount) {
    for (int source : {8000, 22050, 44100, 88200, 96000}) {
        SCOPED_TRACE(source);
        Resampler streaming, whole;
        std::vector<float> input(source), expected, actual, part;
        for (int i = 0; i < source; ++i)
            input[i] = .6f * std::sin(2 * 3.141592653589793 * 997 * i / source);
        ASSERT_TRUE(whole.convert(input.data(), source, source, 48000, 1, expected));
        ASSERT_EQ(expected.size(), 48000u);
        for (int i = 0; i < source;) {
            const int count = std::min(1 + i % 233, source - i);
            ASSERT_TRUE(streaming.convert(input.data() + i, count, source, 48000, 1, part));
            actual.insert(actual.end(), part.begin(), part.end());
            i += count;
        }
        ASSERT_EQ(actual.size(), expected.size());
        float error = 0;
        for (size_t i = 0; i < expected.size(); ++i)
            error = std::max(error, std::abs(expected[i] - actual[i]));
        EXPECT_LT(error, 1e-5f);
    }
}

TEST(MediaPipeline, ScreenAudioDropsFilterHistoryOnSourceChangeOrMute) {
    MediaTest::streamFilterReset();
}

TEST(MediaPipeline, DesktopWindowFilterRejectsSystemAndHiddenWindows) {
    using screen::picker::WindowCandidate;
    using screen::picker::isDesktopWindow;

    auto base = [] {
        WindowCandidate w;
        w.title = "Google Chrome";
        w.className = "Chrome_WidgetWin_1";
        w.visible = true;
        w.width = 1280;
        w.height = 720;
        return w;
    };

    EXPECT_TRUE(isDesktopWindow(base()));

    auto minimized = base();
    minimized.title = "Zapret GUI";
    minimized.iconic = true;
    minimized.width = 160;
    minimized.height = 28;
    EXPECT_TRUE(isDesktopWindow(minimized));

    auto openUwp = base();
    openUwp.title = "Параметры";
    openUwp.className = "ApplicationFrameWindow";
    EXPECT_TRUE(isDesktopWindow(openUwp));

    auto cloakedUwp = openUwp;
    cloakedUwp.cloaked = true;
    EXPECT_FALSE(isDesktopWindow(cloakedUwp));

    auto coreWindow = base();
    coreWindow.title = "Settings";
    coreWindow.className = "Windows.UI.Core.CoreWindow";
    EXPECT_FALSE(isDesktopWindow(coreWindow));

    auto textInputFrame = openUwp;
    textInputFrame.title = "Microsoft Text Input Application";
    EXPECT_FALSE(isDesktopWindow(textInputFrame));

    auto progman = base();
    progman.title = "Program Manager";
    progman.className = "Progman";
    progman.shell = true;
    EXPECT_FALSE(isDesktopWindow(progman));

    // Regular desktop apps whose real title happens to be "Window 0x1234" or
    // "Program Manager" must stay selectable; only system classes/shell hosts
    // and untitled windows are excluded.
    auto regularHexTitle = base();
    regularHexTitle.title = "Window 0x1234";
    EXPECT_TRUE(isDesktopWindow(regularHexTitle));

    auto regularProgTitle = base();
    regularProgTitle.title = "Program Manager";
    EXPECT_TRUE(isDesktopWindow(regularProgTitle));

    auto untitled = base();
    untitled.title = "   ";
    EXPECT_FALSE(isDesktopWindow(untitled));

    auto tool = base();
    tool.title = "app.skuza.vodka-siw";
    tool.toolWindow = true;
    tool.noActivate = true;
    EXPECT_FALSE(isDesktopWindow(tool));

    auto owned = base();
    owned.hasOwner = true;
    EXPECT_FALSE(isDesktopWindow(owned));
    owned.appWindow = true;
    EXPECT_TRUE(isDesktopWindow(owned));

    auto tiny = base();
    tiny.width = 1;
    tiny.height = 1;
    EXPECT_FALSE(isDesktopWindow(tiny));

    auto invisible = base();
    invisible.visible = false;
    EXPECT_FALSE(isDesktopWindow(invisible));

    auto child = base();
    child.child = true;
    EXPECT_FALSE(isDesktopWindow(child));
}

TEST(MediaPipeline, InactiveWindowHoldsLastValidFrame) {
    MediaTest::qtWindowRetainsLastValidFrame();
}

TEST(MediaPipeline, FailureBudgetExpiresOnContinuousErrorsAndResetsOnRecovery) {
    using screen::picker::canReuseFrameCache;
    screen::picker::FailureBudget budget;
    budget.limitMs = 5000;

    EXPECT_FALSE(budget.expired(10000));
    EXPECT_FALSE(budget.recordFailure(1000));
    EXPECT_FALSE(budget.expired(5999));
    EXPECT_TRUE(budget.expired(6000));
    EXPECT_FALSE(budget.recordFailure(4500));
    // Recovery or minimizing the window clears the failure streak.
    budget.reset();
    EXPECT_FALSE(budget.expired(20000));
    EXPECT_FALSE(budget.recordFailure(5000));
    EXPECT_FALSE(budget.recordFailure(9999));
    EXPECT_TRUE(budget.recordFailure(10000));

    // Cached frames remain reusable for stationary healthy sources across audience
    // changes, and for the same audience during a brief read error, but must never
    // be reused for a new audience while capture has an active read error.
    EXPECT_FALSE(canReuseFrameCache(false, false, 1, 1));
    EXPECT_TRUE(canReuseFrameCache(true, false, 1, 1));
    EXPECT_TRUE(canReuseFrameCache(true, false, 1, 2));
    EXPECT_TRUE(canReuseFrameCache(true, true, 1, 1));
    EXPECT_FALSE(canReuseFrameCache(true, true, 1, 2));

    // Restored-window empty WGC frames count as a continuous failure streak rather
    // than toggling minimized and resetting the 5-second budget on syncTarget().
    screen::picker::WindowCaptureState state;
    state.reset(false);
    const std::uint64_t initialEpoch = state.errorEpoch;
    EXPECT_TRUE(state.acceptValidFrame(initialEpoch));
    EXPECT_FALSE(state.minimized);
    EXPECT_FALSE(state.expired(1000));

    EXPECT_FALSE(state.recordEmptyFrame(false, state.errorEpoch, 1000));
    EXPECT_FALSE(state.minimized);
    EXPECT_GT(state.errorEpoch, initialEpoch);
    EXPECT_FALSE(canReuseFrameCache(true, state.errorEpoch != initialEpoch, 1, 2));
    state.syncTarget(false, 2000);
    EXPECT_FALSE(state.recordEmptyFrame(false, state.errorEpoch, 3500));
    state.syncTarget(false, 4500);
    EXPECT_FALSE(state.expired(5999));
    EXPECT_TRUE(state.recordEmptyFrame(false, state.errorEpoch, 6000));
    EXPECT_TRUE(state.expired(6000));

    // Brief valid-frame recovery resets the empty-frame failure budget.
    EXPECT_TRUE(state.acceptValidFrame(state.errorEpoch));
    EXPECT_FALSE(state.expired(20000));
    EXPECT_FALSE(state.recordEmptyFrame(false, state.errorEpoch, 21000));
    EXPECT_FALSE(state.expired(25999));

    // Confirmed minimize resets the failure budget, suspends expiry indefinitely,
    // ignores delayed readError/emptyFrame results from pre-minimize epochs without
    // clearing minimized, and blocks pre-minimize/minimized frames even after restore.
    const std::uint64_t preMinEpoch = state.errorEpoch;
    EXPECT_FALSE(state.recordEmptyFrame(true, preMinEpoch, 23000));
    EXPECT_TRUE(state.minimized);
    EXPECT_GT(state.errorEpoch, preMinEpoch);
    EXPECT_FALSE(state.expired(100000));
    const std::uint64_t minEpoch = state.errorEpoch;
    EXPECT_FALSE(state.recordFrameFailure(preMinEpoch, 24000));
    EXPECT_FALSE(state.recordEmptyFrame(false, preMinEpoch, 25000));
    EXPECT_FALSE(state.recordFrameFailure(minEpoch, 26000));
    EXPECT_TRUE(state.minimized);
    EXPECT_EQ(state.errorEpoch, minEpoch);
    EXPECT_FALSE(state.acceptValidFrame(minEpoch));
    EXPECT_TRUE(state.syncTarget(false, 100000));
    EXPECT_FALSE(state.minimized);
    EXPECT_GT(state.errorEpoch, minEpoch);
    EXPECT_FALSE(state.syncTarget(false, 100500));
    EXPECT_FALSE(state.acceptValidFrame(preMinEpoch));
    EXPECT_FALSE(state.acceptValidFrame(minEpoch));
    EXPECT_FALSE(state.expired(104999));
    EXPECT_TRUE(state.expired(105000));
    EXPECT_TRUE(state.acceptValidFrame(state.errorEpoch));
    EXPECT_FALSE(state.expired(106000));

    // Initially minimized window starts suspended until restored.
    state.reset(true);
    EXPECT_TRUE(state.minimized);
    EXPECT_FALSE(state.expired(200000));
    const std::uint64_t initMinEpoch = state.errorEpoch;
    EXPECT_TRUE(state.syncTarget(false, 200000));
    EXPECT_FALSE(state.minimized);
    EXPECT_GT(state.errorEpoch, initMinEpoch);
    EXPECT_FALSE(state.acceptValidFrame(initMinEpoch));
    EXPECT_TRUE(state.acceptValidFrame(state.errorEpoch));
    EXPECT_FALSE(state.expired(300000));
}

#ifdef Q_OS_WIN
TEST(MediaPipeline, NativeWindowsWindowCaptureFullCycleAndDestroy) {
    MediaTest::nativeWindowsFullCycle();
}
#endif
