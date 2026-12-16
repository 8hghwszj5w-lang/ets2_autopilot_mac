#pragma once
#include "map.hpp"
#include "stations.hpp"
#include <chrono>

namespace pilot {
enum class Key { released, partial, record, drive, option, cancel };
enum class Gesture { none, navigation, clearance };

// A clearance must start *after* the wait cue. A held key, a chord or two
// short taps cannot clear the gate; double tapping still cancels navigation.
struct Taps {
    using Clock = std::chrono::steady_clock;
    Clock::time_point down{}, released{};
    bool blocked = false;

    void resetForGate(Key key) {
        *this = {};
        blocked = key != Key::released;
    }
    Gesture update(Key key, Clock::time_point now) {
        using namespace std::chrono_literals;
        if (blocked) blocked = key != Key::released;
        else if (key == Key::option) {
            if (down == Clock::time_point{}) down = now;
        } else if (key == Key::released) {
            if (down == Clock::time_point{}) return Gesture::none;
            const auto held = now - down;
            const bool twice = held < 400ms && released != Clock::time_point{} && down - released < 500ms;
            down = {};
            released = held < 400ms && !twice ? now : Clock::time_point{};
            if (twice) return Gesture::navigation;
            if (held >= 700ms && held < 3s) return Gesture::clearance;
        } else resetForGate(key);
        return Gesture::none;
    }
};

enum class Cue { recording, saved, driving, takeover, searching, arrived, check, toll, fuel, rest, entering, waiting };
Key hotkey();
void sound(Cue cue);
bool save(const Route &path);
Route load();
bool saveStation(const Station &s);
bool loadStations(Stations &sites, bool learned);
bool startMap();
MapSample mapSample();
void stopMap();
} // namespace pilot
