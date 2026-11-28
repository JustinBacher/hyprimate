#include <bit>
#include <cmath>
#include <cstdint>
#include <new>

#include "hyprimate_window_v1.h"
#include "window/bubble/BubblePackage.hpp"

namespace {
using namespace hyprimate;
using bubble_package::Packet;
alignas(Bubble) unsigned char model_storage[sizeof(Bubble)];
Bubble *model = nullptr;
Packet packet{};
BubbleFormationParams formation;
BubbleMotionParams movement;
// Manifest parameter indices are lexicographic.
enum Parameter : unsigned { CurlCount, FormationCount, MicroCount, MovementMicrobubbles,
    MovementRoundness, MovementShape, MovementShapeSpeed, MovementStrength, MovementTrail,
    MovementTransparency, OpenBirthRate, OpenBuoyancy, OpenCount, OpenDamping,
    OpenGrowthVariation, OpenInteraction, OpenLinger, OpenSizeVariation, ParticleCount };
bool number(unsigned index, double &out) {
    HyprimateParameterV1 value{};
    if (hyprimate_parameter(index,&value) || value.type != HYPRIMATE_FLOAT) return false;
    out=std::bit_cast<float>(value.words[0]);
    return std::isfinite(out);
}
bool integer(unsigned index, int &out) {
    HyprimateParameterV1 value{};
    if (hyprimate_parameter(index,&value) || value.type != HYPRIMATE_INT) return false;
    out=static_cast<int>(value.words[0]);
    return true;
}
bool tunings() {
    int shape=0;
    if (!number(MovementMicrobubbles,movement.microbubbles) ||
        !number(MovementRoundness,movement.roundness) || !integer(MovementShape,shape) ||
        shape<0 || shape>2 || !number(MovementShapeSpeed,movement.shape_speed) ||
        !number(MovementStrength,movement.strength) || !number(MovementTrail,movement.trail) ||
        !number(MovementTransparency,movement.transparency) ||
        !number(OpenBirthRate,formation.birthRate) || !number(OpenBuoyancy,formation.buoyancy) ||
        !integer(OpenCount,formation.count) || !number(OpenDamping,formation.damping) ||
        !number(OpenGrowthVariation,formation.growthVariation) ||
        !number(OpenInteraction,formation.interaction) || !number(OpenLinger,formation.linger) ||
        !number(OpenSizeVariation,formation.sizeVariation)) return false;
    movement.shape=static_cast<BubbleShape>(shape);
    return true;
}
int count(unsigned slot, unsigned amount) {
    const HyprimateParameterV1 value{HYPRIMATE_INT,0,{amount,0,0,0}};
    return hyprimate_set_parameter(slot,&value);
}
}
extern "C" HYPRIMATE_ENTRY("begin") std::int32_t begin() {
    HyprimateWindowObservationV1 o{};
    if (hyprimate_window_observation(&o)) return -1;
    model = new (model_storage) Bubble;
    model->seed_motion(o.acquisition_seed);
    return 0;
}
extern "C" HYPRIMATE_ENTRY("observe") std::int32_t observe() {
    HyprimateWindowObservationV1 o{};
    if (!model || hyprimate_window_observation(&o) || !tunings()) return -1;
    HyprimateWindowStepResultV1 result{};
    if (o.flags & HYPRIMATE_WINDOW_EVENT_ENTRY) {
        if (o.event == HYPRIMATE_OPEN || o.event == HYPRIMATE_CLOSE) {
            const auto &r = o.event == HYPRIMATE_OPEN ? o.rest_capture : o.capture;
            model->begin(o.event == HYPRIMATE_OPEN ? Transition::Open : Transition::Close,
                BubbleDuration{o.requested_duration_s},o.event_seed,{r[2],r[3]},formation);
            if (!model->active()) return hyprimate_window_step_result(&result);
            if (o.event == HYPRIMATE_OPEN) {
                result.action = HYPRIMATE_WINDOW_DRIVE;
                for (int i=0;i<4;++i) result.body[i]=o.goal_body[i];
            }
        } else if (movement.strength <= 0) return hyprimate_window_step_result(&result);
    }
    if (o.flags & HYPRIMATE_WINDOW_DYING) model->advance(o.delta_s);
    else {
        if (!(o.flags & HYPRIMATE_WINDOW_OPEN_ENABLED) && model->opening()) model->reset();
        if (!(o.flags & HYPRIMATE_WINDOW_MOVEMENT_ENABLED) && model->stirred()) model->stop_motion();
        if ((o.flags & HYPRIMATE_WINDOW_MOVEMENT_ENABLED) && movement.strength>0 &&
            (o.motion_flags & HYPRIMATE_WINDOW_MOTION_SAMPLE) &&
            (o.motion_flags & HYPRIMATE_WINDOW_TRANSLATED) && (!model->active() || model->landed())) {
            model->drive({o.motion_body[0]+o.motion_body[2]*.5-o.motion_from_body[0]-o.motion_from_body[2]*.5,
                          o.motion_body[1]+o.motion_body[3]*.5-o.motion_from_body[1]-o.motion_from_body[3]*.5},
                (o.motion_flags & HYPRIMATE_WINDOW_LAYOUT_ANIMATED) &&
                !(o.flags & HYPRIMATE_WINDOW_WORKSPACE_MOVING));
        }
        const Box body{o.body[0]-o.capture[0]-o.capture[2]*.5,
            o.body[1]-o.capture[1]-o.capture[3]*.5,o.body[2],o.body[3]};
        model->advance(o.delta_s,{o.capture[2],o.capture[3]},body,
            (o.flags & HYPRIMATE_WINDOW_MOVEMENT_ENABLED) ? movement : BubbleMotionParams{});
        // The window-only manifest has no detached declaration.
        model->clear_emissions();
    }
    result.status = model->active() || (!(o.flags & HYPRIMATE_WINDOW_DYING) && model->stirred())
        ? HYPRIMATE_WINDOW_DRAW : HYPRIMATE_WINDOW_COMPLETE;
    if (result.status != HYPRIMATE_WINDOW_DRAW) result.action = HYPRIMATE_WINDOW_ACTION_NONE;
    return hyprimate_window_step_result(&result);
}
extern "C" HYPRIMATE_ENTRY("project") std::int32_t project() {
    HyprimateWindowObservationV1 o{};
    if (!model || hyprimate_window_observation(&o) || !(o.capture[2]>0 && o.capture[3]>0) ||
        !std::isfinite(o.scale) || o.scale<=0) return -1;
    bubble_package::project(*model,{o.capture[2],o.capture[3]},o.scale,packet);
    if (!is_usable(packet.bounds)) return -1;
    HyprimateWindowPoseResultV1 pose{};
    pose.bounds[0]=packet.bounds.x; pose.bounds[1]=packet.bounds.y;
    pose.bounds[2]=packet.bounds.w; pose.bounds[3]=packet.bounds.h;
    return hyprimate_window_stage_output(0,&packet.surfaces,sizeof(packet.surfaces)) ||
        hyprimate_window_stage_output(1,packet.curl_vertices ? &packet.curls : nullptr,
            packet.curl_vertices ? sizeof(packet.curls) : 0) ||
        hyprimate_window_stage_output(2,packet.formation_count ? packet.formation.data() : nullptr,
            packet.formation_count*sizeof(packet.formation[0])) ||
        hyprimate_window_stage_output(3,packet.micro_count ? packet.micro.data() : nullptr,
            packet.micro_count*sizeof(packet.micro[0])) ||
        hyprimate_window_stage_output(4,packet.particle_count ? packet.particles.data() : nullptr,
            packet.particle_count*sizeof(packet.particles[0])) ||
        count(0,packet.curl_vertices) || count(1,packet.formation_count) ||
        count(2,packet.micro_count) || count(3,packet.particle_count) ||
        hyprimate_window_pose_result(&pose);
}
