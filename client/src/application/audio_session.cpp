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
    if (queue.isEmpty())
        playAt = now + 40;
    if (queue.size() >= 10 * half)
        queue = queue.right(4 * half);
    queue.append(data.constData() + 8, DesktopAudio::pcmBytes);
}

QByteArray StreamAudio::take(qint64 now) {
    if (queue.size() < half || (!started && now < playAt && queue.size() < 6 * half))
        return {};
    auto block = queue.left(half);
    queue.remove(0, half);
    started = !queue.isEmpty();
    return block;
}

void Talker::accept(const char* pcm, qint64 now) {
    if (queue.isEmpty())
        readyAt = now + 40;
    // Never replay seconds of delayed speech after a network stall.
    if (queue.size() >= 7 * packetSize)
        queue = queue.right(2 * packetSize);
    queue.append(pcm, packetSize);
}

bool Talker::mix(std::array<int, block>& sum, qint64 now) {
    if (queue.isEmpty() || (!playing && now < readyAt && queue.size() < 3 * packetSize))
        return false;
    qint64 power = 0;
    for (int i = 0; i < block; ++i) {
        int value = qFromLittleEndian<qint16>(queue.constData() + 2 * i);
        power += value * value;
        sum[i] += value;
    }
    queue.remove(0, block * 2);
    playing = !queue.isEmpty();
    return power > block * 600 * 600;
}

void Media::Impl::openAudio() {
    const auto mic = listenOnly ? QAudioDevice{}
                                : preferred("devices/mic", QMediaDevices::audioInputs(),
                                            QMediaDevices::defaultAudioInput());
    const auto output =
        preferred("devices/speakers", QMediaDevices::audioOutputs(), QMediaDevices::defaultAudioOutput());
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
    if (!noise.enable(!listenOnly && QSettings().value("devices/noise", true).toBool()))
        emit q->error("Не удалось включить шумоподавление.");
    if (!listenOnly)
        source = new QAudioSource(mic, inputFormat, q);
    sink = new QAudioSink(output, outputFormat, q);
    if (source)
        source->setBufferSize(inputFormat.bytesForDuration(60000));
    sink->setBufferSize(outputFormat.bytesForDuration(60000));
    if (source)
        microphone = source->start();
    sink->setVolume(qBound(0, QSettings().value("devices/volume", 100).toInt(), 100) / 100.f);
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

void Media::Impl::resetMic() {
    raw.clear();
    packet.clear();
    down = toFilter = {};
    noise.reset();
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
        if (noise.enabled()) {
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
    std::array<int, block> samples{};
    const auto now = clock.elapsed();
    QList<int> loud;
    for (auto it = talkers.begin(); it != talkers.end(); ++it)
        if (it->mix(samples, now))
            loud.append(it.key());
    for (int id : loud)
        mark(id);
    pending.reserve(outputFormat.bytesForDuration(11000));
    const auto audio = stream.take(now);
    int index = 0;
    for (int value : samples) {
        up.push(std::clamp(value / 32768.0f, -1.0f, 1.0f), rate, outputFormat.sampleRate(), [&](float x) {
            if (audio.isEmpty())
                return appendSample(pending, outputFormat, x);
            const int at = std::min(479, index++ * 48000 / outputFormat.sampleRate());
            const auto* pair = audio.constData() + at * 4;
            const float l = stream.gain * qFromLittleEndian<qint16>(pair) / 32768.f;
            const float r = stream.gain * qFromLittleEndian<qint16>(pair + 2) / 32768.f;
            if (outputFormat.channelCount() == 1)
                appendSample(pending, outputFormat, x + (l + r) * .5f);
            else {
                appendComponent(pending, outputFormat, x + l);
                appendComponent(pending, outputFormat, x + r);
            }
        });
    }
}

void Media::Impl::play() {
    // Keep roughly two blocks queued, respecting short writes by native devices.
    for (int i = 0; i < 3; ++i) {
        const auto free = sink->bytesFree();
        if (free <= 0)
            break;
        if (pending.isEmpty()) {
            if (sink->bufferSize() - free >= outputFormat.bytesForDuration(20000))
                break;
            mix();
            if (!running)
                return;
        }
        auto n = speakers->write(pending.constData(), std::min(free, pending.size()));
        if (n < 0)
            return fail("Не удалось воспроизвести звук. Проверьте наушники.");
        if (!n)
            break;
        pending.remove(0, n);
    }
}
