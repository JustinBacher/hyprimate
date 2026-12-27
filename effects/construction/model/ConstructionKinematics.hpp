#pragma once

#include <algorithm>
#include <cmath>

#include "shared/Core.hpp"

namespace hyprimate::construction {

    // Law-of-cosines two-link triangle shared by the construction workers.
    //
    // The scalar core owns only reach/along/rise. Each caller keeps its own
    // articulation policy around it: how its target length is measured (hypot
    // vs sqrt-of-squares), which bend direction it builds (planar sign, an
    // orthogonalized hint, or a bend-scaled rise), the reach inset it clamps
    // by, and whether the end is the wanted point or reconstructed along the
    // axis. Operand order below is the one the planar solvers used,
    // (reach*reach + upper*upper - lower*lower) / (2*reach); the crew form
    // (upper*upper + reach*reach - lower*lower) rounds identically because
    // the first addition is commutative. PieceRelocation's saturated form
    // keeps its (upper*upper - lower*lower + reach*reach) order separately.
    struct TwoLinkTriangle {
        double reach, along, rise;
    };

    [[nodiscard]] inline double two_link_reach(
        double distance, double upper, double lower, double inset) noexcept {
        return std::clamp(distance, std::abs(upper - lower) + inset, upper + lower - inset);
    }

    [[nodiscard]] constexpr double two_link_along(
        double reach, double upper, double lower) noexcept {
        return (reach * reach + upper * upper - lower * lower) / (2 * reach);
    }

    [[nodiscard]] inline double two_link_rise(double upper, double along) noexcept {
        return std::sqrt(std::max(0.0, upper * upper - along * along));
    }

    [[nodiscard]] inline TwoLinkTriangle two_link_triangle(
        double distance, double upper, double lower, double inset) noexcept {
        const double reach = two_link_reach(distance, upper, lower, inset);
        const double along = two_link_along(reach, upper, lower);
        return {reach, along, two_link_rise(upper, along)};
    }

    // PieceRelocation fixed-tip policy: without a reach clamp the along can
    // pass the upper link, so keep its ordered sum and saturate to [-upper, upper].
    [[nodiscard]] constexpr double two_link_along_saturated(
        double reach, double upper, double lower) noexcept {
        return std::clamp(
            (upper * upper - lower * lower + reach * reach) / (2 * reach), -upper, upper);
    }

    // Unit planar side for callers that fold `bend` into a scalar rise
    // (PieceRelocation). planar_two_link below instead folds bend into the
    // side components before dividing, as EdgeStretch/Carry did; the two
    // associations round differently and both are preserved.
    [[nodiscard]] inline Vec3 planar_side_unit(Vec3 delta, double planar) noexcept {
        return planar > 0 ? Vec3{delta.y / planar, -delta.x / planar, 0} : Vec3{1, 0, 0};
    }

    struct PlanarTwoLink {
        Vec3 joint, end;
        bool exact;
    };

    // Planar-bend two-link used by EdgeStretch and IntactTransportCarry.
    // `distance` and `planar` are caller-measured so each keeps its own
    // length expression (hypot vs sqrt of squared length); the axis keeps
    // the delta * (1/distance) form and the zero-length fallback {0,1,0}.
    [[nodiscard]] inline PlanarTwoLink planar_two_link(Vec3 root,
        Vec3 wanted,
        double distance,
        double planar,
        double upper,
        double lower,
        double bend,
        double inset) noexcept {
        const Vec3 delta = vec_subtract(wanted, root);
        const Vec3 axis = distance > 0 ? vec_scale(delta, 1 / distance) : Vec3{0, 1, 0};
        const Vec3 side = planar > 0 ? Vec3{bend * delta.y / planar, -bend * delta.x / planar, 0}
                                     : Vec3{bend, 0, 0};
        const TwoLinkTriangle tri = two_link_triangle(distance, upper, lower, inset);
        const bool exact = tri.reach == distance;
        return {vec_add(vec_add(root, vec_scale(axis, tri.along)), vec_scale(side, tri.rise)),
            exact ? wanted : vec_add(root, vec_scale(axis, tri.reach)),
            exact};
    }

}  // namespace hyprimate::construction
