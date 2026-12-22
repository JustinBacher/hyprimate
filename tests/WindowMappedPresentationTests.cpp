#include <optional>
#include <span>
#include <vector>

#include "Check.hpp"
#include "window/WindowMappedPresentation.hpp"

using namespace hyprimate::animation;
using hyprimate::Box;

int main() {
    using Core = WindowAnimationCore;
    enum class Reentry { Retire, NextFrame, Rescan, RetireDuringSchedule, Interrupted };
    enum class Effect { Damage, Transform, WindowDamage, Overlap, Schedule1, Schedule2, End };
    constexpr Box footprint{10, 14, 120, 80};
    for (const auto reentry : {Reentry::Retire,
             Reentry::NextFrame,
             Reentry::Rescan,
             Reentry::RetireDuringSchedule,
             Reentry::Interrupted}) {
        std::optional<Core::Record> active{Core::Record{.ORIGIN = 1,
            .last_frame = 7,
            .identity_handle = {},
            .phase = Core::MappedPhase{.mapped_motion = MotionKind::Resize}}};
        active->current.running = reentry != Reentry::Interrupted;
        active->current.interrupted = reentry == Reentry::Interrupted;
        active->current.native_presentation = true;
        std::vector<MonitorId> scratch{1, 2};
        std::vector<Effect> effects;
        WindowMappedPresentation::present(footprint,
            {
                .current = [&]() -> const Core::Record * {
                    return active && active->last_frame == 7 ? &*active : nullptr;
                },
                .damage_footprint =
                    [&](const Box &box, bool profile) {
                        CHECK(box.x == footprint.x && box.w == footprint.w && !profile);
                        effects.push_back(Effect::Damage);
                        if (reentry == Reentry::Retire) active.reset();
                        if (reentry == Reentry::NextFrame) ++active->last_frame;
                    },
                .retire =
                    [&](std::optional<MotionKind> rejected, End end) {
                        CHECK(rejected == MotionKind::Resize && end == End::Interrupted);
                        effects.push_back(Effect::End);
                        active.reset();
                    },
                .set_transformer =
                    [&](bool native) {
                        CHECK(native);
                        effects.push_back(Effect::Transform);
                    },
                .damage_window = [&] { effects.push_back(Effect::WindowDamage); },
                .monitors_overlapping = [&](const Box &) -> std::span<const MonitorId> {
                    effects.push_back(Effect::Overlap);
                    return scratch;
                },
                .schedule =
                    [&](MonitorId monitor) {
                        CHECK(monitor == 1 || monitor == 2);
                        effects.push_back(monitor == 1 ? Effect::Schedule1 : Effect::Schedule2);
                        if (monitor == 1) {
                            scratch[1] = 42;
                            if (reentry == Reentry::RetireDuringSchedule) active.reset();
                        }
                    },
            });
        std::vector expected{Effect::Damage};
        if (reentry == Reentry::Interrupted) expected.push_back(Effect::End);
        if (reentry == Reentry::Rescan || reentry == Reentry::RetireDuringSchedule) {
            expected.insert(expected.end(),
                {Effect::Transform, Effect::WindowDamage, Effect::Overlap, Effect::Schedule1});
            if (reentry == Reentry::Rescan) expected.push_back(Effect::Schedule2);
        }
        CHECK(effects == expected);
    }
}
