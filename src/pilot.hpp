#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace pilot {
struct Point {
    double x, y, z, speed; // SCS world coordinates, metres and m/s
    bool valid() const {
        return std::abs(x) < 1e7 && std::abs(z) < 1e7 && std::abs(y) < 1e5 &&
               speed >= -0.2 && speed < 80;
    }
};
using Route = std::vector<Point>;
constexpr size_t minPoints = 16, maxPoints = 50000;

inline double distance(Point a, Point b) { return std::hypot(a.x - b.x, a.z - b.z); }

inline bool record(Route &path, Point p) {
    if (!p.valid() || path.size() >= maxPoints) return false;
    if (!path.empty()) {
        const double gap = distance(path.back(), p);
        if (gap > 8 || std::abs(p.y - path.back().y) > 3) return false;
        if (gap < 2) return true;
    }
    path.push_back(p);
    return true;
}

inline bool validRoute(const Route &path) {
    if (path.size() < minPoints || path.size() > maxPoints) return false;
    for (size_t i = 0; i < path.size(); ++i) {
        if (!path[i].valid()) return false;
        if (!i) continue;
        const double gap = distance(path[i - 1], path[i]);
        if (gap < 2 || gap > 8 || std::abs(path[i].y - path[i - 1].y) > 3) return false;
    }
    return true;
}

struct Frame {
    Point truck;
    double heading, limit, steer, throttle, brake, cruise;
    bool parked, engine;
    double remaining = -1, scale = 0;
    int gear = 0;
    double litres = -1, capacity = -1, rangeKm = -1;
    int restMinutes = INT32_MIN;
    bool fuelWarning = false;
    uint64_t tolls = 0;
};

struct Approach {
    size_t stop; // path.size() on the exit leg
    double toStop = 150, toEnd = 150;
};

struct Driver {
    size_t segment = 0;
    double steer = 0, throttle = 0, brake = 0;
    bool parkPulse = false, activate = false, enginePulse = false;

    // Steering telemetry is left-positive, the semantic axis right-positive.
    bool untouched(const Frame &f) const {
        return f.truck.valid() && f.cruise == 0 &&
               std::abs(f.steer + steer) < 0.25 && f.throttle >= 0 && f.throttle <= throttle + 0.18 &&
               f.brake >= 0 && f.brake <= brake + 0.08 && std::isfinite(f.heading) && std::isfinite(f.limit);
    }
    bool released(const Frame &f) const { return !f.parked && f.engine && untouched(f); }

    // Called with a validated route; a false result requires immediate disengagement.
    bool follow(const Route &path, const Frame &f, bool engaging, double dt, Approach *leg = nullptr) {
        const Point p = f.truck;
        if (!released(f) || p.speed < (leg ? -0.1 : engaging ? 2.0 : 1.0)) return false;

        // North is -Z, west is -X. Match by projection, height and direction. After
        // engagement search only nearby segments, not other passes through an intersection.
        const double h = f.heading * 6.283185307179586, s = std::sin(h), c = std::cos(h);
        const size_t end = engaging ? path.size() : std::min(path.size(), segment + 8);
        double best = engaging ? 2.0 : 3.0, offset = -1;
        for (size_t i = engaging ? 0 : segment; i + 1 < end; ++i) {
            const Point a = path[i], b = path[i + 1];
            const double len = distance(a, b), dx = (b.x - a.x) / len, dz = (b.z - a.z) / len;
            if (-s * dx - c * dz < 0.85) continue;
            const double t = std::clamp((p.x - a.x) * dx + (p.z - a.z) * dz, 0.0, len);
            const double error = std::hypot(p.x - a.x - dx * t, p.z - a.z - dz * t);
            if (error >= best || std::abs(p.y - a.y - (b.y - a.y) * t / len) > 2.5) continue;
            best = error;
            segment = i;
            offset = t;
        }
        if (offset < 0) return false;

        // Pure pursuit plus a braking envelope for recorded slowdowns and the route end.
        const double look = leg ? std::clamp(4.5 + 0.65 * p.speed, 5.0, 11.0)
                                : std::clamp(5.0 + 0.85 * p.speed, 7.0, 25.0);
        double target = f.limit > 0 ? std::min(f.limit, 20.0) : 20.0;
        double ahead = -offset, tx = path.back().x, tz = path.back().z;
        if (leg && leg->stop <= segment) leg->toStop = -offset;
        for (size_t i = segment + 1; i < path.size() && ahead < 150; ++i) {
            const Point a = path[i - 1], b = path[i];
            const double len = distance(a, b);
            if (ahead < look && ahead + len >= look) {
                tx = a.x + (b.x - a.x) * (look - ahead) / len;
                tz = a.z + (b.z - a.z) * (look - ahead) / len;
            }
            ahead += len;
            if (leg && i == leg->stop) leg->toStop = ahead;
            const double v = std::max(3.0, b.speed);
            target = std::min(target, std::sqrt(v * v + 3.0 * ahead));
        }
        if (ahead < 7) return false; // hand back before the end, never brake into reverse
        if (leg) {
            leg->toEnd = ahead;
            const double gap = std::max(0.0, leg->toStop - 0.35);
            target = std::min({target, 5.0, std::sqrt(1.9 * gap), 0.45 + gap * 0.6});
        }
        const double dx = tx - p.x, dz = tz - p.z;
        if (-s * dx - c * dz < 3) return false;
        const double k = 2 * (dx * c - dz * s) / (dx * dx + dz * dz);
        target = std::min({target, std::sqrt(1.6 / std::max(0.001, std::abs(k))),
                           std::sqrt(3.0 * (ahead - 5))});
        const double lock = leg ? 0.9 : 0.65;
        const double desired = std::clamp(std::atan(4.0 * k) / 0.60, -lock, lock);
        const double slew = 1.8 * std::min(dt, 0.08);
        steer += std::clamp(desired - steer, -slew, slew);
        if (leg) {
            throttle = f.gear > 0 ? std::clamp(0.07 + (target - p.speed) * 0.3, 0.0, 0.45) : 0;
            brake = std::clamp((p.speed - target - 0.25) * 0.36, 0.0, 0.85);
            if (leg->toStop <= 0.55) {
                throttle = 0;
                brake = std::clamp(0.35 + 0.18 * p.speed, 0.35, 0.85);
            }
        } else {
            throttle = std::clamp(0.1 + (target - p.speed) * 0.25, 0.0, 0.55);
            brake = std::clamp((p.speed - target - 0.4) * 0.2, 0.0, 0.65);
        }
        return true;
    }
};
} // namespace pilot
