#pragma once
#include <httplib.h>
#include <deque>
#include <condition_variable>
#include <mutex>
#include <thread>

using Socket = httplib::ws::WebSocket;

// The hub only enqueues messages. A blocked receiver must never stall another call.
class Outbox {
    struct Frame {
        bool binary;
        std::string data;
    };
    Socket& socket;
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Frame> queue;
    size_t bytes = 0;
    bool stopped = false;
    std::thread writer;

    void run() {
        for (;;) {
            std::unique_lock lock(mutex);
            changed.wait(lock, [&] { return stopped || !queue.empty(); });
            if (stopped)
                return;
            auto next = std::move(queue.front());
            bytes -= next.data.size();
            queue.pop_front();
            lock.unlock();
            if (!(next.binary ? socket.send(next.data.data(), next.data.size()) : socket.send(next.data))) {
                stop();
                return;
            }
        }
    }

  public:
    explicit Outbox(Socket& ws) : socket(ws), writer([this] { run(); }) {}
    ~Outbox() {
        stop();
        writer.join();
    }
    void stop() {
        std::lock_guard lock(mutex);
        stopped = true;
        changed.notify_one();
    }
    bool done() {
        std::lock_guard lock(mutex);
        return stopped;
    }
    void push(const std::string& data, bool binary = false) {
        std::lock_guard lock(mutex);
        if (stopped)
            return;
        // Bound latency for media and memory for slow clients.
        if (binary && (queue.size() >= 24 || bytes > 1024 * 1024))
            return;
        if (queue.size() >= 256 || bytes > 4 * 1024 * 1024) {
            stopped = true;
        } else {
            bytes += data.size();
            queue.push_back({binary, data});
        }
        changed.notify_one();
    }
};
