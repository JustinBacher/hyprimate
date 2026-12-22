#include <array>
#include <cstdint>
#include <span>

#include "hyprimate_wasm_v1.h"
#include "parameter_indices.hpp"
#include "window/bubble/Bubble.hpp"

namespace {
    hyprimate::BubbleFormation formation;
    std::array<std::array<float, 16>, hyprimate::BUBBLE_FORMATION_CAPACITY> instances{};
}  // namespace

extern "C" HYPRIMATE_ENTRY("begin") std::int32_t begin() {
    HyprimateFrameV1 frame{};
    if (hyprimate_frame(&frame) != 0 || !(frame.width > 0) || !(frame.height > 0)) return -1;
    formation.begin({frame.width, frame.height}, frame.seed);
    return 0;
}

extern "C" HYPRIMATE_ENTRY("step") std::int32_t step() {
    HyprimateFrameV1 input{};
    if (hyprimate_frame(&input) != 0 || !(input.width > 0) || !(input.height > 0)) return -1;
    const hyprimate::Vec2 size{input.width, input.height};
    formation.advance(input.progress, size);
    hyprimate::BubbleFrame frame{};
    frame.size = size;
    formation.write_frame(frame);
    std::uint32_t count = 0;
    for (const auto &b : std::span(frame.formation).first(frame.formation_count)) {
        if (!(b.visibility > 0 && b.radius > 0)) continue;
        instances[count++] = {float(b.centre.x),
            float(b.centre.y),
            float(b.radius),
            float(b.growth),
            float(b.anchor.x),
            float(b.anchor.y),
            float(b.attach),
            float(b.collapse),
            float(b.thickness),
            float(b.seed),
            float(b.flow),
            float(b.visibility),
            float(b.squash.x),
            float(b.squash.y),
            0,
            0};
    }
    HyprimateParameterV1 value{HyprimateInt, 0, {count, 0, 0, 0}};
    return hyprimate_set_parameter(PASS_STEP_INSTANCE_COUNT, &value) ||
                   hyprimate_upload(0, instances.data(), sizeof(instances))
               ? -1
               : 0;
}
