#pragma once

#include "window/cloth/ClothFlutter.hpp"

namespace hyprimate::cloth_detail {
    // Native movement consumption: loads the SPSC queue cursors, then delegates the pure
    // pair rules (consume until the pair brackets wanted, copy the pair before releasing
    // queue slots back to the producer, hold playback time) to the shared thread-free
    // cloth_detail::consume_movement_pair in ClothMovementStep.hpp, which the package
    // guest adapter uses with its ring cursor instead.
    bool consume_movement(
        ClothFlutter::Run &run, ClothFlutter::MovementPlayback &playback, double wanted) noexcept;
}  // namespace hyprimate::cloth_detail
