#include "navigation.hpp"
#include <cassert>
#include <cstdio>

using namespace pilot;
namespace {
// Synthetic heading-up widget in a padded BGRA surface; no user or game assets.
struct HUD {
    static constexpr int w = 640, h = 360, stride = w * 4 + 8, cx = 578, cy = 303;
    std::vector<uint8_t> pixels = std::vector<uint8_t>(stride * h);
    void point(int x, int y, int r, int g, int b) {
        if (x < 0 || x >= w || y < 0 || y >= h) return;
        auto *p = pixels.data() + y * stride + x * 4;
        p[0] = b; p[1] = g; p[2] = r; p[3] = 255;
    }
    void red(double lateral, double forward) {
        for (int i = -4; i <= 4; ++i)
            for (int j = -4; j <= 4; ++j)
                if (i*i + j*j <= 16) point(cx + std::lround(lateral) + i, cy - std::lround(forward) + j, 213, 18, 24);
    }
    void arrow(int x = cx) {
        for (int i = 0; i <= 10; ++i)
            for (int j = -i * 3 / 5; j <= i * 3 / 5; ++j) point(x + j, cy + i - 5, 25, 144, 238);
    }
    Guide read() const { return readMap({pixels.data(), w, h, stride}); }
};

Guide vision() {
    assert(!readMap({nullptr, 640, 360, 0}).valid());
    HUD plain;
    plain.arrow();
    assert(!plain.read().valid());
    HUD line;
    for (int i = 0; i < 60; ++i) line.red(0, i);
    assert(!line.read().valid());
    line.arrow();
    for (int i = -3; i <= 3; ++i)
        for (int j = 0; j < 5; ++j) line.point(HUD::cx + i, HUD::cy - 18 - j, 8, 235, 12);
    const auto g = line.read();
    assert(g.valid() && g.reach > 3 && std::abs(g.near) < 0.02 && std::abs(g.far) < 0.02);
    for (int i = 0; i < 60; ++i) line.red(-30, i);
    line.arrow(HUD::cx - 30);
    assert(!line.read().valid()); // two competing route markers
    HUD fork;
    for (int i = 0; i < 60; ++i) {
        const double branch = std::max(0, i - 14) * 0.7;
        fork.red(branch, i);
        fork.red(-branch, i);
    }
    fork.arrow();
    assert(!fork.read().valid()); // two equally plausible red branches
    for (int sign : {-1, 1}) {
        HUD corner;
        for (int i = 0; i < 60; ++i) {
            corner.red(0, std::min(i, 22));
            corner.red(sign * i, 22);
        }
        corner.arrow();
        const auto turn = corner.read();
        assert(turn.valid() && std::abs(turn.near) < 0.1 && turn.far * sign > 0.5);
    }
    return g;
}

void timeouts(Guide g) {
    Frame f{{0, 0, 0, 0}, 0, 0, 0, 0, 0, 0, false, true, 60, 3, 1};
    for (int test = 0; test < 3; ++test) {
        Navigator nav;
        Driver d;
        const char *error = nullptr;
        int pulses = 0;
        for (unsigned i = 1; i <= 110 && !error; ++i) {
            f.remaining = test == 2 ? (i > 2 ? 9 : 36) : 60;
            error = nav.update(d, f, {g, test == 0 ? 1 : i}, 0.05);
            pulses += d.parkPulse;
        }
        assert(error && pulses == (test == 2 ? 1 : 0)); // frozen frame, stall, brake not confirmed
    }
}

// Closed loop: world path -> rotating HUD -> pixel detector -> controls ->
// bicycle physics -> telemetry. The driver only receives the image and GPS distance.
void trip(int sign) {
    Route route;
    constexpr double radius = 23, turn = 1.57079632679 * radius;
    for (int i = 0; i <= 300; ++i) {
        const double s = 0.5 * i - 50;
        const double a = std::clamp(s, 0.0, turn) / radius;
        route.push_back({sign * (radius * (1 - std::cos(a)) + std::max(0.0, s - turn)), 0,
                         -50 - std::min(0.0, s) - radius * std::sin(a), 0});
    }
    Frame f{{0, 0, 0, 0}, 0, 9, 0, 0, 0, 0, false, true, 0, 3, 1};
    Navigator nav;
    Driver d;
    HUD hud;
    size_t nearest = 0;
    double yaw = 0, worst = 0;
    constexpr double dt = 0.05;
    int pulses = 0;
    for (unsigned i = 1; i <= 1500; ++i) {
        auto &p = f.truck;
        while (nearest + 1 < route.size() && distance(p, route[nearest+1]) < distance(p, route[nearest])) ++nearest;
        worst = std::max(worst, distance(p, route[nearest]));
        f.remaining = (route.size() - 1 - nearest) * 0.5 * f.scale;
        std::fill(hud.pixels.begin(), hud.pixels.end(), 0);
        for (const Point &pt : route) {
            const double dx = pt.x - p.x, dz = pt.z - p.z;
            hud.red(1.2 * (dx * std::cos(yaw) + dz * std::sin(yaw)),
                    1.2 * (dx * std::sin(yaw) - dz * std::cos(yaw)));
        }
        hud.arrow();
        auto guide = hud.read();
        if (const auto *error = nav.update(d, f, {guide, i}, dt)) {
            std::fprintf(stderr, "%s frame=%u, left=%.1f m, error=%.1f, reach=%.2f\n",
                         error, i, f.remaining / f.scale, worst, guide.reach);
            assert(false);
        }
        if (nav.phase == Phase::arrived) break;
        assert(d.throttle * d.brake == 0 && p.speed < 10.5);
        f.steer = -d.steer; f.throttle = d.throttle; f.brake = d.brake;
        if (d.parkPulse) { assert(p.speed <= 0.1); ++pulses; f.parked = true; }
        p.speed = std::max(0.0, p.speed + dt * (3.3 * d.throttle - 6.5 * d.brake - 0.12 - 0.03 * p.speed));
        yaw += dt * p.speed * std::tan(0.60 * d.steer) / 4;
        f.heading = -yaw / 6.283185307;
        p.x += dt * p.speed * std::sin(yaw);
        p.z -= dt * p.speed * std::cos(yaw);
    }
    assert(nav.phase == Phase::arrived && pulses == 1 && f.truck.speed <= 0.1 && worst < 3);
    assert(distance(f.truck, route.back()) < 12 && std::abs(yaw - sign * 1.5708) < 0.15);
    std::printf("OK: simulated 150 m %s trip, peak tracking error %.2f m, stopped %.2f m before GPS end\n",
                sign < 0 ? "left" : "right", worst, distance(f.truck, route.back()));
}
} // namespace

Guide navigationTests() {
    auto g = vision();
    timeouts(g);
    trip(-1);
    trip(1);
    return g;
}
