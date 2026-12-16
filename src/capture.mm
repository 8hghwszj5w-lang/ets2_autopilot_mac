#import <AppKit/AppKit.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>
#include <dlfcn.h>
#include <mach/mach_time.h>
#include "platform.hpp"

// One object per engagement. Late callbacks cannot update the next session. Only
// a small value snapshot crosses threads; never call the SCS APIs off-thread.
API_AVAILABLE(macos(14.4))
@interface RPMapFeed : NSObject <SCStreamOutput, SCStreamDelegate> {
    SCStream *_stream;
    BOOL _stopped;
    pilot::MapSample _last;
    uint64_t _displayTime;
}
- (void)start:(CGWindowID)windowID;
- (pilot::MapSample)sample;
- (void)stop;
@end

@implementation RPMapFeed
- (void)start:(CGWindowID)windowID {
    [SCShareableContent getCurrentProcessShareableContentWithCompletionHandler:
        ^(SCShareableContent *content, NSError *error) {
        SCWindow *game = nil;
        for (SCWindow *win in content.windows) {
            if (win.windowID == windowID) { game = win; break; }
        }
        if (error || !game || game.frame.size.height < 360) {
            @synchronized (self) { self->_last.failed = true; }
            return;
        }
        auto filter = [[SCContentFilter alloc] initWithDesktopIndependentWindow:game];
        auto cfg = [SCStreamConfiguration new];
        const auto size = filter.contentRect.size;
        if (size.height <= 0 || size.width < size.height || size.width > 8 * size.height) {
            @synchronized (self) { self->_last.failed = true; }
            return;
        }
        cfg.height = std::min(1080.0, size.height * filter.pointPixelScale);
        cfg.width = cfg.height * size.width / size.height;
        cfg.minimumFrameInterval = CMTimeMake(1, 20);
        cfg.queueDepth = 3;
        cfg.ignoreShadowsSingleWindow = YES;
        cfg.showsCursor = NO;
        cfg.capturesAudio = NO;
        cfg.includeChildWindows = NO;
        cfg.pixelFormat = kCVPixelFormatType_32BGRA;
        auto stream = [[SCStream alloc] initWithFilter:filter configuration:cfg delegate:self];
        auto queue = dispatch_queue_create("RoutePilot.map", DISPATCH_QUEUE_SERIAL);
        @synchronized (self) {
            if (self->_stopped) return;
            if (![stream addStreamOutput:self type:SCStreamOutputTypeScreen sampleHandlerQueue:queue error:nil]) {
                self->_last.failed = true;
                return;
            }
            self->_stream = stream;
        }
        [stream startCaptureWithCompletionHandler:^(NSError *failure) {
            @synchronized (self) {
                if (failure) self->_last.failed = true;
                if (self->_stopped && !failure) [stream stopCaptureWithCompletionHandler:nil];
            }
        }];
    }];
}

- (void)stream:(SCStream *)stream didStopWithError:(NSError *)error {
    @synchronized (self) { _last.failed = true; }
}

- (void)stream:(SCStream *)stream didOutputSampleBuffer:(CMSampleBufferRef)sample ofType:(SCStreamOutputType)type {
    @autoreleasepool {
        if (type != SCStreamOutputTypeScreen || !CMSampleBufferIsValid(sample)) return;
        NSArray *items = (__bridge NSArray *)CMSampleBufferGetSampleAttachmentsArray(sample, false);
        NSDictionary *info = items.firstObject;
        if ([info[SCStreamFrameInfoStatus] integerValue] != SCFrameStatusComplete) return;
        const uint64_t time = [info[SCStreamFrameInfoDisplayTime] unsignedLongLongValue];
        const auto buffer = CMSampleBufferGetImageBuffer(sample);
        if (!time || !buffer || CVPixelBufferGetPixelFormatType(buffer) != kCVPixelFormatType_32BGRA ||
            CVPixelBufferLockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) return;
        pilot::Guide guide;
        try {
            guide = pilot::readMap({static_cast<const uint8_t *>(CVPixelBufferGetBaseAddress(buffer)),
                                    int(CVPixelBufferGetWidth(buffer)), int(CVPixelBufferGetHeight(buffer)),
                                    CVPixelBufferGetBytesPerRow(buffer)});
        } catch (...) { guide = {}; }
        CVPixelBufferUnlockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly);
        @synchronized (self) {
            if (!_stopped && time > _displayTime) {
                _last.guide = guide;
                ++_last.serial;
                _displayTime = time;
            }
        }
    }
}

- (pilot::MapSample)sample {
    @synchronized (self) {
        auto snapshot = _last;
        if (_displayTime) {
            mach_timebase_info_data_t base;
            mach_timebase_info(&base);
            const uint64_t now = mach_absolute_time();
            snapshot.age = double(now - std::min(now, _displayTime)) * base.numer / base.denom * 1e-9;
        }
        return snapshot;
    }
}

- (void)stop {
    SCStream *stream;
    @synchronized (self) {
        _stopped = YES;
        stream = _stream;
        _stream = nil;
    }
    [stream removeStreamOutput:self type:SCStreamOutputTypeScreen error:nil];
    [stream stopCaptureWithCompletionHandler:nil];
}
@end

namespace pilot {
static RPMapFeed *feed API_AVAILABLE(macos(14.4));

bool startMap() {
    if (@available(macOS 14.4, *)) {
        NSWindow *win = NSApp.keyWindow ?: NSApp.mainWindow;
        if (!win || !win.visible || win.windowNumber <= 0) return false;
        // SCS can unload its plugin before a pending stream completion returns.
        // Hold one process-lifetime reference, only after the first GPS request.
        static void *const image = []() -> void * {
            Dl_info info{};
            if (!dladdr(reinterpret_cast<const void *>(&startMap), &info) || !info.dli_fname) return nullptr;
            return dlopen(info.dli_fname, RTLD_NOLOAD | RTLD_LOCAL | RTLD_LAZY);
        }();
        if (!image) return false;
        feed = [RPMapFeed new];
        [feed start:CGWindowID(win.windowNumber)];
        return true;
    }
    return false;
}

MapSample mapSample() {
    if (@available(macOS 14.4, *)) {
        if (feed) return [feed sample];
    }
    return {{}, 0, 0, true};
}

void stopMap() {
    if (@available(macOS 14.4, *)) {
        [feed stop];
        feed = nil;
    }
}
} // namespace pilot
