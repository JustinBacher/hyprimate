#pragma once

// Generic definitions for CWindowAnimations<Port, Styles...>. Including this
// header (directly, or by default through WindowAnimations.hpp) keeps every
// specialization implicitly instantiable, e.g. for the test oracle ports. The
// Hyprland production composition instead declares an extern template in
// StyleTypes.hpp and provides the single explicit instantiation in
// HyprWindowAnimations.cpp.

#include "WindowAnimations.tpp"
#include "WindowAnimationsClose.tpp"
#include "WindowAnimationsDraw.tpp"
#include "WindowAnimationsMapped.tpp"
