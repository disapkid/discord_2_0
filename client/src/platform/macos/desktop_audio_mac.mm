#import <ScreenCaptureKit/ScreenCaptureKit.h>
#import <CoreMedia/CoreMedia.h>
#include "audio/desktop_audio.hpp"
#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>

// The audio callback may outlive a stop request. Disconnect it from DesktopAudio
// under the same lock used to deliver samples, before releasing the stream.
namespace {
struct Receiver {
    std::mutex gate;
    std::function<void(const char*, int)> samples;
    std::function<void(QString)> error;
    void failed(QString message) {
        std::lock_guard lock(gate);
        if (error)
            error(std::move(message));
    }
};
} // namespace

API_AVAILABLE(macos(13.0))
@interface KrugSoundReceiver : NSObject <SCStreamOutput, SCStreamDelegate> {
  @public
    std::shared_ptr<Receiver> target;
}
@property(nonatomic, strong) SCStream* stream;
@end

@implementation KrugSoundReceiver
- (void)stream:(SCStream*)stream didStopWithError:(NSError*)error {
    target->failed("Захват звука macOS остановлен. Проверьте разрешение на запись экрана и звука.");
}
- (void)stream:(SCStream*)stream
    didOutputSampleBuffer:(CMSampleBufferRef)sample
                   ofType:(SCStreamOutputType)type {
    if (type != SCStreamOutputTypeAudio || !CMSampleBufferDataIsReady(sample))
        return;
    auto format = CMSampleBufferGetFormatDescription(sample);
    const auto* fmt = format ? CMAudioFormatDescriptionGetStreamBasicDescription(format) : nullptr;
    if (!fmt || fmt->mFormatID != kAudioFormatLinearPCM || fmt->mSampleRate != 48000 ||
        fmt->mChannelsPerFrame != 2 || fmt->mBitsPerChannel != 32 ||
        !(fmt->mFormatFlags & kAudioFormatFlagIsFloat)) {
        target->failed("macOS вернула неподдерживаемый формат системного звука.");
        return;
    }
    const auto count = CMSampleBufferGetNumSamples(sample);
    if (count <= 0 || count > 48000)
        return;
    alignas(16) unsigned char storage[sizeof(AudioBufferList) + sizeof(AudioBuffer)]{};
    auto* list = reinterpret_cast<AudioBufferList*>(storage);
    CMBlockBufferRef retained = nullptr;
    auto status = CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(
        sample, nullptr, list, sizeof(storage), nullptr, nullptr,
        kCMSampleBufferFlag_AudioBufferList_Assure16ByteAlignment, &retained);
    if (status == noErr) {
        const bool planar = (fmt->mFormatFlags & kAudioFormatFlagIsNonInterleaved) != 0;
        const int stride = planar ? 1 : 2;
        const size_t bytes = size_t(count) * sizeof(float) * stride;
        if (list->mNumberBuffers == (planar ? 2u : 1u) && list->mBuffers[0].mData &&
            list->mBuffers[0].mDataByteSize >= bytes &&
            (!planar || (list->mBuffers[1].mData && list->mBuffers[1].mDataByteSize >= bytes))) {
            const auto* left = static_cast<const float*>(list->mBuffers[0].mData);
            const auto* right = planar ? static_cast<const float*>(list->mBuffers[1].mData) : left + 1;
            std::vector<qint16> pcm(size_t(count) * 2);
            auto convert = [](float sample) -> qint16 {
                return std::isfinite(sample) ? qint16(std::clamp(sample, -1.f, 1.f) * 32767.f) : 0;
            };
            for (int i = 0; i < count; ++i) {
                pcm[2 * i] = convert(left[i * stride]);
                pcm[2 * i + 1] = convert(right[i * stride]);
            }
            std::lock_guard lock(target->gate);
            if (target->samples)
                target->samples(reinterpret_cast<const char*>(pcm.data()), int(count) * 4);
        }
    }
    if (retained)
        CFRelease(retained);
}
@end

struct DesktopAudio::Impl {
    id output = nil;
};

DesktopAudio::DesktopAudio() : d(std::make_unique<Impl>()) {}
DesktopAudio::~DesktopAudio() {
    stop();
}

void DesktopAudio::start() {
    stop();
    if (@available(macOS 13.0, *)) {
        auto output = [KrugSoundReceiver new];
        output->target = std::make_shared<Receiver>();
        output->target->samples = [this](const char* data, int bytes) { push(data, bytes); };
        output->target->error = [this](QString s) { fail(std::move(s)); };
        d->output = output;
        __weak KrugSoundReceiver* weak = output;
        [SCShareableContent
            getShareableContentExcludingDesktopWindows:YES
                                   onScreenWindowsOnly:YES
                                     completionHandler:^(SCShareableContent* content, NSError* error) {
                                       dispatch_async(dispatch_get_main_queue(), ^{
                                         KrugSoundReceiver* sink = weak;
                                         if (!sink)
                                             return;
                                         SCDisplay* display = content.displays.firstObject;
                                         if (error || !display) {
                                             sink->target->failed("Разрешите Доскорду запись экрана и "
                                                                  "системного звука в настройках macOS.");
                                             return;
                                         }
                                         auto filter = [[SCContentFilter alloc] initWithDisplay:display
                                                                               excludingWindows:@[]];
                                         auto config = [SCStreamConfiguration new];
                                         config.capturesAudio = YES;
                                         config.excludesCurrentProcessAudio = YES;
                                         config.sampleRate = 48000;
                                         config.channelCount = 2;
                                         // Only attach an audio output. Qt handles the user's chosen video
                                         // source.
                                         config.width = 2;
                                         config.height = 2;
                                         config.minimumFrameInterval = CMTimeMake(1, 1);
                                         auto stream = [[SCStream alloc] initWithFilter:filter
                                                                          configuration:config
                                                                               delegate:sink];
                                         auto queue = dispatch_queue_create("chat.krug.screen-audio",
                                                                            DISPATCH_QUEUE_SERIAL);
                                         NSError* issue = nil;
                                         if (![stream addStreamOutput:sink
                                                                 type:SCStreamOutputTypeAudio
                                                   sampleHandlerQueue:queue
                                                                error:&issue]) {
                                             sink->target->failed(
                                                 "Не удалось открыть системный звук в macOS.");
                                             return;
                                         }
                                         sink.stream = stream;
                                         [stream startCaptureWithCompletionHandler:^(NSError* startError) {
                                           KrugSoundReceiver* current = weak;
                                           if (!current) {
                                               if (!startError)
                                                   [stream stopCaptureWithCompletionHandler:nil];
                                           } else if (startError)
                                               current->target->failed("Не удалось начать захват звука. "
                                                                       "Проверьте разрешения macOS.");
                                         }];
                                       });
                                     }];
    } else {
        fail("Для звука демонстрации нужна macOS 13 или новее.");
    }
}

void DesktopAudio::stop() {
    if (@available(macOS 13.0, *)) {
        KrugSoundReceiver* sink = d->output;
        if (!sink)
            return;
        d->output = nil;
        {
            std::lock_guard lock(sink->target->gate);
            sink->target->samples = {};
            sink->target->error = {};
        }
        auto stream = sink.stream;
        sink.stream = nil;
        [stream removeStreamOutput:sink type:SCStreamOutputTypeAudio error:nil];
        [stream stopCaptureWithCompletionHandler:nil];
    }
}
