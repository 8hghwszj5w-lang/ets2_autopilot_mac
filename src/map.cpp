#include "map.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace pilot {
namespace {
struct Pixel {
    int r, g, b;
    bool blue() const { return b > 125 && b > r + 52 && b > g + 18 && g > r + 12; }
    bool red() const { return r > 108 && r > b + 52 && 5 * r > 8 * g && r > g + 46; }
    bool green() const { return g > 110 && g > r + 38 && g > b + 35; }
};

Pixel at(Image im, int x, int y) {
    if (x < 0 || y < 0 || x >= im.width || y >= im.height) return {};
    const auto *p = im.bgra + y * im.stride + 4 * x;
    return {p[2], p[1], p[0]};
}

// Scan *arcs*, not rows: a route bending across the screen is still traceable.
// The green navigation chevrons can obscure the middle of the red ribbon.
struct Band { double angle = 0, width = 0; bool red = false, ambiguous = false; };
Band arc(Image im, const Guide &g, double radius, double previous, bool first) {
    constexpr double rad = 0.01745329252;
    const double px = radius * g.marker;
    const int gap = std::max(1, int(0.065 / (rad * radius)));
    int begin = -1000, end = -1000, red = 0;
    Band best, runnerUp;
    double score = first ? 0.98 : 0.38, next = score;
    for (int i = -86; i <= 87 + gap; ++i) {
        if (i <= 86) {
            const auto p = at(im, g.x + int(std::lround(px * std::sin(i * rad))),
                              g.y - int(std::lround(px * std::cos(i * rad))));
            if (p.red() || p.green()) {
                if (begin == -1000) begin = i;
                end = i;
                red += p.red();
                continue;
            }
        }
        if (begin == -1000 || i - end <= gap) continue;
        const double width = (end - begin + 1) * rad * radius;
        const double angle = (begin + end) * 0.5 * rad;
        const double cost = std::abs(angle - previous) + (red ? 0 : 0.1);
        if (width >= 0.10 && width < 1.85 && cost < next) {
            next = cost;
            runnerUp = {angle, width, red * 6 > end - begin};
            if (next < score) {
                std::swap(score, next);
                std::swap(best, runnerUp);
            }
        }
        begin = -1000;
        red = 0;
    }
    best.ambiguous = best.red && runnerUp.red && next - score < 0.12 &&
                     std::abs(best.angle - runnerUp.angle) > 0.30;
    return best;
}

Guide trace(Image im, Guide g) {
    int count = 0, reds = 0, gaps = 0;
    double previous = 0, widths = 0;
    std::array<double, 3> angles{}, weights{};
    for (int i = 0; i < 16; ++i) {
        const double radius = 0.55 + i * 0.2;
        const Band band = arc(im, g, radius, previous, !count);
        if (band.ambiguous) return {};
        if (!band.width) {
            if (++gaps >= 3) break;
            continue;
        }
        gaps = 0;
        if (++count <= 5) widths += band.width;
        reds += band.red;
        g.reach = radius;
        previous = band.angle;
        // Average across adjacent arcs to reduce single-pixel steering jitter.
        constexpr double distances[] = {1.0, 1.65, 2.85};
        for (int j = 0; j < 3; ++j) {
            const double weight = std::max(0.0, 1.0 - std::abs(radius - distances[j]) / (j == 2 ? 1.15 : 0.56));
            angles[j] += weight * band.angle;
            weights[j] += weight;
        }
    }
    // As the destination moves under the marker only a short stub remains. It
    // can finish a confirmed approach but must never acquire a new route.
    if (count < 2 || reds < 2 || weights[0] < 0.7) return {};
    if (g.reach >= 1.5 && (count < 5 || reds < 3 || weights[1] < 0.5)) return {};
    g.near = angles[0] / weights[0];
    g.middle = weights[1] >= 0.5 ? angles[1] / weights[1] : g.near;
    g.far = weights[2] >= 0.5 ? angles[2] / weights[2] : previous;
    g.ribbon = widths / std::min(5, count);
    return g;
}
} // namespace

Guide readMap(Image im) {
    if (!im.bgra || im.height < 360 || im.height > 8192 || im.width < im.height ||
        im.width > 32768 || im.stride < size_t(im.width) * 4) return {};
    // Only inspect the lower-right HUD. Look for an upright, tapered blue marker
    // followed by a continuous route. Dark dashboard screens are not a fallback.
    const int h = im.height, side = h * 3 / 10;
    const int left = im.width - side - h / 25, top = h - side - h / 30;
    const int stride = side + 2;
    std::vector<uint8_t> mask(stride * stride);
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x)
            mask[(y + 1) * stride + x + 1] = at(im, left + x, top + y).blue();

    Guide found;
    std::vector<int> work;
    for (int start = 0; start < int(mask.size()); ++start) {
        if (!mask[start]) continue;
        int x0 = side, x1 = 0, y0 = side, y1 = 0;
        work.clear();
        work.push_back(start);
        mask[start] = 0;
        for (size_t i = 0; i < work.size(); ++i) {
            const int index = work[i], x = index % stride, y = index / stride;
            x0 = std::min(x0, x); x1 = std::max(x1, x);
            y0 = std::min(y0, y); y1 = std::max(y1, y);
            for (int d : {-stride, -1, 1, stride}) {
                if (mask[index + d]) {
                    mask[index + d] = 0;
                    work.push_back(index + d);
                }
            }
        }
        const int w = x1 - x0 + 1, height = y1 - y0 + 1;
        if (w < std::max(5, h / 100) || w > h / 20 || height < 4 || height > 1.5 * w ||
            height < 0.34 * w || work.size() < 0.22 * w * height || work.size() > 0.93 * w * height) continue;
        int upper = 0, lower = 0, apex = 0;
        for (int index : work) {
            const int y = index / stride - y0;
            if (y < height / 3) { ++upper; apex += index % stride; }
            if (y >= height * 2 / 3) ++lower;
        }
        const int mid = (x0 + x1) / 2;
        if (!upper || lower <= upper || std::abs(double(apex) / upper - mid) > 0.22 * w) continue;
        auto candidate = trace(im, {left + mid - 1, top + (y0 + y1) / 2 - 1, w});
        if (!candidate.visible()) continue;
        if (found.visible()) return {}; // ambiguous marker, do not guess
        found = candidate;
    }
    return found;
}
} // namespace pilot
