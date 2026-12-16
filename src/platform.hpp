#pragma once
#include "map.hpp"
#include "pilot.hpp"

namespace pilot {
enum class Key { released, partial, record, drive, option, cancel };
enum class Cue { recording, saved, driving, takeover, searching, arrived };
Key hotkey();
void sound(Cue cue);
bool save(const Route &path);
Route load();
bool startMap();
MapSample mapSample();
void stopMap();
} // namespace pilot
