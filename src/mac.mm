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
        NSString *names[] = {@"Tink", @"Glass", @"Ping", @"Basso", @"Pop", @"Hero"};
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
} // namespace pilot
