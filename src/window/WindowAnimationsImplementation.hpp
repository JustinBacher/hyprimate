#pragma once

// Generic definitions for CWindowAnimations<Port, Styles...>. Generic ports
// include this header, which keeps every specialization implicitly
// instantiable, e.g. for the test oracle ports. The Hyprland production
// composition instead declares an extern template in StyleTypes.hpp and
// includes this header only in HyprWindowAnimations.cpp, which provides the
// single explicit instantiation.

#include "WindowAnimations.hpp"
#include "WindowAnimations.tpp"
#include "WindowAnimationsClose.tpp"
#include "WindowAnimationsDraw.tpp"
#include "WindowAnimationsMapped.tpp"
