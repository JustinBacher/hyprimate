#include <numbers>

#include "ConstructionCrew.hpp"
#include "ConstructionKinematics.hpp"

namespace hyprimate::construction {
    namespace {
        constexpr double ARM_UPPER = 10.5, ARM_LOWER = 10.2;
        constexpr double THIGH_LENGTH = 11.3, SHIN_LENGTH = 10.8;
        constexpr double GLOVE_REACH = 3.5;
        constexpr double HIP_HEIGHT = 23.1, TORSO_HEIGHT = 13.2, HEAD_RISE = .9;
        constexpr double STANDING_ANKLE = 4.4;

        struct BootStep {
            double progress, lift;
        };

        BootStep footfall(double stride, bool near, double lead, double lift) noexcept {
            const double first = near ? 0 : .25, second = near ? .5 : .75;
            const double landed = lead * smoothstep(first, first + .25, stride) +
                                  (1 - lead) * smoothstep(second, second + .25, stride);
            const double start = stride < .5 ? first : second;
            const double swing =
                std::sin(std::numbers::pi * std::clamp((stride - start) * 4, 0.0, 1.0));
            return {landed, lift * swing * swing};
        }

        constexpr double LADDER_HALF_WIDTH = 7;
        constexpr int LADDER_SPACES = 6;

        constexpr Vec3 ladder_rung(const CrewLadder &ladder, double index) noexcept {
            return mix(ladder.base, ladder.top, index / LADDER_SPACES);
        }

        void painted_bar(ConstructionBatch &batch,
            Vec3 start,
            Vec3 end,
            double width,
            Tint color,
            double opacity) noexcept {
            const Vec3 along = end - start;
            const Vec3 cross = unit({along.y, -along.x, 0}, {1, 0, 0}) * width;
            quad(batch, start - cross * .5, along, cross, tint(color, opacity));
        }

        void draw_ladder(ConstructionBatch &batch,
            const CrewLadder &ladder,
            double opacity,
            double scale) noexcept {
            const Vec3 side{LADDER_HALF_WIDTH * scale, 0, 0};
            painted_bar(batch,
                ladder.base - side,
                ladder.top - side,
                2.4 * scale,
                {67, 82, 98, 255},
                opacity);
            painted_bar(batch,
                ladder.base + side,
                ladder.top + side,
                2.4 * scale,
                {115, 137, 145, 255},
                opacity);
            const double rungThickness = 1.8 * scale;
            for (int i = 1; i < LADDER_SPACES; ++i) {
                // Align the top edge, not the rung's center, to the boot sole sockets.
                const Vec3 rung = ladder_rung(ladder, i) + Vec3{0, rungThickness * .5, 0};
                painted_bar(
                    batch, rung - side, rung + side, rungThickness, {171, 157, 112, 255}, opacity);
            }
        }

        void draw_torch(
            ConstructionBatch &batch, Vec3 grip, Vec3 tool, double opacity, double scale) noexcept {
            // Battery/insulated barrel, collar, and short electrode with a shared tip.
            painted_bar(batch,
                grip - tool * .18,
                grip + tool * .51,
                4.4 * scale,
                {47, 109, 123, 255},
                opacity);
            painted_bar(batch,
                grip + tool * .51,
                grip + tool * .73,
                3.1 * scale,
                {36, 47, 58, 255},
                opacity);
            painted_bar(
                batch, grip + tool * .73, grip + tool, 1.5 * scale, {218, 159, 95, 255}, opacity);
        }

        void weld_flash(ConstructionBatch &batch, Vec3 tip, double opacity, double scale) noexcept {
            painted_bar(batch,
                tip + Vec3{-2.2 * scale, 0, 0},
                tip + Vec3{2.2 * scale, 0, 0},
                1.4 * scale,
                {176, 225, 255, 255},
                opacity);
            painted_bar(batch,
                tip + Vec3{0, -3.1 * scale, 0},
                tip + Vec3{0, 3.1 * scale, 0},
                1.2 * scale,
                {247, 252, 255, 255},
                opacity);
        }

        struct Limb {
            Vec3 root, joint, end;
        };

        // Keep authored lengths. Stance and contact planning put targets inside this reach
        // envelope. Unlike the planar solvers: the bend hint is orthogonalized, the inset
        // is the authored .001*upper/ARM_UPPER, and the end is always reconstructed along
        // the direction (never the raw target).
        Limb solve(Vec3 root, Vec3 target, Vec3 bend_hint, double upper, double lower) noexcept {
            const Vec3 delta = target - root;
            const Vec3 direction = unit(delta, {1, 0, 0});
            const double epsilon = .001 * upper / ARM_UPPER;
            const TwoLinkTriangle tri = two_link_triangle(length(delta), upper, lower, epsilon);
            const Vec3 bend = unit(bend_hint - direction * dot(bend_hint, direction), {0, 0, 1});
            return {
                root, root + direction * tri.along + bend * tri.rise, root + direction * tri.reach};
        }

        void draw_leg(ConstructionBatch &batch,
            const Limb &leg,
            Part thigh,
            Part shin,
            Part boot,
            double facing,
            double opacity,
            double scale) noexcept {
            stamp_link(batch, thigh, leg.root, leg.joint, opacity);
            stamp_link(batch, shin, leg.joint, leg.end, opacity);
            stamp(batch,
                boot,
                leg.end,
                {.180 * facing * scale, 0, 0},
                {0, STANDING_ANKLE * scale / (boot.tip.y - boot.pivot.y), 0},
                opacity);
        }

        void draw_arm(ConstructionBatch &batch,
            const Limb &arm,
            Part sleeve,
            Part forearm,
            double opacity) noexcept {
            stamp_link(batch, sleeve, arm.root, arm.joint, opacity);
            stamp_link(batch, forearm, arm.joint, arm.end, opacity);
        }
    }  // namespace

    void draw_crew(ConstructionBatch &batch, const CrewCues &c) noexcept {
        const double scaleValue = c.scale;
        if (!std::isfinite(scaleValue) || scaleValue <= 0) return;
        const double opacity =
            smoothstep(0, .15, c.arrival) * (1 - smoothstep(.28, 1, c.departure));
        if (opacity <= 0) return;

        const double f = c.facing, t = c.work;
        const auto facingValue = [f, scaleValue](double x, double y, double z = 0) {
            return Vec3{f * x, y, z} * scaleValue;
        };
        const double distance = c.departure > 0 ? c.approach * .65 : c.approach;
        const double stride = c.departure > 0 ? 1 - c.departure : c.arrival;
        const Vec3 ladderAxis = c.ladder.top - c.ladder.base;
        const bool onLadder = dot(ladderAxis, ladderAxis) > 0;
        if (onLadder) {
            const double rise = -ladderAxis.y;
            const double leanSq = ladderAxis.x * ladderAxis.x + ladderAxis.z * ladderAxis.z;
            if (!(rise >= 24 * scaleValue && rise <= 80 * scaleValue &&
                    leanSq >= 16 * scaleValue * scaleValue && leanSq <= rise * rise))
                return;
        }
        // Bias footfalls, not the shared walk offset. Both feet still plant at arrival 1.
        const double beat =
            stride + stride * (1 - stride) * (std::clamp(c.cadence, .7, 1.3) - 1) * 1.8;
        const auto near = footfall(beat, true, onLadder ? 1.0 / 3 : .37, onLadder ? 4.1 : 5.3);
        const auto far = footfall(beat, false, onLadder ? .5 : .65, onLadder ? 4.6 : 7.2);
        const double rootedX = onLadder ? 0 : walk_offset(distance, stride);
        const Vec3 farSole = onLadder ? ladder_rung(c.ladder, far.progress * 4) + facingValue(4, 0)
                                      : c.floor + facingValue(6, 0, -2.7) +
                                            Vec3{distance * (1 - far.progress) * scaleValue, 0, 0};
        const Vec3 nearSole = onLadder
                                  ? ladder_rung(c.ladder, near.progress * 3) + facingValue(-4, 0)
                                  : c.floor + facingValue(-6, 0, 2.9) +
                                        Vec3{distance * (1 - near.progress) * scaleValue, 0, 0};
        const Vec3 farAnkle = farSole + Vec3{0, (-STANDING_ANKLE - far.lift) * scaleValue, 0};
        const Vec3 nearAnkle = nearSole + Vec3{0, (-STANDING_ANKLE - near.lift) * scaleValue, 0};
        const Vec3 floorValue = onLadder ? mix(farSole, nearSole, .5) : c.floor;
        const double twist = (near.lift - far.lift) * .31;

        const bool carrying = c.job == CrewJob::Carry, guiding = c.job == CrewJob::Guide;
        const bool bracing = c.job == CrewJob::Brace, welding = c.job == CrewJob::Weld;
        const bool fastening = c.job == CrewJob::Fasten;
        const bool steadying = c.steady_during_finish && (fastening || welding);
        const double lower = 1 - smoothstep(c.hold_until, c.hold_until + .060, t);
        const double grip = carrying ? smoothstep(.025, .11, t) * lower
                                     : (bracing ? smoothstep(.26, .42, t) * lower : 0);
        const double latch = (guiding || steadying) ? smoothstep(.395, GUIDE_LATCH, t) * lower : 0;
        const double ready = guiding ? smoothstep(.7, 1, c.arrival) * lower : 0;
        const double weldPress = welding
                                     ? smoothstep(PANEL_SEAT, FASTENER_STRIKE, t) *
                                           (1 - smoothstep(WELD_COMPLETE, WELD_COMPLETE + .065, t))
                                     : 0;
        const double hit = fastening
                               ? smoothstep(FASTENER_STRIKE, FASTENER_STRIKE + .018, t) -
                                     smoothstep(FASTENER_STRIKE + .018, FASTENER_STRIKE + .055, t)
                               : 0;
        const double lean = 1.5 + twist + (bracing ? 3.5 : 2.6) * grip + 1.3 * latch - 1.3 * hit;
        Vec3 hips = floorValue +
                    facingValue(1.5 * grip - 1.6 * hit,
                        -HIP_HEIGHT - .14 * (near.lift + far.lift) + 2.4 * grip + 1.5 * latch) +
                    Vec3{rootedX * scaleValue, 0, 0};
        // Keep a small fitter's body within reach of the fastener in depth instead
        // of stretching the arm or letting the hammer miss the contact.
        const double striking =
            fastening ? smoothstep(PANEL_SEAT, FASTENER_STRIKE, t) *
                            (1 - smoothstep(FASTENER_STRIKE, FASTENER_STRIKE + .10, t))
                      : 0;
        const Vec3 strikeWrist = c.near_contact - facingValue(9.1, 2.6, -1.1);
        if (striking > 0 && std::abs(strikeWrist.z - hips.z) > (ARM_UPPER + ARM_LOWER) * scaleValue)
            hips.z +=
                std::clamp(strikeWrist.z - hips.z, -4 * scaleValue, 4 * scaleValue) * striking;
        // Drop the pelvis to keep both authored leg chains inside the reach envelope.
        const double reach = (THIGH_LENGTH + SHIN_LENGTH - .16) * scaleValue;
        const auto reachableHip = [reach](Vec3 ankle, Vec3 root) {
            const double dx = ankle.x - root.x, dz = ankle.z - root.z;
            return ankle.y - std::sqrt(std::max(0.0, reach * reach - dx * dx - dz * dz));
        };
        hips.y = std::max({hips.y,
            reachableHip(farAnkle, hips + facingValue(-1.8, 0, -2.7)),
            reachableHip(nearAnkle, hips + facingValue(1.5, 0, 2.9))});
        const Vec3 farSocket = facingValue(-2.5 - twist * .42, 3, -2.8);
        const Vec3 nearSocket = facingValue(2 + twist * .42, 3, 2.8);
        Vec3 torso = facingValue(lean, -TORSO_HEIGHT, .5);
        const bool aiming = c.aim_contacts || bracing || onLadder || steadying;
        if (aiming && (grip + latch + weldPress > 0)) {
            // Lean the trunk toward distant sockets; don't move the soles or lengthen limbs.
            const auto reachBias = [&](Vec3 contact, Vec3 shoulder, double weight) {
                if (weight <= 0) return Vec3{};
                const Vec3 delta = contact - (hips + torso + shoulder);
                const double ease = smoothstep(16 * scaleValue, 26 * scaleValue, length(delta));
                return unit(delta, facingValue(1, 0)) * (3.0 * scaleValue * ease * weight);
            };
            const Vec3 nudge = reachBias(c.far_contact, farSocket, grip + latch) +
                               reachBias(c.near_contact, nearSocket, grip + weldPress);
            torso = unit(torso + nudge, torso) * length(torso);
        }
        if (striking > 0 && length(strikeWrist - (hips + torso + nearSocket)) >
                                (ARM_UPPER + ARM_LOWER - .001) * scaleValue) {
            const Vec3 towardContact = unit(strikeWrist - hips - nearSocket, torso) * length(torso);
            torso = unit(mix(torso, towardContact, striking), torso) * length(torso);
        }
        const Vec3 neck = hips + torso;
        const Vec3 farShoulder = neck + farSocket;
        const Vec3 nearShoulder = neck + nearSocket;
        const Limb farLeg = solve(hips + facingValue(-1.8, 0, -2.7),
            farAnkle,
            facingValue(1, 0, -.2),
            THIGH_LENGTH * scaleValue,
            SHIN_LENGTH * scaleValue);
        const Limb nearLeg = solve(hips + facingValue(1.5, 0, 2.9),
            nearAnkle,
            facingValue(1, 0, .28),
            THIGH_LENGTH * scaleValue,
            SHIN_LENGTH * scaleValue);

        const double farGrip = grip + latch;
        Vec3 far_hand =
            unit(facingValue(.68 + .32 * farGrip, .72 * (1 - farGrip), 0), facingValue(1, 0));
        Vec3 near_hand =
            unit(facingValue(.77 + .23 * grip, .64 * (1 - grip), 0), facingValue(1, 0));
        const Vec3 farIdle =
            farShoulder + facingValue(3.2 - 2.1 * twist + 7.4 * ready, 13.6 - 10.5 * ready, -.2);
        const Vec3 nearIdle = nearShoulder + facingValue(4.0 + 2.5 * twist, 13.7, 1.0);
        Vec3 far_rest = farIdle, near_rest = nearIdle;
        if (onLadder) {
            const auto railGrip = [&](double side) {
                const double yValue = floorValue.y + (-HIP_HEIGHT - TORSO_HEIGHT + 8) * scaleValue;
                const double u = std::clamp((yValue - c.ladder.base.y) / ladderAxis.y, .12, .98);
                return c.ladder.base + ladderAxis * u + facingValue(side, 0);
            };
            const Vec3 farRail = railGrip(LADDER_HALF_WIDTH);
            const Vec3 nearRail = railGrip(-LADDER_HALF_WIDTH);
            far_hand = {f, 0, 0};
            near_hand = {-f, 0, 0};
            far_rest = farRail - far_hand * (GLOVE_REACH * scaleValue);
            near_rest = nearRail - near_hand * (GLOVE_REACH * scaleValue);
        }
        if (aiming && farGrip > 0)
            far_hand =
                unit(mix(far_hand, unit(c.far_contact - farShoulder, far_hand), farGrip), far_hand);
        if (aiming && grip > 0)
            near_hand = unit(
                mix(near_hand, unit(c.near_contact - nearShoulder, near_hand), grip), near_hand);
        const Vec3 farWrist =
            mix(far_rest, c.far_contact - far_hand * (GLOVE_REACH * scaleValue), farGrip);
        Vec3 near_wrist =
            mix(near_rest, c.near_contact - near_hand * (GLOVE_REACH * scaleValue), grip);

        Vec3 tool{};
        if (c.job == CrewJob::Fasten) {
            const Vec3 tuckedTool = facingValue(3.8, -8.7, .25);
            const Vec3 raisedTool = facingValue(1.7, -9.25, -.25);
            const Vec3 strikingTool = facingValue(9.1, 2.6, -1.1);
            const Vec3 raisedTip = c.near_contact + facingValue(-13, -17, 1.2);
            const Vec3 bouncedTip = c.near_contact + facingValue(-4, -7, 1.2);
            constexpr double windup = std::lerp(PANEL_SEAT, FASTENER_STRIKE, 4.0 / 9);
            constexpr double rebound = FASTENER_STRIKE + .03, tuck = FASTENER_STRIKE + .10;
            if (t < windup) {
                const double wind = smoothstep(PANEL_SEAT, windup, t);
                near_wrist = mix(near_rest, raisedTip - raisedTool, wind);
                tool = mix(tuckedTool, raisedTool, wind);
            } else if (t < FASTENER_STRIKE) {
                const double swing = smoothstep(windup, FASTENER_STRIKE, t);
                tool = mix(raisedTool, strikingTool, swing);
                near_wrist = mix(raisedTip, c.near_contact, swing) - tool;
            } else {
                const double reboundPhase = smoothstep(FASTENER_STRIKE, rebound, t);
                const double tuckPhase = smoothstep(rebound, tuck, t);
                tool = mix(mix(strikingTool, raisedTool, reboundPhase), tuckedTool, tuckPhase);
                near_wrist =
                    mix(mix(c.near_contact, bouncedTip, reboundPhase) - tool, near_rest, tuckPhase);
            }
        } else if (welding) {
            const Vec3 tucked = unit(facingValue(.38, -.92, .1), facingValue(1, 0));
            const Vec3 nozzle = unit(c.near_contact - nearShoulder, tucked);
            const Vec3 direction = unit(mix(tucked, nozzle, weldPress), nozzle);
            tool = direction * (10.8 * scaleValue);
            near_wrist = mix(near_rest, c.near_contact - tool, weldPress);
            near_hand = direction;
        }
        const Limb farArm = solve(farShoulder,
            farWrist,
            facingValue(-.4, .82, -.52),
            ARM_UPPER * scaleValue,
            ARM_LOWER * scaleValue);
        const Limb nearArm = solve(nearShoulder,
            near_wrist,
            facingValue(-.52, .92, .65),
            ARM_UPPER * scaleValue,
            ARM_LOWER * scaleValue);

        if (onLadder) draw_ladder(batch, c.ladder, opacity, scaleValue);
        draw_leg(batch, farLeg, FAR_THIGH, FAR_SHIN, FAR_BOOT, f, opacity, scaleValue);
        draw_arm(batch, farArm, FAR_SLEEVE, FAR_FOREARM, opacity);
        stamp_link(
            batch, GLOVE, farArm.end, farArm.end + far_hand * (GLOVE_REACH * scaleValue), opacity);
        draw_leg(batch, nearLeg, NEAR_THIGH, NEAR_SHIN, NEAR_BOOT, f, opacity, scaleValue);
        stamp_link(batch, TORSO, hips, neck, opacity);
        const Vec3 down = unit(
            {-torso.x / scaleValue * .23, 1, aiming ? -torso.z / scaleValue * .12 : 0}, {0, 1, 0});
        constexpr double crown =
            (CREW_HEIGHT - HIP_HEIGHT - TORSO_HEIGHT - HEAD_RISE) / (HEAD.pivot.y - HEAD.tip.y);
        stamp(batch,
            HEAD,
            neck + facingValue(1.4, -HEAD_RISE, 1),
            Vec3{down.y, -down.x, 0} * (.20 * f * scaleValue),
            down * (crown * scaleValue),
            opacity);
        draw_arm(batch, nearArm, NEAR_SLEEVE, NEAR_FOREARM, opacity);
        if (c.job == CrewJob::Fasten)
            stamp_link(batch, HAMMER, nearArm.end, nearArm.end + tool, opacity);
        else if (welding)
            draw_torch(batch, nearArm.end, tool, opacity, scaleValue);
        stamp_link(batch,
            GLOVE,
            nearArm.end,
            nearArm.end + near_hand * (GLOVE_REACH * scaleValue),
            opacity);
        if (welding && t >= FASTENER_STRIKE && t < WELD_COMPLETE) {
            const Vec3 tipValue = nearArm.end + tool;
            const Vec3 gap = tipValue - c.near_contact;
            if (dot(gap, gap) <= .01 * .01 * scaleValue * scaleValue) {
                const double flash = 1 - smoothstep(FASTENER_STRIKE + .024, WELD_COMPLETE, t);
                weld_flash(batch, tipValue, opacity * flash, scaleValue);
            }
        }
    }

}  // namespace hyprimate::construction
