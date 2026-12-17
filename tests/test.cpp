#include "platform.hpp"
#include <scssdk_input.h>
#include <scssdk_telemetry.h>
#include <array>
#include <cassert>
#include <cstdio>
#include <dlfcn.h>
#include <map>
#include <string>

namespace pilot {
// The test host supplies keys and route storage without touching the player's data.
Key key = Key::released;
Route saved;
Stations learnedSites, mapSites;
bool savedOK = true;
MapSample sample;
bool capturing = false;
Cue lastCue{};
Key hotkey() { return key; }
void sound(Cue cue) { lastCue = cue; }
bool startMap() { assert(!capturing); return capturing = true; }
MapSample mapSample() { assert(capturing); return sample; }
void stopMap() { capturing = false; }
bool save(const Route &path) { saved = path; return true; }
Route load() { return saved; }
bool loadStations(Stations &sites, bool learned) {
    sites = learned ? learnedSites : mapSites;
    return savedOK;
}
bool saveStation(const Station &s) { return remember(learnedSites, s); }
} // namespace pilot

using namespace pilot;
using Axes = std::array<float, 6>;
struct GPS {
    float left = 0, scale = 3, limit = 0;
    int gear = 1;
    bool parked = false, engine = true;
    float litres = 600;
    int rest = 500;
} gps;
Guide navigationTests();
void stationTests(const Guide &, const char *);
scs_input_device_t device{};
scs_telemetry_event_callback_t onEvent;
struct Binding { scs_value_type_t type; scs_telemetry_channel_callback_t fn; void *ctx; };
std::map<std::string, Binding> bindings;

void init(decltype(&scs_input_init) input, decltype(&scs_telemetry_init) telemetry) {
    scs_input_init_params_v100_t in{};
    scs_telemetry_init_params_v101_t tel{};
    in.common.game_id = tel.common.game_id = "eut2";
    in.common.log = tel.common.log = [](scs_log_type_t, const char *) {};
    in.register_device = [](const scs_input_device_t *d) {
        assert(d->type == SCS_INPUT_DEVICE_TYPE_semantical && d->input_count == Axes{}.size());
        const std::string names[] = {"steering", "aforward", "abackward", "parkingbrake", "activate", "engine"};
        for (unsigned i = 0; i < d->input_count; ++i) {
            assert(d->inputs[i].name == names[i]);
            assert(d->inputs[i].value_type == (i >= 3 ? SCS_VALUE_TYPE_bool : SCS_VALUE_TYPE_float));
        }
        device = *d;
        return SCS_RESULT_ok;
    };
    tel.register_for_event = [](scs_event_t, scs_telemetry_event_callback_t fn, void *) {
        onEvent = fn;
        return SCS_RESULT_ok;
    };
    tel.register_for_channel = [](const char *name, scs_u32_t index, scs_value_type_t type,
                                  scs_u32_t flags, scs_telemetry_channel_callback_t fn, void *ctx) {
        assert(index == SCS_U32_NIL && (flags & SCS_TELEMETRY_CHANNEL_FLAG_each_frame));
        bindings[name] = {type, fn, ctx};
        return SCS_RESULT_ok;
    };
    assert(input(0, &in) == SCS_RESULT_unsupported);
    assert(telemetry(0, &tel) == SCS_RESULT_unsupported);
    assert(input(SCS_INPUT_VERSION_1_00, &in) == SCS_RESULT_ok);
    assert(telemetry(SCS_TELEMETRY_VERSION_1_01, &tel) == SCS_RESULT_ok);
    onEvent(SCS_TELEMETRY_EVENT_started, nullptr, nullptr);
}

Axes poll(Key k = Key::released) {
    key = k;
    Axes axes{};
    scs_input_event_t e{};
    for (unsigned i = 0; i < axes.size(); ++i) {
        const auto flags = i ? 0 : SCS_INPUT_EVENT_CALLBACK_FLAG_first_in_frame;
        assert(device.input_event_callback(&e, flags, nullptr) == SCS_RESULT_ok);
        assert(e.input_index == i);
        axes[i] = i >= 3 ? e.value_bool.value : e.value_float.value;
    }
    assert(device.input_event_callback(&e, 0, nullptr) == SCS_RESULT_not_found);
    return axes;
}

Axes step(Key k, int metres, float speed = 10, float brake = 0, bool missing = false) {
    onEvent(SCS_TELEMETRY_EVENT_frame_start, nullptr, nullptr);
    for (auto &[name, b] : bindings) {
        scs_value_t value{};
        value.type = b.type;
        if (name == "truck.world.placement") value.value_dplacement.position.z = -metres;
        else if (name == "truck.brake.parking") value.value_bool.value = gps.parked;
        else if (b.type == SCS_VALUE_TYPE_bool) value.value_bool.value = name == "truck.engine.enabled" && gps.engine;
        else if (name == "truck.fuel.amount") value.value_float.value = gps.litres;
        else if (name == "rest.stop") value.value_s32.value = gps.rest;
        else if (name == "truck.displayed.gear") value.value_s32.value = gps.gear;
        else if (name == "truck.navigation.distance") value.value_float.value = gps.left;
        else if (name == "truck.navigation.speed.limit") value.value_float.value = gps.limit;
        else if (name == "local.scale") value.value_float.value = gps.scale;
        else if (name == "truck.speed") value.value_float.value = speed;
        else if (name == "truck.input.brake") value.value_float.value = brake;
        else value.value_float.value = 0;
        b.fn(name.c_str(), SCS_U32_NIL, missing && name == "truck.speed" ? nullptr : &value, b.ctx);
    }
    onEvent(SCS_TELEMETRY_EVENT_frame_end, nullptr, nullptr);
    return poll(k);
}

void integration() {
    const auto idle = Key::released;
    assert(step(idle, 0) == Axes{});
    assert(step(idle, 0) == Axes{});
    for (int i = 0; i < 100; ++i) assert(step(i < 4 ? Key::record : idle, i) == Axes{});
    assert(step(Key::record, 100) == Axes{} && validRoute(saved));
    assert(saved.size() == 50);
    assert(step(idle, 5) == Axes{});
    auto a = step(Key::drive, 5, 5);
    assert(a[1] > 0 && a[2] == 0);
    a = step(Key::drive, 6, 16);
    assert(a[1] == 0 && a[2] > 0);
    assert(step(Key::cancel, 7) == Axes{});
    for (int reason = 0; reason < 5; ++reason) {
        assert(step(idle, 10) == Axes{} && step(Key::drive, 10, 5)[1] > 0);
        if (reason == 0) assert(step(idle, 11, 5, 1) == Axes{});
        if (reason == 1) assert(step(idle, 11, 5, 0, true) == Axes{});
        if (reason == 2) assert(step(idle, 90, 5) == Axes{}); // teleport
        if (reason == 3) device.input_active_callback(0, nullptr);
        if (reason == 4) onEvent(SCS_TELEMETRY_EVENT_paused, nullptr, nullptr);
        assert(poll() == Axes{} && step(idle, 12, 5) == Axes{});
    }
    onEvent(SCS_TELEMETRY_EVENT_started, nullptr, nullptr);
    assert(step(idle, 93) == Axes{} && step(Key::drive, 93, 5) == Axes{});
    saved[1].x = NAN;
    assert(!validRoute(saved));
}

void curves(double sign) {
    Route bend;
    for (int i = 0; i < 50; ++i) {
        const double angle = i * 2.5 / 80;
        bend.push_back({sign * 80 * (1 - std::cos(angle)), 0, -80 * std::sin(angle), 10});
    }
    assert(validRoute(bend));
    Frame f{{0, 0, 0, 10}, 0, 8, 0, 0, 0, 0, false, true};
    Driver d;
    double yaw = 0;
    for (int i = 0; i < 450; ++i) { // 90 m at 10 m/s, simplified bicycle model
        assert(d.follow(bend, f, i == 0, 0.02));
        assert(d.brake > 0 && d.throttle == 0);
        yaw += 0.2 * std::tan(d.steer * 0.60) / 4.0;
        f.truck.x += 0.2 * std::sin(yaw);
        f.truck.z -= 0.2 * std::cos(yaw);
        f.heading = -yaw / 6.283185307179586;
        f.steer = -d.steer;
        f.brake = d.brake;
    }
    assert(distance(f.truck, bend[36]) < 0.5);
    f.heading += 0.5;
    assert(!d.follow(bend, f, false, 0.02));
}

void navigationSDK(const Guide &straight) {
    const auto idle = Key::released;
    auto request = [&] {
        sample = {straight, 1};
        for (auto key : {idle, Key::option, Key::option, idle, Key::option, idle})
            assert(step(key, 0, 0) == Axes{});
    };
    request(); // no route: do not open a window feed or use the saved path
    assert(!capturing && lastCue == Cue::takeover);
    gps.left = 900;
    gps.gear = -1;
    request();
    assert(!capturing);
    gps = {900};
    sample = {straight, 1};
    hud.cap = 36;
    hud.adjust(5); assert(hud.cap == 36);
    hud.adjust(-5); assert(hud.cap == 31);
    hud.adjust(-1); assert(hud.cap == 30);
    hud.adjust(1); assert(hud.cap == 31);
    hud.adjust(5); assert(hud.cap == 36);
    hud.cap = 12;
    hud.adjust(-5); assert(hud.cap == 9);
    hud.adjust(-1); assert(hud.cap == 9);
    hud.cap = 12;
    hud.requestTime = Dashboard::now();
    hud.command = 1;
    assert(step(idle, 0, 5) == Axes{} && hud.state == 4);
    ++sample.serial;
    assert(step(idle, 1, 5)[2] > 0 && hud.state == 5);
    hud.command = 2;
    assert(step(idle, 2, 5) == Axes{} && !hud.state && !capturing);
    hud.cap = 36;
    for (int reason = 0; reason < 11; ++reason) {
        gps = {900};
        if (reason == 10) gps.left = 36;
        request();
        assert(capturing && lastCue == Cue::searching && step(idle, 0, 0) == Axes{});
        ++sample.serial;
        auto start = step(idle, 0, 0);
        assert(lastCue == Cue::driving && start[1] > 0 && start[2] == 0 && start[3] == 0);
        gps.limit = 4;
        auto slowing = step(idle, 1, 8);
        assert(slowing[1] == 0 && slowing[2] > 0 && slowing[3] == 0);
        if (reason == 0) sample.guide = {};
        if (reason == 1) sample.age = 0.3;
        if (reason == 2) sample.failed = true;
        if (reason == 3) gps.left = 0; // far-away disappearance is not an arrival
        if (reason == 4) gps.gear = -1;
        if (reason == 5) sample.guide.x -= 50;
        if (reason == 6) gps.left = NAN;
        if (reason == 10) sample.guide = {}; // even near the end, a hidden HUD is not a short stub
        assert(step(reason == 7 ? Key::cancel : idle, 2, 7, reason == 8 ? 1 : 0, reason == 9) == Axes{});
        assert(!capturing && lastCue == Cue::takeover && step(idle, 3, 7) == Axes{});
    }
    gps = {19 * 18, 19}; // scaled metres from the advisor
    request();
    ++sample.serial;
    assert(step(idle, 0, 0)[1] > 0);
    gps.left = 19 * 11;
    assert(step(idle, 7, 6)[2] > 0);
    gps.left = 19 * 4;
    assert(step(idle, 14, 2)[2] > 0 && !capturing);
    gps.left = 0;
    auto hold = step(idle, 15, 0);
    assert(hold[1] == 0 && hold[2] > 0 && hold[3] == 1);
    assert(step(idle, 15, 0)[3] == 0); // do not toggle parking off while awaiting confirmation
    gps.parked = true;
    assert(step(idle, 15, 0) == Axes{} && lastCue == Cue::arrived);
    assert(poll() == Axes{} && !capturing);
}

void stationSDK(const Guide &straight) {
    const auto idle = Key::released;
    gps = {900};
    saved.clear();
    // A double tap *while recording* cycles markers, never starts navigation.
    step(idle, 0);
    for (int i = 0; i <= 80; i += 2) {
        step(i ? idle : Key::record, i, 4);
        if (i != 40) continue;
        for (Cue cue : {Cue::check, Cue::toll, Cue::fuel, Cue::rest, Cue::recording, Cue::check, Cue::toll}) {
            assert(step(Key::option, i, 0) == Axes{} && lastCue == cue && !capturing);
            assert(step(idle, i, 0) == Axes{});
        }
    }
    step(Key::record, 81);
    assert(lastCue == Cue::saved && learnedSites.size() == 1 && saved.empty());
    auto &stop = learnedSites.front().stops.front();
    assert(stop.index == 20 && stop.kind == Kind::toll);
    auto enter = [&] {
        sample = {straight, 1};
        gps.parked = false;
        gps.engine = true;
        for (auto key : {idle, Key::option, idle, Key::option, idle}) assert(step(key, 0, 0) == Axes{});
        if (!savedOK) { assert(!capturing && lastCue == Cue::takeover); return; }
        ++sample.serial;
        assert(step(idle, 0, 0)[1] > 0 && lastCue == Cue::driving);
        assert(step(idle, 1, 3)[1] > 0 && lastCue == Cue::entering);
        sample.guide = {}; // red line disappears off the highway
        for (int i = 5; i < 40; i += 5) assert(step(idle, i, 3)[3] == 0);
        auto a = step(idle, 40, 0);
        assert(a[3] && !a[4] && !a[5] && a[2] > 0);
        gps.parked = true;
    };
    savedOK = false;
    enter();
    savedOK = true;
    for (bool paid : {false, true}) {
        enter();
        scs_telemetry_gameplay_event_t receipt{};
        receipt.id = "player.tollgate.paid";
        if (paid) onEvent(SCS_TELEMETRY_EVENT_gameplay, &receipt, nullptr);
        assert(step(idle, 40, 0)[4] == !paid && lastCue == Cue::waiting);
        onEvent(SCS_TELEMETRY_EVENT_gameplay, &receipt, nullptr);
        assert(step(idle, 40, 0) == Axes{});
        for (auto k : {Key::option, idle, Key::option, idle}) assert(step(k, 40, 0) == Axes{});
        assert(!capturing && lastCue == Cue::takeover);
    }
    scs_named_value_t attr[2]{};
    attr[0].name = "fuel.capacity";
    attr[0].value.type = SCS_VALUE_TYPE_float;
    attr[0].value.value_float.value = 800;
    scs_telemetry_configuration_t cfg{};
    cfg.id = "truck";
    cfg.attributes = attr;
    onEvent(SCS_TELEMETRY_EVENT_configuration, &cfg, nullptr);
    stop.kind = Kind::fuel;
    gps.litres = 100;
    enter();
    assert(step(idle, 40, 0)[5] == 1 && step(idle, 40, 0) == Axes{});
    gps.engine = false;
    assert(step(idle, 40, 0)[4] == 1 && lastCue == Cue::fuel);
    assert(step(Key::cancel, 40, 0) == Axes{} && !capturing);
    stop.kind = Kind::rest;
    gps.rest = 20;
    mapSites.swap(learnedSites);
    enter();
    assert(step(idle, 40, 0)[5] == 1);
    gps.engine = false;
    assert(step(idle, 40, 0)[4] == 1 && lastCue == Cue::rest);
    onEvent(SCS_TELEMETRY_EVENT_paused, nullptr, nullptr);
    assert(poll() == Axes{} && !capturing);
    onEvent(SCS_TELEMETRY_EVENT_started, nullptr, nullptr);
    assert(step(idle, 40, 0) == Axes{});
    std::puts("OK: station recording, toll event, six SDK controls, cancellation during fuel/rest");
}

int main(int argc, char **argv) {
    assert(argc == 2 || argc == 3);
    void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL | RTLD_FIRST);
    if (!lib) { std::puts(dlerror()); return 1; }
    init(reinterpret_cast<decltype(&scs_input_init)>(dlsym(lib, "scs_input_init")),
         reinterpret_cast<decltype(&scs_telemetry_init)>(dlsym(lib, "scs_telemetry_init")));
    assert(step(Key::released, 0) == Axes{});
    for (const char *name : {"scs_input_shutdown", "scs_telemetry_shutdown"}) {
        reinterpret_cast<void (*)()>(dlsym(lib, name))();
    }
    bindings.clear();
    dlclose(lib);
    std::puts("OK: x86_64 dylib load, SDK registration, neutral input, shutdown");
    init(scs_input_init, scs_telemetry_init);
    integration();
    curves(1);
    curves(-1);
    std::puts("OK: recording, playback, speed control, disengagement, left/right turns");
    const auto straight = navigationTests();
    navigationSDK(straight);
    std::puts("OK: navigation interlocks, launch, speed limit, loss of guidance and confirmed parking");
    stationSDK(straight);
    stationTests(straight, argc == 3 ? argv[2] : nullptr);
}
