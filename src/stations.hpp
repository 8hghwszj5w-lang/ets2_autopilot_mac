#pragma once
#include "pilot.hpp"
#include "navigation.hpp"

namespace pilot {
// These values are also the stop codes in the local RPS1 index.
enum class Kind : uint32_t { check = 1, toll, fuel, rest };
struct Stop {
    uint32_t index;
    Kind kind;
};
struct Station {
    Route path;
    std::vector<Stop> stops;
};
using Stations = std::vector<Station>;
constexpr size_t maxIndexBytes = 16 * 1024 * 1024, maxStations = 2048, maxSitePoints = 1500, maxStops = 12;

bool validStation(const Station &s);
bool needed(Kind kind, const Frame &f);
const Station *entrance(const Stations &sites, const Frame &f, const Station *exclude = nullptr);
bool mark(Route &path, std::vector<Stop> &stops, Point p);
bool remember(Stations &sites, const Station &s);
bool decodeStations(const uint8_t *data, size_t size, Stations &sites);
std::vector<uint8_t> encodeStations(const Stations &sites);

enum class Stage { approach, parking, shutdown, clearance, refuelling, resting, restart, unpark, exit };

// The two immutable station lists outlive a navigation session. Only one visit
// can own the controls. A nullptr site hands them back to GPS.
struct Visit {
    const Station *site = nullptr, *completed = nullptr;
    Stage stage = Stage::approach;
    size_t next = 0;
    double elapsed = 0, stalled = 0, initial = 0, lastFuel = 0;
    uint64_t tolls = 0;
    Point last{};
    bool refuel = false, rest = false;

    void enter(const Station &s, Driver &d, const Frame &f);
    const char *update(Driver &d, const Frame &f, Navigator &gps, const MapSample &map, double dt, bool clear);

private:
    void transition(Stage to) { stage = to; elapsed = stalled = 0; }
    void selectStop(const Frame &f);
    const char *drive(Driver &d, const Frame &f, Navigator &gps, const MapSample &map, double dt);
};
} // namespace pilot
