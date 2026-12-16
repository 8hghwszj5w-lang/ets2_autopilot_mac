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
Key hotkey() { return key; }
void sound(Cue) {}
bool save(const Route &path) { saved = path; return true; }
Route load() { return saved; }
} // namespace pilot

using namespace pilot;
using Axes = std::array<float, 3>;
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
        assert(d->type == SCS_INPUT_DEVICE_TYPE_semantical && d->input_count == 3);
        const std::string names[] = {"steering", "aforward", "abackward"};
        for (int i = 0; i < 3; ++i) assert(d->inputs[i].name == names[i]);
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
    for (unsigned i = 0; i < 3; ++i) {
        const auto flags = i ? 0 : SCS_INPUT_EVENT_CALLBACK_FLAG_first_in_frame;
        assert(device.input_event_callback(&e, flags, nullptr) == SCS_RESULT_ok);
        assert(e.input_index == i);
        axes[i] = e.value_float.value;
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
        else if (b.type == SCS_VALUE_TYPE_bool) value.value_bool.value = name == "truck.engine.enabled";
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

int main(int argc, char **argv) {
    assert(argc == 2);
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
}
