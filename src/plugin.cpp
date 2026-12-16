#include "platform.hpp"
#include "navigation.hpp"
#include <chrono>
#include <cstring>
#include <scssdk_input.h>
#include <scssdk_telemetry.h>
#include <eurotrucks2/scssdk_eut2.h>
#include <common/scssdk_telemetry_common_channels.h>
#include <common/scssdk_telemetry_truck_common_channels.h>

namespace {
using namespace pilot;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

// Both SDKs dispatch on the game's main thread. Publish only complete physics frames.
struct Channel {
    const char *name;
    scs_value_type_t type;
    scs_value_t value{};
};
#define CHANNEL(id, type) Channel id{SCS_TELEMETRY_TRUCK_CHANNEL_##id, SCS_VALUE_TYPE_##type}
CHANNEL(world_placement, dplacement);
CHANNEL(speed, float);
CHANNEL(input_steering, float);
CHANNEL(input_throttle, float);
CHANNEL(input_brake, float);
CHANNEL(cruise_control, float);
CHANNEL(parking_brake, bool);
CHANNEL(engine_enabled, bool);
CHANNEL(displayed_gear, s32);
CHANNEL(navigation_distance, float);
CHANNEL(navigation_speed_limit, float);
#undef CHANNEL
Channel scale{SCS_TELEMETRY_CHANNEL_local_scale, SCS_VALUE_TYPE_float};
Channel *channels[] = {&world_placement, &speed, &input_steering, &input_throttle, &input_brake,
                       &cruise_control, &parking_brake, &engine_enabled};
Channel *optional[] = {&navigation_speed_limit, &navigation_distance, &scale, &displayed_gear};

// Control and Shift are gear bindings in the default real-automatic layout.
// Require two distinct short Option taps, not a chord, repeat or long press.
struct Taps {
    Clock::time_point down{}, released{};
    bool navigate(Key key, Clock::time_point now) {
        if (key == Key::option) {
            if (down == Clock::time_point{}) down = now;
        } else if (key == Key::released) {
            if (down == Clock::time_point{}) return false;
            const bool shortTap = now - down < 400ms;
            const bool twice = shortTap && released != Clock::time_point{} && down - released < 500ms;
            down = {};
            released = shortTap && !twice ? now : Clock::time_point{};
            return twice;
        } else *this = {};
        return false;
    }
} taps;

enum class Mode { idle, recording, driving, navigation };
Mode mode = Mode::idle;
Driver driver;
Navigator navigator;
Route path;
Frame frame{};
Clock::time_point received{}, polled{};
bool running = false, fresh = false, armed = false;
scs_log_t logger = nullptr;

void feedback(Cue cue, const char *message) {
    if (logger) logger(SCS_LOG_TYPE_message, message);
    sound(cue);
}

void reset() {
    if (mode == Mode::navigation) stopMap();
    mode = Mode::idle;
    driver = {};
    navigator = {};
    taps = {};
    armed = false;
}

void cancel() {
    const bool active = mode != Mode::idle;
    reset();
    if (active) feedback(Cue::takeover, "[RoutePilot] Off. Manual control.");
}

void channel(scs_string_t, scs_u32_t, const scs_value_t *value, scs_context_t context) {
    static_cast<Channel *>(context)->value = value ? *value : scs_value_t{};
}

void event(scs_event_t kind, const void *info, scs_context_t) {
    if (kind == SCS_TELEMETRY_EVENT_paused || kind == SCS_TELEMETRY_EVENT_started) {
        running = kind == SCS_TELEMETRY_EVENT_started;
        fresh = false;
        cancel();
    } else if (kind == SCS_TELEMETRY_EVENT_frame_start) {
        for (auto *ch : channels) ch->value.type = SCS_VALUE_TYPE_INVALID;
        for (auto *ch : optional) ch->value.type = SCS_VALUE_TYPE_INVALID;
        const auto *start = static_cast<const scs_telemetry_frame_start_t *>(info);
        if (start && (start->flags & SCS_TELEMETRY_FRAME_START_FLAG_timer_restart)) {
            fresh = false;
            cancel();
        }
    } else if (kind == SCS_TELEMETRY_EVENT_frame_end && running) {
        for (auto *ch : channels) {
            if (ch->value.type != ch->type) {
                fresh = false;
                cancel();
                return;
            }
        }
        const auto &p = world_placement.value.value_dplacement;
        frame = {{p.position.x, p.position.y, p.position.z, speed.value.value_float.value},
                 p.orientation.heading, navigation_speed_limit.value.type == SCS_VALUE_TYPE_float
                    ? navigation_speed_limit.value.value_float.value : 0.0,
                 input_steering.value.value_float.value, input_throttle.value.value_float.value,
                 input_brake.value.value_float.value, cruise_control.value.value_float.value,
                 parking_brake.value.value_bool.value != 0, engine_enabled.value.value_bool.value != 0,
                 navigation_distance.value.type == SCS_VALUE_TYPE_float ? navigation_distance.value.value_float.value : -1.0,
                 scale.value.type == SCS_VALUE_TYPE_float ? scale.value.value_float.value : 1.0,
                 displayed_gear.value.type == SCS_VALUE_TYPE_s32 ? displayed_gear.value.value_s32.value : -1};
        received = Clock::now();
        fresh = true;
    }
}

void tick() {
    const auto now = Clock::now();
    const auto elapsed = now - polled;
    polled = now;
    const auto key = hotkey();
    if (!running || !fresh || key == Key::cancel || now - received > 250ms || elapsed > 250ms) {
        cancel();
        return;
    }
    const bool navigate = taps.navigate(key, now);
    if (key == Key::released) armed = true;
    const bool pressed = armed && (key == Key::record || key == Key::drive || navigate);
    const double dt = std::chrono::duration<double>(elapsed).count();
    bool engaging = false;
    if (pressed) {
        armed = false;
        if (mode == Mode::recording && key == Key::record) {
            reset();
            if (validRoute(path) && save(path)) feedback(Cue::saved, "[RoutePilot] Route saved.");
            else feedback(Cue::takeover, "[RoutePilot] Route too short or save failed.");
            return;
        }
        if (mode != Mode::idle) return cancel();
        if (navigate) {
            if (!Navigator::canStart(frame))
                return feedback(Cue::takeover, "[RoutePilot] Need GPS, forward gear, released controls and speed <= 43 km/h.");
            mode = Mode::navigation;
            if (!startMap()) {
                reset();
                return feedback(Cue::takeover, "[RoutePilot] GPS requires macOS 14.4+ and a visible game window.");
            }
            feedback(Cue::searching, "[RoutePilot] Looking for a red GPS route. Controls neutral.");
        } else if (key == Key::record) {
            path.clear();
            mode = Mode::recording;
            feedback(Cue::recording, "[RoutePilot] Recording.");
        } else {
            path = load();
            if (!validRoute(path)) return feedback(Cue::takeover, "[RoutePilot] No valid route.");
            mode = Mode::driving;
            engaging = true;
        }
    }
    if (mode == Mode::recording && !record(path, frame.truck)) return cancel();
    if (mode == Mode::driving) {
        if (!driver.follow(path, frame, engaging, dt)) return cancel();
        if (engaging) feedback(Cue::driving, "[RoutePilot] Driving. Press Command to take over.");
    }
    if (mode == Mode::navigation) {
        const auto before = navigator.phase;
        const auto sample = before == Phase::stopping ? MapSample{} : mapSample();
        if (const auto *error = navigator.update(driver, frame, sample, dt)) {
            reset();
            return feedback(Cue::takeover, error);
        }
        if (navigator.phase == before) return;
        if (navigator.phase == Phase::following)
            feedback(Cue::driving, "[RoutePilot] Following GPS. Press Command to take over.");
        if (navigator.phase == Phase::stopping) stopMap();
        if (navigator.phase == Phase::arrived) {
            reset();
            feedback(Cue::arrived, "[RoutePilot] GPS approach complete. Parking brake confirmed. Manual control.");
        }
    }
}

void active(scs_u8_t, scs_context_t) {
    fresh = false;
    cancel();
}

scs_result_t input(scs_input_event_t *out, scs_u32_t flags, scs_context_t) {
    static scs_u32_t axis = 4;
    if (flags & SCS_INPUT_EVENT_CALLBACK_FLAG_first_in_frame) {
        axis = 0;
        try { tick(); } catch (...) { reset(); }
    }
    if (axis >= 4) return SCS_RESULT_not_found;
    // Explicitly send neutral values every frame while idle; never leave a pedal latched.
    const double values[] = {driver.steer, driver.throttle, driver.brake};
    out->input_index = axis;
    if (axis == 3) out->value_bool.value = driver.parkPulse;
    else out->value_float.value = static_cast<float>(values[axis]);
    ++axis;
    return SCS_RESULT_ok;
}

bool isETS2(const scs_sdk_init_params_v100_t &common) {
    return common.game_id && std::strcmp(common.game_id, SCS_GAME_ID_EUT2) == 0;
}
} // namespace

SCSAPI_RESULT scs_telemetry_init(scs_u32_t version, const scs_telemetry_init_params_t *params) {
    if (!params || (version != SCS_TELEMETRY_VERSION_1_00 && version != SCS_TELEMETRY_VERSION_1_01))
        return SCS_RESULT_unsupported;
    const auto *api = static_cast<const scs_telemetry_init_params_v100_t *>(params);
    if (!isETS2(api->common)) return SCS_RESULT_unsupported;
    for (auto id : {SCS_TELEMETRY_EVENT_started, SCS_TELEMETRY_EVENT_paused,
                    SCS_TELEMETRY_EVENT_frame_start, SCS_TELEMETRY_EVENT_frame_end}) {
        if (api->register_for_event(id, event, nullptr) != SCS_RESULT_ok) return SCS_RESULT_generic_error;
    }
    const auto flags = SCS_TELEMETRY_CHANNEL_FLAG_each_frame | SCS_TELEMETRY_CHANNEL_FLAG_no_value;
    for (auto *ch : channels) {
        if (api->register_for_channel(ch->name, SCS_U32_NIL, ch->type, flags, channel, ch) != SCS_RESULT_ok)
            return SCS_RESULT_generic_error;
    }
    for (auto *ch : optional) {
        if (api->register_for_channel(ch->name, SCS_U32_NIL, ch->type, flags, channel, ch) != SCS_RESULT_ok)
            api->common.log(SCS_LOG_TYPE_warning, "[RoutePilot] Optional GPS channel unavailable.");
    }
    api->common.log(SCS_LOG_TYPE_message, "[RoutePilot] Telemetry ready.");
    return SCS_RESULT_ok;
}

SCSAPI_RESULT scs_input_init(scs_u32_t version, const scs_input_init_params_t *params) {
    if (!params || version != SCS_INPUT_VERSION_1_00) return SCS_RESULT_unsupported;
    const auto *api = static_cast<const scs_input_init_params_v100_t *>(params);
    if (!isETS2(api->common)) return SCS_RESULT_unsupported;
    static const scs_input_device_input_t axes[] = {
        {"steering", "Steering", SCS_VALUE_TYPE_float, 0},
        {"aforward", "Throttle", SCS_VALUE_TYPE_float, 0},
        {"abackward", "Brake", SCS_VALUE_TYPE_float, 0},
        {"parkingbrake", "Parking brake", SCS_VALUE_TYPE_bool, 0}
    };
    scs_input_device_t device{};
    device.name = "routepilot";
    device.display_name = "RoutePilot";
    device.type = SCS_INPUT_DEVICE_TYPE_semantical;
    device.input_count = 4;
    device.inputs = axes;
    device.input_active_callback = active;
    device.input_event_callback = input;
    if (api->register_device(&device) != SCS_RESULT_ok) return SCS_RESULT_generic_error;
    logger = api->common.log;
    logger(SCS_LOG_TYPE_message, "[RoutePilot] Input ready. Default off.");
    return SCS_RESULT_ok;
}

SCSAPI_VOID scs_input_shutdown() {
    reset();
    logger = nullptr;
}

SCSAPI_VOID scs_telemetry_shutdown() {
    running = fresh = false;
    reset();
}
