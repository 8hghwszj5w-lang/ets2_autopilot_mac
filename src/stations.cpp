#include "stations.hpp"
#include <cstring>
#include <zlib.h>

namespace pilot {
bool validStation(const Station &s) {
    if (s.path.size() > maxSitePoints || s.stops.empty() || s.stops.size() > maxStops || !validRoute(s.path))
        return false;
    size_t minIndex = 10;
    for (auto [i, kind] : s.stops) {
        if (i < minIndex || size_t(i) + 10 >= s.path.size() || kind < Kind::check || kind > Kind::rest) return false;
        minIndex = size_t(i) + 4;
    }
    return true;
}

bool needed(Kind kind, const Frame &f) {
    if (kind == Kind::fuel)
        return f.litres >= 0 && std::isfinite(f.litres) &&
               (f.fuelWarning || (f.rangeKm > 0 && f.rangeKm <= 150) ||
                (f.capacity > 0 && std::isfinite(f.capacity) && f.litres <= 0.2 * f.capacity));
    if (kind == Kind::rest) return f.restMinutes >= -1440 && f.restMinutes <= 90;
    return true; // Customs and tolls are mandatory on this path.
}

const Station *entrance(const Stations &sites, const Frame &f, const Station *exclude) {
    const auto p = f.truck;
    if (!p.valid() || f.gear <= 0 || p.speed < -0.05 || p.speed > 12 || !std::isfinite(f.heading)) return nullptr;
    const double h = f.heading * 6.283185307179586, fx = -std::sin(h), fz = -std::cos(h);
    const Station *best = nullptr;
    double error = 1.85;
    for (const auto &s : sites) {
        if (&s == exclude) continue;
        const auto &r = s.path;
        // Only the entry corridor can initiate a visit, never a nearby pump or exit.
        if (distance(p, r.front()) > 14 || !std::any_of(s.stops.begin(), s.stops.end(),
                [&](Stop stop) { return needed(stop.kind, f); })) continue;
        for (size_t i = 0; i < 6; ++i) {
            const auto a = r[i], b = r[i + 1];
            const double len = distance(a, b), dx = (b.x - a.x) / len, dz = (b.z - a.z) / len;
            if (fx * dx + fz * dz < 0.95) continue;
            const double t = std::clamp((p.x - a.x) * dx + (p.z - a.z) * dz, 0.0, len);
            if (std::abs(p.y - a.y - (b.y - a.y) * t / len) > 2.5) continue;
            const double e = std::hypot(p.x - a.x - t * dx, p.z - a.z - t * dz);
            if (e < error) { error = e; best = &s; }
        }
    }
    return best;
}

bool mark(Route &r, std::vector<Stop> &stops, Point p) {
    if (!p.valid() || std::abs(p.speed) > 0.1 || r.size() < 11 || r.size() > maxSitePoints) return false;
    const size_t i = r.size() - 1;
    if (!stops.empty() && stops.back().index == i) {
        if (stops.back().kind == Kind::rest) stops.pop_back();
        else stops.back().kind = Kind(uint32_t(stops.back().kind) + 1);
        return true;
    }
    if (stops.size() == maxStops || (!stops.empty() && i < stops.back().index + 4)) return false;
    // Recording normally samples every two metres. Pin the exact interaction position.
    const double gap = distance(r[i - 1], p);
    if (gap < 2 || gap > 8 || std::abs(r[i - 1].y - p.y) > 3) return false;
    r[i] = p;
    stops.push_back({uint32_t(i), Kind::check});
    return true;
}

bool remember(Stations &sites, const Station &s) {
    if (!validStation(s)) return false;
    for (auto &old : sites) {
        if (distance(s.path.front(), old.path.front()) < 3 && distance(s.path[5], old.path[5]) < 3 &&
            std::abs(s.path.front().y - old.path.front().y) < 2) {
            old = s;
            return true;
        }
    }
    if (sites.size() >= maxStations) return false;
    sites.push_back(s);
    return true;
}

// Little-endian Mac layout. Validate every count before allocating. Never publish
// a partial file: a truncated list could otherwise silently omit a mandatory stop.
static_assert(sizeof(Stop) == 8 && sizeof(Point) == 32);
static constexpr uint32_t magic = 0x31535052; // RPS1
bool decodeStations(const uint8_t *data, size_t size, Stations &sites) {
    if (!data || size < 12 || size > maxIndexBytes) return false;
    uint32_t header[3];
    std::memcpy(header, data, sizeof header);
    if (header[0] != magic || header[1] != crc32(0, data + 8, size - 8) || header[2] > maxStations) return false;
    size_t pos = sizeof header;
    Stations out;
    for (size_t i = 0; i < header[2]; ++i) {
        uint32_t counts[2];
        if (size - pos < sizeof counts) return false;
        std::memcpy(counts, data + pos, sizeof counts);
        pos += sizeof counts;
        if (counts[0] < minPoints || counts[0] > maxSitePoints || !counts[1] || counts[1] > maxStops) return false;
        const size_t points = counts[0] * sizeof(Point), stops = counts[1] * sizeof(Stop);
        if (size - pos < points + stops) return false;
        auto &s = out.emplace_back();
        s.path.resize(counts[0]);
        s.stops.resize(counts[1]);
        std::memcpy(s.stops.data(), data + pos, stops);
        std::memcpy(s.path.data(), data + pos + stops, points);
        pos += stops + points;
        if (!validStation(s)) return false;
    }
    if (pos != size) return false;
    sites = std::move(out);
    return true;
}

std::vector<uint8_t> encodeStations(const Stations &sites) {
    if (sites.size() > maxStations) return {};
    std::vector<uint8_t> bytes;
    auto append = [&](const void *p, size_t size) {
        auto *start = static_cast<const uint8_t *>(p);
        bytes.insert(bytes.end(), start, start + size);
    };
    const uint32_t header[] = {magic, 0, uint32_t(sites.size())};
    append(header, sizeof header);
    for (const auto &s : sites) {
        if (!validStation(s)) return {};
        const uint32_t counts[] = {uint32_t(s.path.size()), uint32_t(s.stops.size())};
        append(counts, sizeof counts);
        append(s.stops.data(), s.stops.size() * sizeof(Stop));
        append(s.path.data(), s.path.size() * sizeof(Point));
        if (bytes.size() > maxIndexBytes) return {};
    }
    const uint32_t crc = crc32(0, bytes.data() + 8, bytes.size() - 8);
    std::memcpy(bytes.data() + 4, &crc, 4);
    return bytes;
}

void Visit::enter(const Station &s, Driver &d, const Frame &f) {
    site = &s;
    d.segment = next = 0;
    last = f.truck;
    refuel = needed(Kind::fuel, f);
    rest = needed(Kind::rest, f);
    selectStop(f);
}

void Visit::selectStop(const Frame &f) {
    tolls = f.tolls;
    while (next < site->stops.size()) {
        const auto kind = site->stops[next].kind;
        if ((kind == Kind::fuel && !refuel) || (kind == Kind::rest && !rest)) ++next;
        else break;
    }
    transition(next == site->stops.size() ? Stage::exit : Stage::approach);
}

const char *Visit::drive(Driver &d, const Frame &f, Navigator &gps, const MapSample &map, double dt) {
    const auto &path = site->path;
    Approach leg{stage == Stage::exit ? path.size() : site->stops[next].index};
    if (!d.follow(path, f, false, dt, &leg)) return "[RoutePilot] Station route lost. Take over.";
    const double speed = std::abs(f.truck.speed);
    stalled = speed < 0.2 || f.gear == 0 ? stalled + dt : 0;
    if (stalled > 5) return "[RoutePilot] No forward motion at station. Take over.";
    if (stage == Stage::exit) {
        // The route advisor may recompute or vanish off the main road. Keep
        // steering on the exit while acquiring TWO new, matching GPS frames.
        if (leg.toEnd > 16 || !map.serial || !(map.age >= 0 && map.age <= .25) ||
            f.gear <= 0 || Navigator::metres(f) <= 10) {
            gps.serial = map.serial;
            gps.locked = {};
        } else if (map.serial != gps.serial) {
            const auto &g = map.guide;
            const bool match = g.valid() && gps.locked.valid() && std::abs(g.near) < .65 &&
                               std::abs(gps.locked.near) < .65 && Navigator::consistent(gps.locked, g) &&
                               std::abs(gps.locked.far - g.far) < .55;
            gps.serial = map.serial;
            gps.locked = g;
            if (match) {
                gps.previousDistance = Navigator::metres(f);
                gps.last = f.truck;
                gps.stalled = 0;
                gps.phase = Phase::following;
                completed = site;
                site = nullptr;
                return nullptr;
            }
        }
        if (leg.toEnd < 9) return "[RoutePilot] Cannot reacquire GPS on station exit. Take over.";
    } else if (leg.toStop <= .55) {
        if (d.segment > leg.stop || distance(f.truck, path[leg.stop]) > 1.6)
            return "[RoutePilot] Missed interaction point. Take over.";
        if (speed <= .10) {
            d.parkPulse = true;
            transition(Stage::parking);
        }
    }
    return nullptr;
}

const char *Visit::update(Driver &d, const Frame &f, Navigator &gps, const MapSample &map, double dt, bool clear) {
    d.parkPulse = d.enginePulse = d.activate = false;
    if (!site || map.failed || !d.untouched(f) || f.gear < 0 || !(dt >= 0 && dt <= .25) ||
        distance(last, f.truck) > 8 + std::abs(f.truck.speed) * dt || std::abs(last.y - f.truck.y) > 3)
        return "[RoutePilot] Station control interrupted. Take over.";
    last = f.truck;
    elapsed += dt;
    if (stage == Stage::exit) return drive(d, f, gps, map, dt);
    const auto [index, kind] = site->stops[next];
    const bool service = kind == Kind::fuel || kind == Kind::rest;
    if ((kind == Kind::fuel && (f.litres < 0 || !std::isfinite(f.litres))) ||
        (kind == Kind::rest && (f.restMinutes < -1440 || f.restMinutes > 1440)))
        return "[RoutePilot] Service telemetry unavailable. Take over.";
    if (stage == Stage::approach) return drive(d, f, gps, map, dt);

    // One pulse per toggle. A skipped/missing acknowledgement must not turn a
    // brake or an engine back on/off. Never activate while rolling or displaced.
    if (std::abs(f.truck.speed) > .15 || distance(f.truck, site->path[index]) > 1.6 ||
        std::abs(f.truck.y - site->path[index].y) > 2.5 ||
        (stage != Stage::parking && stage != Stage::unpark && !f.parked))
        return "[RoutePilot] Position or parking brake changed. Take over.";
    d.throttle = d.steer = 0;
    d.brake = f.parked ? 0 : .4;
    switch (stage) {
    case Stage::parking:
        if (!f.engine || elapsed > 2) return "[RoutePilot] Station parking not confirmed. Take over.";
        if (!f.parked) break;
        if (service) {
            d.enginePulse = true;
            transition(Stage::shutdown);
        } else {
            // No second payment request for an automatic toll lane. Neither a
            // payment event nor an elapsed timer proves the physical gate is up.
            d.activate = kind == Kind::check || f.tolls == tolls;
            transition(Stage::clearance);
        }
        break;
    case Stage::clearance:
        if (!f.engine || elapsed > 90) return "[RoutePilot] Gate clearance not confirmed. Take over.";
        if (clear && f.gear > 0) {
            d.brake = .4;
            d.parkPulse = true;
            transition(Stage::unpark);
        }
        break;
    case Stage::shutdown:
        if (elapsed > 5) return "[RoutePilot] Engine shutdown not confirmed. Take over.";
        if (f.engine) break;
        if (kind == Kind::fuel) {
            initial = lastFuel = f.litres;
            transition(Stage::refuelling);
        } else {
            initial = f.restMinutes;
            transition(Stage::resting);
        }
        d.activate = true;
        break;
    case Stage::refuelling: {
        if (f.engine || f.litres < lastFuel - .1 || elapsed > 120)
            return "[RoutePilot] Refuelling interrupted. Take over.";
        if (f.litres > lastFuel + .02) {
            lastFuel = f.litres;
            stalled = 0;
        } else stalled += dt;
        const bool known = std::isfinite(f.capacity) && f.capacity > 0;
        if (f.litres > initial + .5 && (known ? f.litres >= f.capacity - .25 : stalled >= 2)) {
            refuel = false;
            d.enginePulse = true;
            transition(Stage::restart);
        } else if (stalled > 5) return "[RoutePilot] Tank not filling or not full. Take over.";
        else d.activate = true;
        break;
    }
    case Stage::resting:
        if (f.engine || elapsed > 40) return "[RoutePilot] Rest not confirmed. Take over.";
        if (f.restMinutes > 90 && f.restMinutes >= initial + 120) {
            rest = false;
            d.enginePulse = true;
            transition(Stage::restart);
        }
        break;
    case Stage::restart:
        if (elapsed > 8) return "[RoutePilot] Engine or forward gear not confirmed. Take over.";
        if (f.engine && f.gear > 0) {
            d.brake = .4;
            d.parkPulse = true;
            transition(Stage::unpark);
        }
        break;
    case Stage::unpark:
        d.brake = .4;
        if (!f.engine || f.gear <= 0 || elapsed > 2) return "[RoutePilot] Cannot release parking brake. Take over.";
        if (!f.parked) {
            ++next;
            selectStop(f);
            gps.serial = map.serial;
            gps.locked = {};
        }
        break;
    case Stage::approach:
    case Stage::exit: break;
    }
    return nullptr;
}
} // namespace pilot
