#import <AppKit/AppKit.h>
#include <IOKit/hidsystem/IOLLEvent.h>
#include "platform.hpp"

namespace pilot {
Key hotkey() {
    if (![NSApp isActive]) return Key::cancel;
    const auto flags = [NSEvent modifierFlags];
    if (flags & NSEventModifierFlagCommand) return Key::cancel;
    constexpr auto shift = NSEventModifierFlagShift, ctrl = NSEventModifierFlagControl;
    constexpr auto option = NSEventModifierFlagOption;
    const auto keys = flags & (shift | ctrl | option);
    if (keys == (shift | ctrl)) return Key::record;
    if (keys == (shift | option)) return Key::drive;
    // Right Option can toggle the game's lane assistant. Ignore it when the
    // keyboard reports sided modifiers; some keyboards only send generic flags.
    if (keys == option && !(flags & NX_DEVICERALTKEYMASK)) return Key::option;
    return keys ? Key::partial : Key::released;
}

void sound(Cue cue) {
    @autoreleasepool {
        NSString *names[] = {@"Tink", @"Glass", @"Ping", @"Basso", @"Pop", @"Hero",
                             @"Morse", @"Purr", @"Bottle", @"Blow", @"Funk", @"Submarine"};
        [[NSSound soundNamed:names[static_cast<int>(cue)]] play];
    }
}

static NSString *folder() {
    return [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Application Support/ETS2RoutePilot"];
}

// Single local route, versioned layout: four doubles per point. No game files are edited.
static_assert(sizeof(Point) == 32);
bool save(const Route &path) {
    @autoreleasepool {
        if (![[NSFileManager defaultManager] createDirectoryAtPath:folder()
              withIntermediateDirectories:YES attributes:nil error:nil]) return false;
        NSData *data = [NSData dataWithBytes:path.data() length:path.size() * sizeof(Point)];
        return [data writeToFile:[folder() stringByAppendingPathComponent:@"route-v1.bin"] atomically:YES];
    }
}

Route load() {
    @autoreleasepool {
        NSString *file = [folder() stringByAppendingPathComponent:@"route-v1.bin"];
        const auto size = [[[NSFileManager defaultManager] attributesOfItemAtPath:file error:nil] fileSize];
        if (size < minPoints * sizeof(Point) || size > maxPoints * sizeof(Point) || size % sizeof(Point)) return {};
        NSData *data = [NSData dataWithContentsOfFile:file];
        if (data.length != size) return {};
        Route result(size / sizeof(Point));
        [data getBytes:result.data() length:size];
        return result;
    }
}

bool loadStations(Stations &sites, bool learned) {
    @autoreleasepool {
        NSString *file = [folder() stringByAppendingPathComponent:learned ? @"learned.rps" : @"map.rps"];
        auto manager = [NSFileManager defaultManager];
        sites.clear();
        if (![manager fileExistsAtPath:file]) return true;
        const auto size = [[manager attributesOfItemAtPath:file error:nil] fileSize];
        if (!size || size > maxIndexBytes) return false;
        NSData *data = [NSData dataWithContentsOfFile:file];
        return data.length == size && decodeStations(static_cast<const uint8_t *>(data.bytes), size, sites);
    }
}

bool saveStation(const Station &s) {
    @autoreleasepool {
        Stations sites;
        if (!loadStations(sites, true) || !remember(sites, s)) return false;
        const auto bytes = encodeStations(sites);
        if (bytes.empty() || ![[NSFileManager defaultManager] createDirectoryAtPath:folder()
             withIntermediateDirectories:YES attributes:nil error:nil]) return false;
        NSData *data = [NSData dataWithBytes:bytes.data() length:bytes.size()];
        return [data writeToFile:[folder() stringByAppendingPathComponent:@"learned.rps"] atomically:YES];
    }
}
} // namespace pilot

#include <dlfcn.h>
using pilot::hud;
using pilot::Dashboard;
@interface RPPanel : NSPanel
@property NSTextField *statusLine, *detail, *speedLine;
@property NSButton *startButton;
@end
@implementation RPPanel
- (BOOL)canBecomeKeyWindow { return NO; }
- (void)action:(NSButton *)button {
    if (button.tag >= 3) {
        hud.adjust(int(button.tag - 10));
    } else if (button.tag == 2) hud.command = 2;
    else if (NSApp.active && !hud.state && Dashboard::now()-hud.heartbeat < 350) {
        hud.requestTime = Dashboard::now();
        int idle = 0;
        hud.command.compare_exchange_strong(idle, 1);
    }
}
- (void)refresh {
    if (!NSApp.active) { [self orderOut:nil]; return; }
    if (!self.visible) [self orderFrontRegardless];
    NSArray *states = @[@"手动", @"录制", @"回放", @"站内", @"搜索红线", @"GPS 跟驶", @"停车中"];
    NSArray *signals = @[@"捕获失败 · 检查录屏权限", @"等待画面", @"画面过期", @"未识别红线", @"红线可见"];
    int state = hud.state;
    BOOL live = Dashboard::now()-hud.heartbeat < 350;
    self.startButton.enabled = live && !state;
    self.statusLine.stringValue = [NSString stringWithFormat:@"ROUTE PILOT    /    %@", live ? states[state] : @"暂停 · 等待遥测"];
    self.speedLine.stringValue = [NSString stringWithFormat:@"%@ km/h    限速 %d", live ? @(hud.speed.load()) : @"—", hud.cap.load()];
    self.detail.stringValue = [NSString stringWithFormat:@"%@%s", state==4 || state==5 ? [signals[hud.signal+1] stringByAppendingString:@" · "] : @"", hud.note.load()];
}
@end
namespace pilot {
void dashboard(bool show) {
    static void *pin = []() -> void * {
        Dl_info info{};
        if (!dladdr(reinterpret_cast<void *>(&dashboard), &info)) return nullptr;
        return dlopen(info.dli_fname, RTLD_NOLOAD | RTLD_LOCAL | RTLD_LAZY);
    }();
    if (!pin) return;
    dispatch_async(dispatch_get_main_queue(), ^{
        static RPPanel *panel;
        static NSTimer *timer;
        [timer invalidate]; timer = nil;
        [panel orderOut:nil]; panel = nil;
        if (!show) return;
        NSRect screen = NSScreen.mainScreen.visibleFrame;
        panel = [[RPPanel alloc] initWithContentRect:NSMakeRect(screen.origin.x+24, NSMaxY(screen)-256, 326, 230)
            styleMask:NSWindowStyleMaskBorderless | NSWindowStyleMaskNonactivatingPanel backing:NSBackingStoreBuffered defer:NO];
        panel.level = NSFloatingWindowLevel;
        panel.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary;
        panel.movableByWindowBackground = YES;
        panel.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
        panel.backgroundColor = [NSColor colorWithRed:.045 green:.085 blue:.13 alpha:.95];
        auto label = ^(int y, int h, int size) {
            NSTextField *l = [NSTextField wrappingLabelWithString:@""];
            l.frame = NSMakeRect(16,y,294,h);
            l.font = [NSFont systemFontOfSize:size weight:NSFontWeightMedium];
            l.textColor = NSColor.whiteColor;
            [panel.contentView addSubview:l]; return l;
        };
        panel.statusLine = label(193,23,14);
        panel.statusLine.textColor = NSColor.systemMintColor;
        panel.speedLine = label(154,30,20);
        panel.detail = label(51,61,13);
        NSArray *titles = @[@"启动 GPS", @"停止接管", @"−5", @"−1", @"+1", @"+5"];
        const int tags[] = {1, 2, 5, 9, 11, 15};
        for (int i=0;i<6;i++) {
            NSButton *b = [NSButton buttonWithTitle:titles[i] target:panel action:@selector(action:)];
            b.tag = tags[i];
            b.frame = i<2 ? NSMakeRect(12+i*152,10,150,34) : NSMakeRect(12+(i-2)*76,116,74,32);
            if (!i) panel.startButton = b;
            [panel.contentView addSubview:b];
        }
        timer = [NSTimer scheduledTimerWithTimeInterval:.15 repeats:YES block:^(NSTimer *) { [panel refresh]; }];
    });
}
}
