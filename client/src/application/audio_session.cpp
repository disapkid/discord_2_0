#include "application/detail/media_state.hpp"

QAudioFormat audioFormat(const QAudioDevice& device) {
    // Prefer the hardware clock. Some USB devices expose a range of rates
    // through the driver but can open only their currently selected rate.
    const auto native = device.preferredFormat();
    if (native.isValid() && native.channelCount() <= 2)
        return native;
    QAudioFormat f;
    f.setChannelCount(1);
    f.setSampleFormat(QAudioFormat::Int16);
    for (int hz : {rate, 48000, 44100}) {
        f.setSampleRate(hz);
        if (device.isFormatSupported(f))
            return f;
    }
    return native;
}

qsizetype playbackTarget(const QAudioFormat& format, qsizetype capacity, qsizetype periodFrames) {
    const qsizetype frameBytes = std::max<qsizetype>(1, format.bytesPerFrame());
    const qsizetype blockBytes = std::max<qsizetype>(frameBytes, format.bytesForDuration(10000));
#ifdef Q_OS_LINUX
    // PipeWire's default quantum on Linux is 1024 frames (~21.3 ms at 48 kHz)
    // and can grow to 2048 frames. Keep more than two quanta queued so the
    // realtime audio callback never underruns between 10 ms GUI ticks.
    qsizetype target = std::max<qsizetype>(blockBytes, format.bytesForDuration(50000));
#else
    qsizetype target = std::max<qsizetype>(blockBytes, format.bytesForDuration(20000));
#endif
    if (periodFrames > 0)
        target = std::max(target, periodFrames * frameBytes * 2 + blockBytes);
    if (capacity > blockBytes)
        target = std::min(target, std::max(blockBytes, capacity - blockBytes));
    else if (capacity > 0)
        target = std::min(target, capacity);
    return target - target % frameBytes;
}

float softLimit(float x) {
    if (!std::isfinite(x))
        return 0.0f;
    // Transparent below the knee; smoothly compresses louder peaks toward +-1
    // so default voice boost and 200% per-user gain avoid harsh clipping.
    constexpr float knee = 0.75f;
    const float ax = std::abs(x);
    if (ax <= knee)
        return x;
    const float limited = knee + (1.0f - knee) * std::tanh((ax - knee) / (1.0f - knee));
    return std::copysign(limited, x);
}

// Native Qt devices may use stereo float or integer samples. Only the wire
// format is fixed. Keep fractional progress across reads, including at 44.1 kHz.
void appendComponent(QByteArray& out, const QAudioFormat& format, float x) {
    auto append = [&](auto value) { out.append(reinterpret_cast<const char*>(&value), sizeof(value)); };
    x = std::clamp(x, -1.0f, 1.0f);
    switch (format.sampleFormat()) {
    case QAudioFormat::UInt8:
        append(quint8(128 + x * 127));
        break;
    case QAudioFormat::Int16:
        append(qint16(x * 32767));
        break;
    case QAudioFormat::Int32:
        append(qint32(x * 2147483647.0));
        break;
    case QAudioFormat::Float:
        append(x);
        break;
    default:
        break;
    }
}

void appendSample(QByteArray& out, const QAudioFormat& format, float x) {
    for (int i = 0; i < format.channelCount(); ++i)
        appendComponent(out, format, x);
}

// The watched stream has its own short jitter buffer. It must not be fed to
// speech detection or the microphone filter, even if the host also speaks.
void StreamAudio::clear() {
    started = false;
    queue.clear();
}

void StreamAudio::accept(const QByteArray& data, qint64 now) {
    if (!source || gain == 0 || data.size() != DesktopAudio::pcmBytes + 8 ||
        qFromLittleEndian<qint32>(data.constData()) != source || QByteArrayView(data).sliced(4, 4) != "KSA1")
        return;
    if (!started && queue.isEmpty())
        playAt = now + 40;
    if (queue.size() >= 10 * half)
        queue = queue.right(4 * half);
    queue.append(data.constData() + 8, DesktopAudio::pcmBytes);
}

QByteArray StreamAudio::take(qint64 now) {
    if (queue.size() < half) {
        started = false;
        return {};
    }
    if (!started && now < playAt && queue.size() < 6 * half)
        return {};
    auto block = queue.left(half);
    queue.remove(0, half);
    started = true;
    return block;
}

void Talker::accept(const char* pcm, qint64 now) {
    if (!playing && queue.isEmpty())
        readyAt = now + 40;
    // Never replay seconds of delayed speech after a network stall.
    if (queue.size() >= 7 * packetSize) {
        queue = queue.right(3 * packetSize);
        fadeIn = true;
    }
    queue.append(pcm, packetSize);
}

bool Talker::mix(std::array<float, block>& sum, qint64 now, float gain) {
    constexpr int ramp = 48; // 2 ms at 24 kHz
    if (queue.isEmpty()) {
        if (playing) {
            playing = false;
            fadeIn = true;
        }
        if (lastSample) {
            for (int i = 0; i < ramp; ++i)
                sum[i] += (lastSample / 32768.0f) * gain * float(ramp - 1 - i) / ramp;
            lastSample = 0;
        }
        return false;
    }
    if (!playing && now < readyAt && queue.size() < 3 * packetSize)
        return false;
    qint64 power = 0;
    for (int i = 0; i < block; ++i) {
        int value = qFromLittleEndian<qint16>(queue.constData() + 2 * i);
        if (fadeIn && i < ramp)
            value = value * i / ramp;
        power += value * value;
        sum[i] += (value / 32768.0f) * gain;
        lastSample = value;
    }
    fadeIn = false;
    queue.remove(0, block * 2);
    playing = true;
    return power > block * 600 * 600;
}

static QAudioDevice playbackDevice() {
    return preferred("devices/speakers", QMediaDevices::audioOutputs(), QMediaDevices::defaultAudioOutput());
}

static float playbackVolume() {
    return qBound(0, QSettings().value("devices/volume", 100).toInt(), 100) / 100.f;
}

void Media::playCue(Cue cue) {
    if (d->deaf || !QSettings().value("devices/eventSounds", true).toBool())
        return;
    const auto volume = playbackVolume();
    if (volume == 0)
        return;
    const auto output = d->sink ? d->callOutput : playbackDevice();
    if (output.isNull())
        return;
    auto& player = d->cues[cue];
    if (!player) {
        player = new QSoundEffect(output, this);
        switch (cue) {
        case Cue::Join:
            player->setSource(QUrl("qrc:/sounds/join.wav"));
            break;
        case Cue::Leave:
            player->setSource(QUrl("qrc:/sounds/leave.wav"));
            break;
        case Cue::Sent:
            player->setSource(QUrl("qrc:/sounds/sent.wav"));
            break;
        }
    } else if (player->audioDevice() != output)
        player->setAudioDevice(output);
    player->setVolume(volume);
    player->play();
}

void Media::Impl::openAudio() {
    const auto mic = listenOnly ? QAudioDevice{}
                                : preferred("devices/mic", QMediaDevices::audioInputs(),
                                            QMediaDevices::defaultAudioInput());
    const auto output = playbackDevice();
    if ((!listenOnly && mic.isNull()) || output.isNull()) {
        fail("Проверьте аудиоустройства. В настройках можно выбрать вход без микрофона.");
        return;
    }
    if (!listenOnly)
        inputFormat = audioFormat(mic);
    outputFormat = audioFormat(output);
    if ((!listenOnly && !inputFormat.isValid()) || !outputFormat.isValid()) {
        fail("Устройства не поддерживают передачу звука.");
        return;
    }
    if (!listenOnly)
        startProcessing(QSettings().value("devices/noise", true).toBool());
    if (!listenOnly)
        source = new QAudioSource(mic, inputFormat, q);
    callOutput = output;
    sink = new QAudioSink(output, outputFormat, q);
    if (source)
        source->setBufferSize(inputFormat.bytesForDuration(120000));
    sink->setBufferSize(outputFormat.bytesForDuration(160000));
    if (source)
        microphone = source->start();
    sink->setVolume(playbackVolume());
    speakers = sink->start();
    if (!audioOk()) {
        fail("Не удалось открыть аудиоустройства. Проверьте доступ к микрофону.");
        return;
    }
    joining = false;
    running = true;
    timer.start();
    emit q->started();
}

bool Media::Impl::audioOk() const {
    return speakers && (listenOnly || (microphone && source && source->state() != QtAudio::StoppedState)) &&
           sink->state() != QtAudio::StoppedState;
}

void Media::Impl::processingFailed() {
    processing.stop();
    capturedSamples = 0;
    if (noise.enable(suppressNoise))
        emit q->error("Эхоподавление и автовыравнивание громкости недоступны.");
    else
        emit q->error("Не удалось включить обработку микрофона.");
}

void Media::Impl::startProcessing(bool suppress) {
    capturedSamples = 0;
    suppressNoise = suppress;
    noise.enable(false);
    if (!processing.start(suppress))
        processingFailed();
}

void Media::Impl::resetMic() {
    capturedSamples = 0;
    captureBlock.fill(0.f);
    processing.stop();
    noise.enable(false);
    if (running && !listenOnly && !muted && !deaf)
        startProcessing(suppressNoise);
    raw.clear();
    packet.clear();
    down = toFilter = {};
    if (microphone)
        microphone->readAll();
    silence(0);
}

void Media::Impl::collect() {
    const auto bytes = microphone->readAll();
    if (muted || deaf)
        return;
    raw.append(bytes);
    const int stride = inputFormat.bytesPerFrame();
    int at = 0;
    for (; at + stride <= raw.size(); at += stride) {
        float value = 0;
        for (int c = 0; c < inputFormat.channelCount(); ++c)
            value +=
                inputFormat.normalizedSampleValue(raw.constData() + at + c * inputFormat.bytesPerSample());
        value /= inputFormat.channelCount();
        if (!std::isfinite(value))
            value = 0;
        auto transmit = [this](float sample) {
            const auto pcm = qToLittleEndian(qint16(std::clamp(sample, -1.0f, 1.0f) * 32767));
            packet.append(reinterpret_cast<const char*>(&pcm), 2);
            if (packet.size() != packetSize)
                return;
            qint64 power = 0;
            for (int i = 0; i < packetSize; i += 2) {
                int x = qFromLittleEndian<qint16>(packet.constData() + i);
                power += x * x;
            }
            if (power > (packetSize / 2) * 600 * 600)
                mark(0);
            emit q->audioOut(std::exchange(packet, {}));
        };
        if (processing.enabled()) {
            toFilter.push(value, inputFormat.sampleRate(), 48000, [&](float s) {
                captureBlock[capturedSamples++] = s;
                if (capturedSamples < captureBlock.size())
                    return;
                capturedSamples = 0;
                if (!processing.capture(captureBlock)) {
                    processingFailed();
                    return;
                }
                for (float filtered : captureBlock)
                    down.push(filtered, 48000, rate, transmit);
            });
        } else if (noise.enabled()) {
            toFilter.push(value, inputFormat.sampleRate(), 48000, [&](float s) {
                noise.push(s, [&](float filtered) { down.push(filtered, 48000, rate, transmit); });
            });
        } else {
            down.push(value, inputFormat.sampleRate(), rate, transmit);
        }
        if (!running || muted || deaf)
            return;
    }
    raw.remove(0, at);
}

void Media::Impl::mix() {
    std::array<float, 480> decoded{};
    std::array<float, block> samples{};
    const auto now = clock.elapsed();
    QList<int> loud;
    for (auto it = talkers.begin(); it != talkers.end(); ++it) {
        const float gain = voiceGain * (peerVolumes.value(it.key(), 100) / 100.0f);
        if (it->mix(samples, now, gain))
            loud.append(it.key());
    }
    for (auto it = playout.begin(); it != playout.end(); ++it) {
        auto& pcm = it.value();
        if (pcm.isEmpty())
            continue;
        const float gain = voiceGain * (peerVolumes.value(it.key(), 100) / 100.f);
        qint64 power = 0;
        for (size_t i = 0; i < decoded.size(); ++i) {
            int value = qFromLittleEndian<qint16>(pcm.constData() + 2 * i);
            power += value * value;
            decoded[i] += (value / 32768.f) * gain;
        }
        pcm.remove(0, 960);
        if (power > 480 * 600 * 600)
            loud.append(it.key());
    }
    for (int id : loud)
        mark(id);
    pending.reserve(outputFormat.bytesForDuration(11000));
    QByteArray audio;
    if (rtc) {
        audio = stream.queue.left(StreamAudio::half);
        stream.queue.remove(0, audio.size());
    } else {
        audio = stream.take(now);
    }
    int index = 0;
    const int sourceRate = rtc ? 48000 : rate;
    const float* input = rtc ? decoded.data() : samples.data();
    for (int i = 0; i < sourceRate / 100; ++i) {
        up.push(input[i], sourceRate, outputFormat.sampleRate(), [&](float x) {
            if (audio.isEmpty())
                return appendSample(pending, outputFormat, softLimit(x));
            const int at = std::min(479, index++ * 48000 / outputFormat.sampleRate());
            const auto* pair = audio.constData() + at * 4;
            const float l = stream.gain * qFromLittleEndian<qint16>(pair) / 32768.f;
            const float r = stream.gain * qFromLittleEndian<qint16>(pair + 2) / 32768.f;
            if (outputFormat.channelCount() == 1)
                appendSample(pending, outputFormat, softLimit(x + (l + r) * .5f));
            else {
                appendComponent(pending, outputFormat, softLimit(x + l));
                appendComponent(pending, outputFormat, softLimit(x + r));
                for (int c = 2; c < outputFormat.channelCount(); ++c)
                    appendComponent(pending, outputFormat, 0.0f);
            }
        });
    }
    if (processing.enabled())
        playbackReference();
}

void Media::Impl::playbackReference() {
    // Use the final device mix, including desktop audio, per-user gain and limiting.
    const int stride = outputFormat.bytesPerFrame();
    const int frames = stride ? int(pending.size() / stride) : 0;
    if (!frames)
        return;
    VoiceProcessing::Block render{};
    const int channels = std::min(2, outputFormat.channelCount());
    const float level = sink ? sink->volume() : 1.f;
    for (size_t i = 0; i < render.size(); ++i) {
        const auto* sample = pending.constData() + (i * frames / render.size()) * stride;
        for (int channel = 0; channel < channels; ++channel)
            render[i] +=
                level * outputFormat.normalizedSampleValue(sample + channel * outputFormat.bytesPerSample()) /
                channels;
    }
    const auto queued = sink ? std::max<qsizetype>(0, sink->bufferSize() - sink->bytesFree()) : 0;
    const auto input = source ? std::max<qsizetype>(0, source->bytesAvailable()) : 0;
    const auto delay = outputFormat.durationForBytes(queued) + inputFormat.durationForBytes(input);
    if (!processing.render(render, int(delay / 1000) + 10))
        processingFailed();
}

void Media::Impl::play() {
    const qsizetype frameBytes = std::max<qsizetype>(1, outputFormat.bytesPerFrame());
    const qsizetype capacity = sink->bufferSize();
    const qsizetype blockBytes = std::max<qsizetype>(frameBytes, outputFormat.bytesForDuration(10000));
#if QT_VERSION >= QT_VERSION_CHECK(6, 12, 0)
    const qsizetype periodFrames = sink->nativePeriodFrameCount();
#else
    const qsizetype periodFrames = 0;
#endif
    const qsizetype target = playbackTarget(outputFormat, capacity, periodFrames);
    const int maxSteps = std::clamp(int((target + blockBytes - 1) / blockBytes) + 2, 4, 16);
    for (int i = 0; i < maxSteps; ++i) {
        const auto free = sink->bytesFree();
        if (free < frameBytes)
            break;
        const qsizetype queued = capacity > free ? capacity - free : 0;
        if (pending.isEmpty()) {
            if (queued >= target)
                break;
            mix();
            if (!running)
                return;
        }
        qsizetype chunk = std::min(free, pending.size());
        if (chunk >= frameBytes)
            chunk -= chunk % frameBytes;
        if (chunk <= 0)
            break;
        auto n = speakers->write(pending.constData(), chunk);
        if (n < 0)
            return fail("Не удалось воспроизвести звук. Проверьте наушники.");
        if (!n)
            break;
        pending.remove(0, n);
    }
}
