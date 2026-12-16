#pragma once
#include "pilot.hpp"

namespace pilot {
enum class Key { released, partial, record, drive, cancel };
enum class Cue { recording, saved, driving, takeover };
Key hotkey();
void sound(Cue cue);
bool save(const Route &path);
Route load();
} // namespace pilot
