#pragma once
#include "map.hpp"
#include "pilot.hpp"

namespace pilot {
enum class Phase { searching, following, stopping, arrived };

struct Navigator {
    Phase phase = Phase::searching;
    Guide locked{};
    uint64_t serial = 0;
    double elapsed = 0, stalled = 0, previousDistance = -1, parkingWait = 0;
    Point last{};
    bool requestedPark = false;

    // Advisor metres are scaled. This is a local braking estimate, not a bay position.
    static double metres(const Frame &f) {
        if (!(f.scale >= 1 && f.scale <= 100 && f.remaining >= 0 && std::isfinite(f.remaining))) return -1;
        return f.remaining / f.scale;
    }

    static bool canStart(const Frame &f) {
        return Driver{}.released(f) && f.gear > 0 && f.truck.speed <= 12 && metres(f) > 10;
    }

    static bool consistent(const Guide &a, const Guide &b) {
        const double epsilon = 1 + a.marker * 0.35;
        return std::abs(a.x - b.x) < epsilon && std::abs(a.y - b.y) < epsilon &&
               std::abs(a.marker - b.marker) < epsilon && std::abs(a.near - b.near) < 0.45;
    }

    // Return a log message on failure. The caller must neutralize *all* axes then.
    const char *update(Driver &d, const Frame &f, const MapSample &map, double dt) {
        elapsed += dt;
        d.parkPulse = false;
        const double v = f.truck.speed;
        if (requestedPark && f.parked && std::abs(v) < 0.25) {
            d = {};
            phase = Phase::arrived;
            return nullptr;
        }
        if (!d.released(f) || f.gear < 0 || v < -0.1 ||
            (previousDistance >= 0 && distance(f.truck, last) > 8 + v * dt))
            return "[RoutePilot] Manual input or invalid truck state. Take over.";
        last = f.truck;
        const double left = metres(f);
        const auto &g = map.guide;
        const bool current = map.serial && map.age >= 0 && map.age <= 0.25;
        if (phase != Phase::stopping) {
            if (map.failed) return "[RoutePilot] Cannot capture the game's navigation widget. Take over.";
            if (left < 0 || (left <= 12 && previousDistance > left + 14) ||
                (left == 0 && (previousDistance < 0 || previousDistance > 6)))
                return "[RoutePilot] Navigation distance lost. Take over.";
            previousDistance = left;
        }
        if (phase == Phase::searching) {
            if (!canStart(f)) return "[RoutePilot] Need forward gear, released controls and an active GPS route.";
            if (elapsed > 3) return "[RoutePilot] No stable arrow and red route in lower-right HUD. Take over.";
            if (!current || !g.valid()) { serial = 0; return nullptr; }
            if (map.serial == serial) return nullptr;
            const bool match = serial && consistent(locked, g) && std::abs(locked.far - g.far) < 0.55;
            serial = map.serial;
            locked = g;
            if (!match) return nullptr;
            phase = Phase::following;
        }
        if (phase == Phase::following) {
            if (!current) return "[RoutePilot] Stale navigation capture. Take over.";
            // The red line can end under the arrow. Only finish on a previously
            // confirmed approach, never on an arbitrary loss of the destination.
            const bool ranOut = !g.visible() && !locked.valid() && left <= 12;
            if (!ranOut && (!g.visible() || (!g.valid() && left > 25) || !consistent(locked, g)))
                return "[RoutePilot] Arrow or red route lost. Take over.";
            if (left <= 4 || ranOut) {
                phase = Phase::stopping;
                elapsed = 0;
            } else {
                locked = g;
                stalled = v < 0.35 || f.gear == 0 ? stalled + dt : 0;
                if (stalled > 4) return "[RoutePilot] No forward motion. Take over.";
                follow(d, f, g, left, dt);
                return nullptr;
            }
        }
        // Real automatic only. Pulse the toggle once, then await *telemetry*
        // confirmation instead of repeatedly toggling an unacknowledged brake.
        d.steer = d.throttle = 0;
        d.brake = std::clamp(0.22 + 0.19 * v, 0.22, 0.85);
        if (!requestedPark && std::abs(v) <= 0.10) requestedPark = d.parkPulse = true;
        if (requestedPark) parkingWait += dt;
        if (parkingWait > 1.0 || elapsed > 8) return "[RoutePilot] Stop not confirmed. Apply parking brake.";
        return nullptr;
    }

    // A near aim point controls steering; the more distant arcs anticipate bends.
    // Estimate map zoom from ribbon thickness and bound the effective lookahead.
    static void follow(Driver &d, const Frame &f, const Guide &g, double left, double dt) {
        const double v = f.truck.speed, mix = std::clamp((v - 3) / 12, 0.0, 0.6);
        const double angle = g.near + mix * (g.middle - g.near);
        const double look = std::clamp(8.0 / g.ribbon, 9.0, 16.0) * (1 + 0.65 * mix);
        const double curvature = 2 * std::sin(angle) / look;
        const double desired = std::clamp(std::atan(4.0 * curvature) / 0.60, -0.85, 0.85);
        const double slew = 2.0 * std::min(dt, 0.08);
        d.steer += std::clamp(desired - d.steer, -slew, slew);

        const double bend = std::max({std::abs(g.near), std::abs(g.middle), 0.8 * std::abs(g.far - g.near)});
        const double target = std::min({f.limit > 0 ? f.limit : 10.0, g.reach < 2.35 ? 3.0 : 10.0,
                                        std::max(3.0, 11 - 13 * bend), std::sqrt(2.3 * (left - 3))});
        d.throttle = f.gear > 0 ? std::clamp(0.08 + 0.2 * (target - v), 0.0, 0.48) : 0;
        d.brake = std::clamp((v - target - 0.4) * 0.28, 0.0, 0.75);
    }
};
} // namespace pilot
