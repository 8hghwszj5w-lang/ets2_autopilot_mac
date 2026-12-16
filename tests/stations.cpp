#include "platform.hpp"
#include <cassert>
#include <cstdio>
#include <fstream>
#include <iterator>

namespace {
using namespace pilot;

Station straight(Kind kind) {
    Station s;
    for (int i = 0; i <= 130; ++i) s.path.push_back({0, 1, -2.5 * i, 5});
    s.stops = {{35, kind}};
    return s;
}

Frame at(const Station &s, size_t index = 0) {
    const auto a = s.path[index], b = s.path[index + 1];
    Frame f{a, -std::atan2(b.x - a.x, a.z - b.z) / 6.283185307, 15, 0, 0, 0, 0, false, true, 800, 1, 1};
    f.truck.speed = 0;
    return f;
}

void gestures() {
    using namespace std::chrono_literals;
    Taps taps;
    auto time = Taps::Clock::time_point{} + 1s;
    auto send = [&](Key k, int ms) { return taps.update(k, time += std::chrono::milliseconds(ms)); };
    taps.resetForGate(Key::option);
    assert(send(Key::option, 50) == Gesture::none && send(Key::released, 1000) == Gesture::none);
    assert(send(Key::option, 50) == Gesture::none && send(Key::released, 650) == Gesture::none);
    assert(send(Key::option, 50) == Gesture::none && send(Key::released, 3000) == Gesture::none);
    assert(send(Key::option, 50) == Gesture::none && send(Key::released, 1000) == Gesture::clearance);
    assert(send(Key::released, 10) == Gesture::none);
    assert(send(Key::option, 50) == Gesture::none && send(Key::released, 100) == Gesture::none);
    assert(send(Key::option, 50) == Gesture::none && send(Key::released, 100) == Gesture::navigation);
}

void matching() {
    auto s = straight(Kind::fuel);
    Stations sites;
    assert(remember(sites, s));
    auto f = at(s);
    f.fuelWarning = true;
    assert(!entrance(sites, f)); // no valid fuel data
    f.litres = 200;
    assert(entrance(sites, f));
    f.fuelWarning = false;
    f.rangeKm = 150;
    assert(entrance(sites, f));
    f.rangeKm = 151;
    f.capacity = 999;
    assert(!entrance(sites, f));
    f.capacity = 1000;
    assert(entrance(sites, f));
    s.stops = {{35, Kind::rest}};
    assert(remember(sites, s) && sites.size() == 1 && !entrance(sites, f));
    f.restMinutes = 91;
    assert(!entrance(sites, f));
    f.restMinutes = 90;
    assert(entrance(sites, f) && !entrance(sites, f, &sites[0]));
    for (int i = 0; i < 7; ++i) {
        auto other = f;
        if (i == 0) other.truck.x += 2;
        if (i == 1) other.truck.y += 3;
        if (i == 2) other.heading += .5;
        if (i == 3) other.truck = s.path[35];
        if (i == 4) other.gear = -1;
        if (i == 5) other.truck.speed = 13;
        if (i == 6) other.heading = NAN;
        assert(!entrance(sites, other));
    }
    const auto bytes = encodeStations(sites);
    Stations out;
    assert(decodeStations(bytes.data(), bytes.size(), out) && encodeStations(out) == bytes);
    for (size_t n : {size_t(0), size_t(12), bytes.size() - 1})
        assert(!decodeStations(bytes.data(), n, out));
    auto corrupt = bytes;
    corrupt.back() ^= 1;
    assert(!decodeStations(corrupt.data(), corrupt.size(), out) && encodeStations(out) == bytes);
    for (auto stop : {Stop{36, Kind::fuel}, Stop{122, Kind::check}, Stop{80, Kind(5)}}) {
        auto bad = s;
        bad.stops.push_back(stop);
        assert(!remember(out, bad) && encodeStations({bad}).empty());
    }
    std::puts("OK: station storage, thresholds, lane, heading, elevation and exit filtering");
}

void interlocks() {
    for (auto kind : {Kind::check, Kind::toll, Kind::fuel, Kind::rest}) {
        const auto s = straight(kind);
        auto f = at(s, 35);
        f.litres = 50;
        f.capacity = 800;
        f.restMinutes = -2;
        Navigator gps;
        Driver d;
        Visit v;
        v.enter(s, d, f);
        d.segment = 34;
        auto tick = [&] { return v.update(d, f, gps, {}, .1, false); };
        assert(!tick() && d.parkPulse);
        for (int i = 0; i < 10; ++i) assert(!tick() && !d.parkPulse && !d.activate);
        f.parked = true;
        assert(!tick());
        if (kind == Kind::fuel || kind == Kind::rest) {
            assert(d.enginePulse && !d.activate && !tick() && !d.enginePulse);
            f.engine = false;
            assert(!tick() && d.activate);
        } else {
            assert(!d.enginePulse && d.activate);
            ++f.tolls;
        }
        for (int i = 0; i < 5; ++i) {
            auto changed = f;
            if (i == 0) changed.parked = false;
            if (i == 1) changed.truck.speed = .3;
            if (i == 2) changed.truck.z -= 10;
            if (i == 3) changed.brake = .5;
            if (i == 4) changed.gear = -1;
            auto copy = v;
            assert(copy.update(d, changed, gps, {}, .1, false));
        }
        if (kind == Kind::fuel || kind == Kind::rest) {
            auto missing = f;
            missing.litres = NAN;
            missing.restMinutes = INT32_MIN;
            auto copy = v;
            assert(copy.update(d, missing, gps, {}, .1, false) && !d.activate);
        }
        // An unchanged tank, no rest result or a payment with no driver
        // clearance all time out *without* a restart or unpark pulse.
        int frames = 0;
        while (!tick()) {
            assert(++frames < 905 && !d.parkPulse && !d.enginePulse && !d.throttle);
            assert(d.activate == (kind == Kind::fuel));
        }
        assert(frames >= 48 && !d.parkPulse && !d.enginePulse && !d.activate);
    }
    std::puts("OK: rejected movement, lost parking brake, interrupted services and missing clearance");
}

void exitLock(const Guide &guide) {
    auto s = straight(Kind::toll);
    auto f = at(s, 124); // 15 m before the end of the exit lane
    Driver d;
    Navigator gps;
    Visit v;
    v.enter(s, d, f);
    v.stage = Stage::exit;
    d.segment = 123;
    f.truck.speed = 3;
    auto tick = [&](MapSample sample) { return v.update(d, f, gps, sample, .05, false); };
    assert(!tick({guide, 1}) && !tick({guide, 1}) && v.site); // no new capture
    assert(!tick({guide, 1, .4}) && !tick({guide, 2}) && v.site);
    f.remaining = -1;
    assert(!tick({guide, 3}) && v.site);
    f.remaining = 900;
    assert(!tick({guide, 4}) && v.site);
    auto failed = v;
    auto stale = gps;
    auto lane = d;
    auto end = at(s, 127);
    assert(failed.update(lane, end, stale, {}, .05, false)); // no GPS at 7.5 m
    assert(!tick({guide, 5}) && !v.site && gps.phase == Phase::following);
}

// Simplified bicycle model, not game physics. The synthetic service replies
// are sent only after parking near the marker; the exit has to lock GPS anew.
bool drive(const Station &s, Guide guide, double &worst, bool fuel = true, bool rest = true) {
    Frame f = at(s);
    f.truck.speed = 10;
    f.capacity = 800;
    f.litres = fuel ? 90 : 700;
    f.restMinutes = rest ? 45 : 600;
    double yaw = -f.heading * 6.283185307;
    constexpr double dt = .05;
    Visit v;
    Driver d;
    Navigator gps;
    v.enter(s, d, f);
    int parking = 0, toggles = 0, interactions = 0, requested = 0, services = 0;
    for (auto stop : s.stops) {
        if (!needed(stop.kind, f)) continue;
        ++requested;
        if (stop.kind == Kind::fuel || stop.kind == Kind::rest) ++services;
    }
    for (unsigned step = 1; step <= 12000 && v.site; ++step) {
        auto &p = f.truck;
        const bool clear = v.stage == Stage::clearance && v.elapsed > 4;
        const auto prev = v.stage;
        const MapSample map{prev == Stage::exit ? guide : Guide{}, step};
        if (auto error = v.update(d, f, gps, map, dt, clear)) {
            std::fprintf(stderr, "%s at segment %zu/%zu, speed %.2f, stage %d\n", error,
                         d.segment, s.path.size(), p.speed, int(prev));
            return false;
        }
        assert(!d.throttle || (!d.brake && f.engine && !f.parked));
        if (d.parkPulse) {
            if (!f.parked) {
                const auto gap = distance(p, s.path[s.stops[v.next].index]);
                worst = std::max(worst, gap);
                assert(gap <= 1.6 && p.speed <= .1);
            } else assert(clear || prev == Stage::restart);
            ++parking;
            f.parked = !f.parked;
        }
        if (d.enginePulse) { assert(f.parked); ++toggles; f.engine = !f.engine; }
        if (d.activate) {
            assert(f.parked && !d.parkPulse && !d.enginePulse);
            if (prev != Stage::refuelling) ++interactions;
            if (v.stage == Stage::refuelling) {
                assert(!f.engine);
                f.litres = std::min(800., f.litres + 7);
            } else if (v.stage == Stage::resting) { assert(!f.engine); f.restMinutes = 660; }
            else { assert(f.engine && v.stage == Stage::clearance); ++f.tolls; }
        }
        if (prev == Stage::clearance && !clear) assert(!d.parkPulse && !d.activate && !d.throttle);
        f.steer = -d.steer; f.throttle = d.throttle; f.brake = d.brake;
        p.speed = f.parked ? 0. : std::max(0., p.speed + dt * (3.3*d.throttle - 6.5*d.brake - .12 - .03*p.speed));
        yaw += dt * p.speed * std::tan(.60*d.steer) / 4;
        f.heading = -yaw / 6.283185307;
        p.x += dt * p.speed * std::sin(yaw);
        p.z -= dt * p.speed * std::cos(yaw);
    }
    return !v.site && v.completed == &s && gps.phase == Phase::following && !f.parked && f.engine &&
           interactions == requested && parking == 2*requested && toggles == 2*services;
}
} // namespace

void stationTests(const pilot::Guide &guide, const char *path) {
    using namespace pilot;
    gestures();
    matching();
    interlocks();
    exitLock(guide);
    auto s = straight(Kind::check);
    s.stops = {{35, Kind::check}, {60, Kind::toll}, {85, Kind::fuel}, {110, Kind::rest}};
    double worst = 0;
    for (bool fuel : {false, true}) for (bool rest : {false, true}) assert(drive(s, guide, worst, fuel, rest));
    std::puts("OK: sequential checks, tolls, selective fuel and rest, engine restart and GPS return");
    if (!path) return;
    std::ifstream in(path, std::ios::binary);
    std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(in), {}};
    Stations sites;
    assert(decodeStations(bytes.data(), bytes.size(), sites) && !sites.empty());
    worst = 0;
    size_t passed = 0;
    for (const auto &site : sites) {
        auto start = at(site);
        start.litres = 50; start.fuelWarning = true; start.restMinutes = 0;
        assert(entrance(sites, start) == &site);
        passed += drive(site, guide, worst);
    }
    std::printf("Simulated map routes: %zu/%zu, max stop error %.2f m\n", passed, sites.size(), worst);
    assert(passed == sites.size());
}
