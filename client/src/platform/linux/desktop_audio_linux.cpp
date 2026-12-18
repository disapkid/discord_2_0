#include "audio/desktop_audio.hpp"

#include <QtEndian>
#include <pulse/pulseaudio.h>
#include <unistd.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <map>
#include <thread>

namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
constexpr int block = DesktopAudio::pcmBytes;
using Mix = std::array<int, block / 2>;

bool shareable(const pa_sink_input_info& input) {
    if (!input.proplist || input.mute || input.corked || input.index == PA_INVALID_INDEX)
        return false;
    auto property = [&](const char* key) { return QByteArray(pa_proplist_gets(input.proplist, key)); };
    // A playback stream with no process identity might be our own voice output.
    const auto pid = property(PA_PROP_APPLICATION_PROCESS_ID).toLongLong();
    const auto binary = property(PA_PROP_APPLICATION_PROCESS_BINARY);
    const auto name = property(PA_PROP_APPLICATION_NAME);
    return pid > 0 && pid != getpid() && binary != "krug-desktop" && name != "Krug" && name != "Круг" &&
           name != "Доскорд" && property(PA_PROP_APPLICATION_ID) != "chat.krug.Krug";
}

// Every tap is tied to one playback stream, never the default recording source.
struct Tap {
    pa_stream* stream = nullptr;
    QByteArray monitor, pcm;

    ~Tap() {
        if (stream) {
            pa_stream_disconnect(stream);
            pa_stream_unref(stream);
        }
    }

    bool open(pa_context* context, uint32_t index, const QByteArray& source) {
        monitor = source;
        const pa_sample_spec spec{PA_SAMPLE_S16LE, 48000, 2};
        auto props = pa_proplist_new();
        pa_proplist_sets(props, "node.dont-fallback", "true");
        pa_proplist_sets(props, "node.dont-reconnect", "true");
        pa_proplist_sets(props, "node.dont-move", "true");
        pa_proplist_sets(props, "state.restore-target", "false");
        stream = pa_stream_new_with_proplist(context, "Доскорд · звук показа", &spec, nullptr, props);
        pa_proplist_free(props);
        if (!stream || pa_stream_set_monitor_stream(stream, index) < 0)
            return false;
        const pa_buffer_attr attr{block * 6, UINT32_MAX, UINT32_MAX, UINT32_MAX, block / 2};
        const auto flags = pa_stream_flags_t(PA_STREAM_DONT_MOVE | PA_STREAM_ADJUST_LATENCY);
        return pa_stream_connect_record(stream, monitor.constData(), &attr, flags) >= 0;
    }

    bool collect() {
        while (true) {
            const void* data = nullptr;
            size_t bytes = 0;
            if (pa_stream_peek(stream, &data, &bytes) < 0)
                return false;
            if (!bytes)
                return true;
            // Keep at most 80 ms, including holes reported by PulseAudio.
            const auto used = std::min<size_t>(bytes, block * 4);
            if (data)
                pcm.append(static_cast<const char*>(data) + bytes - used, used);
            else
                pcm.append(used, '\0');
            if (pcm.size() > block * 4)
                pcm.remove(0, pcm.size() - block * 4);
            if (pa_stream_drop(stream) < 0)
                return false;
        }
    }

    bool add(Mix& sum) {
        if (pcm.size() < block)
            return false;
        for (size_t i = 0; i < sum.size(); ++i)
            sum[i] += qFromLittleEndian<qint16>(pcm.constData() + 2 * i);
        pcm.remove(0, block);
        return true;
    }
};
} // namespace

// The PulseAudio context, operations and callbacks all live on this worker.
struct DesktopAudio::Impl {
    DesktopAudio& owner;
    std::thread worker;
    std::atomic_bool stopping{false};
    pa_mainloop* loop = nullptr;
    pa_context* context = nullptr;
    std::map<uint32_t, QByteArray> monitors, targets;
    std::map<uint32_t, Tap> taps;
    bool refresh = true, scanning = false, failed = false;
    Clock::time_point nextScan{}, lastReady = Clock::now();

    explicit Impl(DesktopAudio& audio) : owner(audio) {}

    void submit(pa_operation* op) {
        if (op)
            pa_operation_unref(op);
        else
            failed = true;
    }

    static void inputInfo(pa_context*, const pa_sink_input_info* input, int end, void* data) {
        auto& self = *static_cast<Impl*>(data);
        if (end) {
            self.scanning = false;
            if (end < 0)
                self.failed = true;
            else
                self.updateTaps();
        } else if (shareable(*input)) {
            const auto it = self.monitors.find(input->sink);
            if (it != self.monitors.end())
                self.targets.emplace(input->index, it->second);
        }
    }

    static void sinkInfo(pa_context* context, const pa_sink_info* sink, int end, void* data) {
        auto& self = *static_cast<Impl*>(data);
        if (end < 0)
            self.failed = true;
        else if (end)
            self.submit(pa_context_get_sink_input_info_list(context, inputInfo, data));
        else if (sink->monitor_source_name && *sink->monitor_source_name &&
                 sink->monitor_source != PA_INVALID_INDEX)
            self.monitors.emplace(sink->index, sink->monitor_source_name);
    }

    void updateTaps() {
        for (auto it = taps.begin(); it != taps.end();) {
            const auto target = targets.find(it->first);
            if (target == targets.end() || target->second != it->second.monitor ||
                !PA_STREAM_IS_GOOD(pa_stream_get_state(it->second.stream)))
                it = taps.erase(it);
            else
                ++it;
        }
        for (const auto& [id, source] : targets) {
            auto [it, added] = taps.try_emplace(id);
            if (added && !it->second.open(context, id, source))
                taps.erase(it); // The player may already have closed or moved to another device.
        }
    }

    bool run() {
        loop = pa_mainloop_new();
        if (!loop)
            return false;
        context = pa_context_new(pa_mainloop_get_api(loop), "Доскорд");
        if (!context || pa_context_connect(context, nullptr, PA_CONTEXT_NOAUTOSPAWN, nullptr) < 0)
            return false;
        bool connected = false;
        auto tick = Clock::now();
        auto nextBlock = tick;
        while (!stopping) {
            // Nonblocking iterations bound shutdown even if the server stops responding.
            for (int i = 0; i < 16; ++i) {
                int n = pa_mainloop_iterate(loop, 0, nullptr);
                if (n < 0 || failed)
                    return false;
                if (!n)
                    break;
            }
            const auto now = Clock::now();
            const auto state = pa_context_get_state(context);
            if (!PA_CONTEXT_IS_GOOD(state))
                return false;
            if (!connected && state == PA_CONTEXT_READY) {
                if (pa_context_is_local(context) != 1 || pa_context_get_server_protocol_version(context) < 13)
                    return false;
                connected = true;
                pa_context_set_subscribe_callback(
                    context,
                    [](pa_context*, pa_subscription_event_type_t, uint32_t, void* p) {
                        static_cast<Impl*>(p)->refresh = true;
                    },
                    this);
                const auto mask =
                    pa_subscription_mask_t(PA_SUBSCRIPTION_MASK_SINK | PA_SUBSCRIPTION_MASK_SINK_INPUT);
                submit(pa_context_subscribe(context, mask, nullptr, nullptr));
            }
            if (connected && !scanning && (refresh || now >= nextScan)) {
                scanning = true;
                refresh = false;
                nextScan = now + 1s;
                monitors.clear();
                targets.clear();
                submit(pa_context_get_sink_info_list(context, sinkInfo, this));
            }

            Mix sum{};
            bool mixed = false, ready = false;
            for (auto& [id, tap] : taps) {
                if (pa_stream_get_state(tap.stream) != PA_STREAM_READY)
                    continue;
                if (!tap.collect())
                    return false;
                ready = true;
                if (now >= nextBlock && tap.add(sum))
                    mixed = true;
            }
            // Silence is normal, including a display share started before any music.
            if (ready || (connected && !scanning && targets.empty()))
                lastReady = now;
            if (now - lastReady > 5s)
                return false;
            if (now >= nextBlock) {
                nextBlock = std::max(nextBlock + 20ms, now);
                if (mixed && !stopping) {
                    std::array<char, block> pcm;
                    for (size_t i = 0; i < sum.size(); ++i)
                        qToLittleEndian<qint16>(std::clamp(sum[i], -32768, 32767), pcm.data() + 2 * i);
                    owner.push(pcm.data(), block);
                }
            }
            tick = std::max(tick + 5ms, now);
            std::this_thread::sleep_until(tick);
        }
        return true;
    }

    void capture() {
        const bool ok = run();
        taps.clear();
        if (context) {
            pa_context_disconnect(context);
            pa_context_unref(context);
        }
        if (loop)
            pa_mainloop_free(loop);
        if (!ok && !stopping)
            owner.fail("Не удалось получить звук приложений. Проверьте PipeWire Pulse или PulseAudio.");
    }
};

DesktopAudio::DesktopAudio() = default;
DesktopAudio::~DesktopAudio() {
    stop();
}

void DesktopAudio::start() {
    if (d)
        return;
    d = std::make_unique<Impl>(*this);
    try {
        d->worker = std::thread(&Impl::capture, d.get());
    } catch (const std::system_error&) {
        d.reset();
        fail("Не удалось запустить захват звука приложений.");
    }
}

void DesktopAudio::stop() {
    if (!d)
        return;
    d->stopping = true;
    d->worker.join();
    d.reset();
}
