#pragma once
#include <array>
#include <cstdint>

// All coordinates are world logical pixels. Scope and owner are host metadata,
// not guest assertions; two words preserve the exact native 64-bit front seed.
struct BurnV2GroundRecord {
    std::uint32_t event, flags, motion_flags, seed_lo, seed_hi;
    float capture[4], from_capture[4], to_capture[4];
    float progress, sample_s, elapsed_s;
    float variation, front_width, fragment_density, smoke_density, ember_density;
    float wind_direction, wind_strength, gravity_strength, fire_lifetime, char_lifetime;
    std::array<float, 4> fire_color;
    std::uint32_t finish;
    std::array<float, 4> char_color;
    float char_opacity;
    float fire_distance, fire_size;
};
static_assert(sizeof(BurnV2GroundRecord) == 168);
