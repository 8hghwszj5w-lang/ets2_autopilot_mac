#pragma once
#include <cstddef>
#include <cstdint>

namespace pilot {
struct Image {
    const uint8_t *bgra;
    int width, height;
    size_t stride;
};

// Bearings in radians relative to the nose of the truck, positive to the right.
// Lengths are in marker widths so UI scaling and Retina do not change the controls.
struct Guide {
    int x = 0, y = 0, marker = 0;
    double near = 0, middle = 0, far = 0, ribbon = 0, reach = 0;
    bool visible() const { return marker > 0 && reach >= 0.7 && ribbon > 0; }
    bool valid() const { return visible() && reach >= 1.5; }
};

struct MapSample {
    Guide guide;
    uint64_t serial = 0;
    double age = 0;
    bool failed = false;
};

Guide readMap(Image image);
} // namespace pilot
