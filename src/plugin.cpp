#include "platform.hpp"
#include "navigation.hpp"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <scssdk_input.h>
#include <scssdk_telemetry.h>
#include <eurotrucks2/scssdk_eut2.h>
#include <common/scssdk_telemetry_common_channels.h>
#include <common/scssdk_telemetry_common_configs.h>
#include <common/scssdk_telemetry_common_gameplay_events.h>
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
CHANNEL(fuel, float);
CHANNEL(fuel_range, float);
CHANNEL(fuel_warning, bool);
#undef CHANNEL
Channel scale{SCS_TELEMETRY_CHANNEL_local_scale, SCS_VALUE_TYPE_float};
Channel rest{SCS_TELEMETRY_CHANNEL_next_rest_stop, SCS_VALUE_TYPE_s32};
double capacity = -1;
uint64_t tolls = 0;
Channel *channels[] = {&world_placement, &speed, &input_steering, &input_throttle, &input_brake,
                       &cruise_control, &parking_brake, &engine_enabled};
Channel *optional[] = {&navigation_speed_limit, &navigation_distance, &scale, &displayed_gear,
                       &fuel, &fuel_range, &fuel_warning, &rest};

Taps taps;

enum class Mode { idle, recording, driving, navigation };
Mode mode = Mode::idle;
Driver driver;
Navigator navigator;
Route path;
std::vector<Stop> markers;
Stations learned, indexed;
Visit visit;
Frame frame{};
Clock::time_point received{}, polled{};
bool running = false, fresh = false, armed = false;
bool stationRecording = false;
scs_log_t logger = nullptr;

void feedback(Cue cue, const char *message) {
    if (logger) logger(SCS_LOG_TYPE_message, message);
    hud.note = message + 13;
    sound(cue);
}

void reset() {
    if (mode == Mode::navigation) stopMap();
    hud.state = hud.signal = 0;
    mode = Mode::idle;
    driver = {};
    navigator = {};
    visit = {};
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
    if (kind == SCS_TELEMETRY_EVENT_configuration && info) {
        const auto &cfg = *static_cast<const scs_telemetry_configuration_t *>(info);
        if (cfg.id && !std::strcmp(cfg.id, "truck")) {
            capacity = -1;
            for (auto a = cfg.attributes; a && a->name; ++a) {
                if (!std::strcmp(a->name, SCS_TELEMETRY_CONFIG_ATTRIBUTE_fuel_capacity) &&
                    a->value.type == SCS_VALUE_TYPE_float) capacity = a->value.value_float.value;
            }
        }
    } else if (kind == SCS_TELEMETRY_EVENT_gameplay && info) {
        auto id = static_cast<const scs_telemetry_gameplay_event_t *>(info)->id;
        if (id && !std::strcmp(id, SCS_TELEMETRY_GAMEPLAY_EVENT_player_tollgate_paid)) ++tolls;
    } else if (kind == SCS_TELEMETRY_EVENT_paused || kind == SCS_TELEMETRY_EVENT_started) {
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
                 displayed_gear.value.type == SCS_VALUE_TYPE_s32 ? displayed_gear.value.value_s32.value : -1,
                 fuel.value.type == SCS_VALUE_TYPE_float ? fuel.value.value_float.value : -1.0, capacity,
                 fuel_range.value.type == SCS_VALUE_TYPE_float ? fuel_range.value.value_float.value : -1.0,
                 rest.value.type == SCS_VALUE_TYPE_s32 ? rest.value.value_s32.value : INT32_MIN,
                 fuel_warning.value.type == SCS_VALUE_TYPE_bool && fuel_warning.value.value_bool.value, tolls};
        received = Clock::now();
        fresh = true;
    }
}

void tick() {
    const auto now = Clock::now();
    const auto elapsed = now - polled;
    polled = now;
    const auto key = hotkey();
    const int cmd = hud.command.exchange(0);
    if (cmd == 2) return cancel();
    if (!running || !fresh || key == Key::cancel || now - received > 250ms || elapsed > 250ms) {
        const bool wasActive = mode != Mode::idle;
        cancel();
        if (wasActive || cmd) hud.note = key == Key::cancel ? "手动接管 / 游戏失焦" : "暂停或遥测间隔超过 250 ms，请重试";
        return;
    }
    hud.heartbeat = Dashboard::now();
    hud.speed = int(std::round(frame.truck.speed * 3.6));
    const double cap = hud.cap.load() / 3.6;
    if (frame.limit <= 0 || frame.limit > cap) frame.limit = cap;
    const bool start = cmd == 1 && mode == Mode::idle && Dashboard::now() - hud.requestTime.load() < 500;
    if (start) taps = {};
    const auto gesture = mode == Mode::recording ? Gesture::none : taps.update(key, now);
    const bool navigate = start || gesture == Gesture::navigation;
    if (key == Key::released) armed = true;
    const bool pressed = start || (armed && (key == Key::record || key == Key::drive || navigate));
    const double dt = std::chrono::duration<double>(elapsed).count();
    bool engaging = false;
    if (pressed) {
        armed = false;
        if (mode == Mode::recording && key == Key::record) {
            reset();
            if (stationRecording) {
                Station s{std::move(path), std::move(markers)};
                if (validStation(s) && saveStation(s)) feedback(Cue::saved, "[RoutePilot] Station saved.");
                else feedback(Cue::takeover, "[RoutePilot] Invalid station, missing exit or save failed.");
            } else if (validRoute(path) && save(path)) feedback(Cue::saved, "[RoutePilot] Route saved.");
            else feedback(Cue::takeover, "[RoutePilot] Route too short or save failed.");
            return;
        }
        if (mode != Mode::idle) return cancel();
        if (navigate) {
            if (!Navigator::canStart(frame))
                return feedback(Cue::takeover, !frame.engine ? "[RoutePilot] 请启动发动机" : frame.parked ? "[RoutePilot] 请松开手刹" :
                    frame.gear <= 0 ? "[RoutePilot] 请挂前进挡" : frame.truck.speed > 12 ? "[RoutePilot] 请减速到 43 km/h 以下" :
                    Navigator::metres(frame) <= 10 ? "[RoutePilot] 请设置更远的 GPS 目的地" : "[RoutePilot] 关闭巡航，松开方向、油门和刹车");
            if (!loadStations(learned, true) || !loadStations(indexed, false))
                return feedback(Cue::takeover, "[RoutePilot] Bad station file. Check learned.rps and map.rps.");
            if (logger) {
                char counts[120];
                std::snprintf(counts, sizeof counts, "[RoutePilot] Station routes: %zu learned, %zu from map.",
                              learned.size(), indexed.size());
                logger(SCS_LOG_TYPE_message, counts);
            }
            mode = Mode::navigation;
            if (!startMap()) {
                reset();
                return feedback(Cue::takeover, "[RoutePilot] GPS requires macOS 14.4+ and a visible game window.");
            }
            feedback(Cue::searching, "[RoutePilot] Looking for a red GPS route. Controls neutral.");
        } else if (key == Key::record) {
            path.clear();
            markers.clear();
            stationRecording = false;
            mode = Mode::recording;
            feedback(Cue::recording, "[RoutePilot] Recording.");
        } else {
            path = load();
            if (!validRoute(path)) return feedback(Cue::takeover, "[RoutePilot] No valid route.");
            mode = Mode::driving;
            engaging = true;
        }
    }
    if (mode == Mode::recording) {
        if (!record(path, frame.truck)) return cancel();
        if (armed && key == Key::option) {
            armed = false;
            stationRecording = true;
            if (!mark(path, markers, frame.truck))
                return feedback(Cue::takeover, "[RoutePilot] Stop fully after a longer approach to mark a station.");
            if (markers.empty() || markers.back().index != path.size() - 1)
                return feedback(Cue::recording, "[RoutePilot] Removed stop.");
            switch (markers.back().kind) {
                case Kind::check: return feedback(Cue::check, "[RoutePilot] Checkpoint marked.");
                case Kind::toll: return feedback(Cue::toll, "[RoutePilot] Toll marked.");
                case Kind::fuel: return feedback(Cue::fuel, "[RoutePilot] Fuel marked.");
                case Kind::rest: return feedback(Cue::rest, "[RoutePilot] Rest marked.");
            }
        }
    }
    if (mode == Mode::driving) {
        if (!driver.follow(path, frame, engaging, dt)) return cancel();
        if (engaging) feedback(Cue::driving, "[RoutePilot] Driving. Press Command to take over.");
    }
    if (mode == Mode::navigation) {
        const auto before = navigator.phase;
        const auto sample = before == Phase::stopping ? MapSample{} : mapSample();
        hud.signal = sample.failed ? -1 : !sample.serial ? 0 : sample.age > .25 ? 1 : sample.guide.valid() ? 3 : 2;
        if (!visit.site && before == Phase::following && Navigator::metres(frame) > 25 &&
            !sample.failed && sample.serial && sample.age >= 0 && sample.age <= .25 &&
            driver.released(frame) && distance(frame.truck, navigator.last) <= 8 + frame.truck.speed * dt) {
            if (visit.completed && distance(frame.truck, visit.completed->path.front()) > 24) visit.completed = nullptr;
            const Station *site = entrance(learned, frame, visit.completed);
            if (!site) site = entrance(indexed, frame, visit.completed);
            if (site) {
                visit.enter(*site, driver, frame);
                navigator = {};
                feedback(Cue::entering, "[RoutePilot] Following station lane. Watch traffic; Command to take over.");
            }
        }
        if (visit.site) {
            const auto previous = visit.stage;
            if (const auto *error = visit.update(driver, frame, navigator, sample, dt, gesture == Gesture::clearance)) {
                reset();
                return feedback(Cue::takeover, error);
            }
            if (!visit.site) return feedback(Cue::driving, "[RoutePilot] Station exit. GPS reacquired.");
            if (previous == visit.stage) return;
            if (visit.stage == Stage::clearance) {
                taps.resetForGate(key);
                feedback(Cue::waiting, "[RoutePilot] Verify clearance and open barrier, then hold left Option for 1s and release.");
            } else if (visit.stage == Stage::refuelling) feedback(Cue::fuel, "[RoutePilot] Filling tank.");
            else if (visit.stage == Stage::resting) feedback(Cue::rest, "[RoutePilot] Rest requested.");
            return;
        }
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

constexpr scs_input_device_input_t axes[] = {
    {"steering", "Steering", SCS_VALUE_TYPE_float, 0},
    {"aforward", "Throttle", SCS_VALUE_TYPE_float, 0},
    {"abackward", "Brake", SCS_VALUE_TYPE_float, 0},
    {"parkingbrake", "Parking brake", SCS_VALUE_TYPE_bool, 0},
    {"activate", "Station interaction", SCS_VALUE_TYPE_bool, 0},
    {"engine", "Engine", SCS_VALUE_TYPE_bool, 0}
};
constexpr scs_u32_t axisCount = sizeof axes / sizeof axes[0];

scs_result_t input(scs_input_event_t *out, scs_u32_t flags, scs_context_t) {
    static scs_u32_t axis = axisCount;
    if (flags & SCS_INPUT_EVENT_CALLBACK_FLAG_first_in_frame) {
        axis = 0;
        try {
            tick();
            hud.state = mode == Mode::idle ? 0 : mode == Mode::recording ? 1 : mode == Mode::driving ? 2 :
                visit.site ? 3 : navigator.phase == Phase::searching ? 4 : navigator.phase == Phase::following ? 5 : 6;
        } catch (...) { reset(); }
    }
    if (axis >= axisCount) return SCS_RESULT_not_found;
    // Explicitly send neutral values every frame while idle; never leave a pedal latched.
    const double values[] = {driver.steer, driver.throttle, driver.brake};
    const bool buttons[] = {driver.parkPulse, driver.activate, driver.enginePulse};
    out->input_index = axis;
    if (axis >= 3) out->value_bool.value = buttons[axis - 3];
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
    api->register_for_event(SCS_TELEMETRY_EVENT_configuration, event, nullptr);
    if (version == SCS_TELEMETRY_VERSION_1_01)
        api->register_for_event(SCS_TELEMETRY_EVENT_gameplay, event, nullptr);
    const auto flags = SCS_TELEMETRY_CHANNEL_FLAG_each_frame | SCS_TELEMETRY_CHANNEL_FLAG_no_value;
    for (auto *ch : channels) {
        if (api->register_for_channel(ch->name, SCS_U32_NIL, ch->type, flags, channel, ch) != SCS_RESULT_ok)
            return SCS_RESULT_generic_error;
    }
    for (auto *ch : optional) {
        if (api->register_for_channel(ch->name, SCS_U32_NIL, ch->type, flags, channel, ch) != SCS_RESULT_ok)
            api->common.log(SCS_LOG_TYPE_warning, "[RoutePilot] Optional GPS or service channel unavailable.");
    }
    api->common.log(SCS_LOG_TYPE_message, "[RoutePilot] Telemetry ready.");
    return SCS_RESULT_ok;
}

SCSAPI_RESULT scs_input_init(scs_u32_t version, const scs_input_init_params_t *params) {
    if (!params || version != SCS_INPUT_VERSION_1_00) return SCS_RESULT_unsupported;
    const auto *api = static_cast<const scs_input_init_params_v100_t *>(params);
    if (!isETS2(api->common)) return SCS_RESULT_unsupported;
    scs_input_device_t device{};
    device.name = "routepilot";
    device.display_name = "RoutePilot";
    device.type = SCS_INPUT_DEVICE_TYPE_semantical;
    device.input_count = axisCount;
    device.inputs = axes;
    device.input_active_callback = active;
    device.input_event_callback = input;
    if (api->register_device(&device) != SCS_RESULT_ok) return SCS_RESULT_generic_error;
    dashboard(true);
    logger = api->common.log;
    logger(SCS_LOG_TYPE_message, "[RoutePilot] Input ready. Default off.");
    return SCS_RESULT_ok;
}

SCSAPI_VOID scs_input_shutdown() {
    reset();
    dashboard(false);
    logger = nullptr;
}

SCSAPI_VOID scs_telemetry_shutdown() {
    running = fresh = false;
    capacity = -1;
    tolls = 0;
    reset();
}
