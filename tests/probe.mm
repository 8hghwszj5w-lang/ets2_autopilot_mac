#include "map.hpp"
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <cstdio>
#include <cstring>
#include <vector>

// Optional offline check for HUD style / zoom, sharing the exact detector with the plugin.
int main(int argc, char **argv) {
    if (argc != 2) return 2;
    auto url = CFURLCreateFromFileSystemRepresentation(nullptr, (const UInt8 *)argv[1], strlen(argv[1]), false);
    auto src = CGImageSourceCreateWithURL(url, nullptr);
    CFRelease(url);
    if (!src) return 2;
    auto img = CGImageSourceCreateImageAtIndex(src, 0, nullptr);
    CFRelease(src);
    if (!img) return 2;
    const int h = std::min<size_t>(CGImageGetHeight(img), 1080);
    const int w = int(CGImageGetWidth(img) * h / CGImageGetHeight(img));
    if (w < h || w > 8192 || !h) return 2;
    std::vector<uint8_t> pixels(4 * w * h);
    auto space = CGColorSpaceCreateDeviceRGB();
    auto ctx = CGBitmapContextCreate(pixels.data(), w, h, 8, 4 * w, space,
                                    kCGBitmapByteOrder32Little | (CGBitmapInfo)kCGImageAlphaPremultipliedFirst);
    CGColorSpaceRelease(space);
    if (!ctx) return 2;
    CGContextDrawImage(ctx, CGRectMake(0, 0, w, h), img);
    CGContextRelease(ctx);
    CGImageRelease(img);
    const auto g = pilot::readMap({pixels.data(), w, h, size_t(w) * 4});
    if (!g.valid()) { std::puts("NO LOCK: show the heading-up navigation widget and red route."); return 1; }
    std::printf("LOCK: marker=(%d,%d) width=%d, bearings=%.1f / %.1f / %.1f deg, ribbon=%.2f, reach=%.2f\n",
                g.x, g.y, g.marker, g.near * 57.296, g.middle * 57.296, g.far * 57.296, g.ribbon, g.reach);
}
