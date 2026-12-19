#pragma once

class QThreadPool;

// The media transport and audio processing module share one SDK instance.
bool initializeLiveKit();
QThreadPool& liveKitWorkers();
