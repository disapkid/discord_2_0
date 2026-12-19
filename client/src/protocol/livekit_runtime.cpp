#include "protocol/livekit_runtime.hpp"
#include <livekit/livekit.h>
#include <QCoreApplication>
#include <QThreadPool>

namespace {
void shutdownLiveKit();

struct Runtime {
    QThreadPool workers;
    bool initialized = false;

    Runtime() {
        // A room can stay connected for the entire call. Do not occupy the
        // global pool used for capture, image conversion and attachment I/O.
        workers.setMaxThreadCount(12);
        try {
            livekit::initialize(livekit::LogLevel::Off);
            initialized = true;
            qAddPostRoutine(shutdownLiveKit);
        } catch (const std::exception&) {
        }
    }
};

Runtime& runtime() {
    static Runtime instance;
    return instance;
}

void shutdownLiveKit() {
    // Run while the main thread still owns its Rust/Tokio thread-locals.
    // Static destructors are too late on macOS.
    runtime().workers.waitForDone();
    livekit::shutdown();
    runtime().initialized = false;
}
} // namespace

bool initializeLiveKit() {
    return runtime().initialized;
}

QThreadPool& liveKitWorkers() {
    return runtime().workers;
}
