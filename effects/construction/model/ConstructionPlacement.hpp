#pragma once

#include "shared/Core.hpp"

namespace hyprimate::construction {

    struct PlacementRecipe {
        // World-space angles, not multiplied by walk direction. Positive roll uses the right
        // heel as its pivot, negative roll the left, so the opposite end rises.
        double roll = 0, yaw = 0;
        double approach_y = 0;  // Initial heel offset from the seat, positive down.
        double nudge = 0;  // Signed horizontal correction during alignment; zero at the seat.
        double pace = 1;  // Multiplier for the job span.
        double approach_x = 0;  // Requested signed walk shortened to fit the reserved stations.
        double access_side = 0;  // -1 left, +1 right, 0 no side guide.
        std::size_t carriers = 1;
        bool staffed = false, ladder = false, side_guide = false, weld = false, fasten = false;
    };

    // All boxes are capture-local logical pixels. Supported means a predecessor has seated
    // underneath the bay and can support its work deck. Availability excludes workers already
    // reserved by overlapping jobs. Access still requires the scene's actual deck/ladder geometry.
    [[nodiscard]] inline PlacementRecipe compose_placement(Box bay,
        Box body,
        Box area,
        double approach_x,
        bool supported,
        bool receiving,
        std::uint64_t &seed,
        unsigned available) noexcept {
        PlacementRecipe recipe;
        if (receiving) {
            // The dedicated receiving beat owns its original motion, crew and seed delay.
            recipe.approach_x = approach_x;
            recipe.staffed = available > 0;
            return recipe;
        }

        // Draw once per scheduled bay, including unstaffed bays. Geometry or crew availability
        // changing an optional role must not change the draws for later bays.
        const double heelDraw = unit_draw(seed), yawDraw = unit_draw(seed),
                     liftDraw = unit_draw(seed);
        const double alignDraw = unit_draw(seed), finishDraw = unit_draw(seed);

        constexpr double stanceInset = 29, bootRoom = 14, headRoom = 44, deckThickness = 5;
        constexpr double guideOutset = 16, guideGap = 26, accessApron = 36, ladderApron = 46;
        const double right = bay.x + bay.w, floor = bay.y + bay.h;
        const double below = body.y + body.h - floor;
        const double areaRight = area.x + area.w, areaBottom = area.y + area.h;
        const double leftRoom = bay.x - area.x, rightRoom = areaRight - right;
        const double mass = smoothstep(15000, 78000, bay.w * bay.h);
        const double broad = smoothstep(130, 300, bay.w);
        const double upright = smoothstep(.38, 1.06, bay.h / bay.w);
        const double inset = std::min(stanceInset, bay.w * .5);
        const double leftStance = bay.x + inset, rightStance = right - inset;
        const double insideLeft = area.x + bootRoom, insideRight = areaRight - bootRoom;
        const bool leftFits = leftStance >= insideLeft && leftStance <= insideRight;
        const bool rightFits = rightStance >= insideLeft && rightStance <= insideRight;
        recipe.staffed = available > 0 && (supported || below <= 1) && bay.w >= 46 &&
                         floor >= area.y + headRoom && floor + deckThickness <= areaBottom &&
                         (leftFits || rightFits);

        // Only count the exterior apron as known clear. An interior side may already be
        // occupied by a neighbor; the predecessor under this bay doesn't establish side access.
        const bool outerLeft = bay.x <= body.x + 1, outerRight = right >= body.x + body.w - 1;
        const bool outer = outerLeft || outerRight;
        const bool leftAccess = outerLeft && leftRoom >= accessApron;
        const bool rightAccess = outerRight && rightRoom >= accessApron;
        // An intentionally short traverse leaves room for a vertical placement. Losing
        // horizontal clearance at an output edge does not turn a lateral job into one.
        const double vertical = supported ? 1 - smoothstep(13, 24, std::abs(approach_x)) : 0;
        const bool wantsGuide = recipe.staffed && supported && below >= 36 &&
                                (leftAccess || rightAccess) && (mass >= .43 || upright >= .60);
        const bool guideLeft = leftAccess && (!rightAccess || leftRoom >= rightRoom);
        // Require room for the upper rungs and the braced approach below the deck.
        const bool ladderAccess = wantsGuide && below >= 52 && floor - area.y >= headRoom + 26 &&
                                  areaBottom - floor >= 40 &&
                                  (guideLeft ? leftRoom : rightRoom) >= ladderApron;
        // On a clear traverse, one worker can take the ladder while the other brings
        // the load across. A short or stationary job still varies its second role.
        const bool prefersGuide =
            wantsGuide && available == 2 &&
            ((ladderAccess && std::abs(approach_x) >= 24) || finishDraw < .72);
        // Outer vertical loads steer from their low heel; a partner at the opposite
        // end would limit the yaw too much. Extra-wide jobs can trade yaw for support.
        const bool needsSteeringRoom = outer && vertical > .65 && bay.w < 304;
        if (recipe.staffed && !prefersGuide && !needsSteeringRoom && available >= 2 && leftFits &&
            rightFits && bay.w >= 100 && .69 * mass + .59 * broad + .16 * liftDraw >= .57) {
            recipe.carriers = 2;
            if (available >= 3 && bay.w >= 304 && body.w >= 1040 && body.h >= 520 && mass > .88)
                recipe.carriers = 3;
        }
        if (wantsGuide && available > recipe.carriers) {
            recipe.side_guide = true;
            recipe.access_side = guideLeft ? -1 : 1;
            recipe.ladder = ladderAccess;
        }

        const double walkLeft = recipe.access_side < 0
                                    ? std::max(insideLeft, bay.x - guideOutset + guideGap)
                                    : insideLeft;
        const double walkRight = recipe.access_side > 0
                                     ? std::min(insideRight, right + guideOutset - guideGap)
                                     : insideRight;
        const auto walkRoom = [&](double leftmost, double rightmost) {
            return std::max(0.0, approach_x < 0 ? leftmost - walkLeft : walkRight - rightmost);
        };
        bool heel_right = heelDraw >= .5;
        if (recipe.staffed) {
            if (leftFits != rightFits) {
                heel_right = rightFits;
            } else if (recipe.carriers == 1) {
                const double same = heel_right ? rightStance : leftStance;
                const double other = heel_right ? leftStance : rightStance;
                if (walkRoom(same, same) < std::min(12.0, std::abs(approach_x)) &&
                    walkRoom(other, other) > walkRoom(same, same) + 8)
                    heel_right = !heel_right;
            }
            const double heel = heel_right ? rightStance : leftStance;
            const double room =
                recipe.carriers == 1 ? walkRoom(heel, heel) : walkRoom(leftStance, rightStance);
            recipe.approach_x = std::copysign(std::min(std::abs(approach_x), room), approach_x);
        } else {
            // The load can still come in from the visible apron without inventing a foothold.
            const double room = std::max(0.0, approach_x < 0 ? leftRoom : rightRoom);
            recipe.approach_x = std::copysign(std::min(std::abs(approach_x), room), approach_x);
        }

        const bool paired = recipe.carriers > 1;
        const double verticalHeight = 28 + 4 * upright + 2 * liftDraw;
        const double lateralY = (supported ? -1 : 1) * (.7 + 3 * upright) * (.6 + .4 * liftDraw);
        const double verticalY = outer ? -verticalHeight : verticalHeight;
        const double yIntent = (1 - vertical) * lateralY + vertical * verticalY;
        const double yLimit = paired ? 29 : 34;
        const double overhangRoom = leftAccess || rightAccess ? 12 : 0;
        const double aboveRoom = std::clamp(bay.y - area.y + overhangRoom, 0.0, yLimit);
        const double belowRoom = std::clamp(areaBottom - floor - deckThickness, 0.0, yLimit);
        recipe.approach_y = std::clamp(yIntent, -aboveRoom, belowRoom);
        // Roll supplies the large visible rise around a low heel, rather than carrying the
        // actors' feet upward. Opposite-end gloves have a smaller rise/depth budget than
        // the free end of a single-worker load. Leave slack for an already-raised heel.
        const double tipRise =
            paired ? 14 - .25 * std::max(0.0, -recipe.approach_y) : 22 + 21 * vertical;
        const double shapeRoll =
            (.022 + (.15 + .118 * vertical) * upright) * (.66 + .34 * alignDraw);
        recipe.roll = (heel_right ? 1 : -1) * std::min({shapeRoll, tipRise / bay.w, 44 / bay.h});
        const double shapeYaw =
            (.045 + .145 * upright) * (.65 + .35 * liftDraw) + vertical * (.24 + .055 * yawDraw);
        const double yawLimit = (paired ? 8 : 48 + 60 * vertical) / bay.w;
        // In a rise from below the ledge, turn the free end toward the viewer so it
        // clears the supporting deck. A lateral/descending job can turn either way.
        const double yawSign = vertical > .5 && recipe.approach_y > 0 ? (heel_right ? 1 : -1)
                                                                      : (yawDraw < .5 ? -1 : 1);
        recipe.yaw = yawSign * std::min({shapeYaw, yawLimit, .44});

        const double correction = 2.0 + 3.5 * std::max(mass, upright);
        recipe.nudge = (alignDraw < .48 ? -1 : 1) * correction;
        recipe.pace = .90 + .19 * mass + .036 * broad + .035 * liftDraw;
        const bool finishJoint =
            recipe.staffed && (recipe.side_guide || paired || mass > .56 ||
                                  (supported && bay.w >= 108 && finishDraw > .38));
        recipe.weld = finishJoint && .66 * mass + .20 * upright + .26 * finishDraw > .63;
        recipe.fasten = finishJoint && !recipe.weld;
        return recipe;
    }

}  // namespace hyprimate::construction
