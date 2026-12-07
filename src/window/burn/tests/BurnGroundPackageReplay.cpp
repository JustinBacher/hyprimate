#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include "GlHarness.hpp"
#include "shader/GlesRuntime.hpp"
#include "window/burn/BurnGround.hpp"
#include "../../../../examples/shaders/wasm-burn/ground_model.hpp"

namespace s = hyprimate::shader;
using namespace hyprimate;
using namespace hyprimate::animation;
namespace {
void require(bool v, const std::string &m) { if (!v) throw std::runtime_error(m); }
void box(float *v, Box b) { v[0]=b.x; v[1]=b.y; v[2]=b.w; v[3]=b.h; }
BurnGroundRecord record(unsigned event, Box from, Box to, float progress, unsigned seed) {
    BurnGroundRecord r{}; r.event=event; r.seed_lo=seed;
    r.flags=HYPRIMATE_WINDOW_WORKSPACE_VISIBLE | HYPRIMATE_WINDOW_MOVEMENT_ENABLED;
    if (event==HYPRIMATE_CLOSE) r.flags |= HYPRIMATE_WINDOW_DYING;
    box(r.capture,to); box(r.from_capture,from); box(r.to_capture,to);
    if (event>=HYPRIMATE_MOVE) r.motion_flags=HYPRIMATE_WINDOW_MOTION_SAMPLE |
        HYPRIMATE_WINDOW_TRANSLATED | (event==HYPRIMATE_RESIZE ? HYPRIMATE_WINDOW_RESIZED : 0);
    r.progress=progress; r.sample_s=1.F/60; r.elapsed_s=1.F/60;
    r.variation=.7F; r.front_width=.055F; r.fragment_density=.55F; r.smoke_density=.22F;
    r.ember_density=.65F; r.wind_strength=100; r.gravity_strength=300;
    r.scorch_lifetime=1.4F; r.healing_duration=1.8F; return r;
}
struct FieldShape {
    std::size_t scorch = 0, movement = 0, overlap = 0, visible = 0, warm = 0;
    std::array<std::size_t, 64> movement_rows{}, visible_rows{};
    std::array<unsigned char, 96*64*4> rgba{};
    void sample(const std::array<unsigned char, 96*64*4> &pixels) {
        scorch = movement = overlap = visible = warm = 0;
        movement_rows.fill(0); visible_rows.fill(0);
        std::copy(pixels.begin(), pixels.end(), rgba.begin());
        for (std::size_t y = 0; y < 64; ++y) for (std::size_t x = 0; x < 96; ++x) {
            const auto i = (y * 96 + x) * 4;
            const bool s = pixels[i] != 0, m = pixels[i + 2] != 0, shown = pixels[i + 3] > 8;
            scorch += s; movement += m; overlap += s && m; movement_rows[y] += m;
            visible += shown; visible_rows[y] += shown;
            warm += shown && pixels[i] > 1.35 * pixels[i + 1] && pixels[i + 1] > 1.15 * pixels[i + 2];
        }
    }
    bool ragged_movement_edge() const {
        std::size_t min_width = 96, max_width = 0;
        for (auto width : movement_rows) if (width) {
            min_width = std::min(min_width, width); max_width = std::max(max_width, width);
        }
        return max_width > min_width;
    }
    bool ragged_visual_edge() const {
        std::size_t min_width = 96, max_width = 0;
        for (auto width : visible_rows) if (width) {
            min_width = std::min(min_width, width); max_width = std::max(max_width, width);
        }
        return max_width > min_width;
    }
    std::size_t visible_in_x(Box screen, double left, double right) const {
        const auto first = std::clamp(int(std::floor((left - screen.x) * 96 / screen.w)), 0, 96);
        const auto last = std::clamp(int(std::ceil((right - screen.x) * 96 / screen.w)), 0, 96);
        std::size_t count = 0;
        for (std::size_t y = 0; y < 64; ++y) for (int x = first; x < last; ++x)
            count += rgba[(y * 96 + std::size_t(x)) * 4 + 3] > 8;
        return count;
    }
    bool differs(const FieldShape &other) const {
        for (std::size_t i = 0; i < rgba.size(); ++i)
            if (std::abs(int(rgba[i]) - int(other.rgba[i])) > 8) return true;
        return false;
    }
};
unsigned char quant(float f) { return static_cast<unsigned char>(std::lround(std::clamp(f,0.F,1.F)*255)); }
}
int main(int argc, char **argv) try {
    const bool es30=argc==3 && std::string_view(argv[2])=="--require-es30";
    if (argc!=2 && !es30) return 2;
    gl_harness::CContext context(96,64); if (!context.valid()) return 77;
    GLint major=0,minor=0; glGetIntegerv(GL_MAJOR_VERSION,&major); glGetIntegerv(GL_MINOR_VERSION,&minor);
    if (es30 && (major!=3 || minor!=0)) return 77;
    auto package=s::load_package(argv[1]); require(bool(package), package ? "" : package.error());
    auto values=s::parameter_values(*package); require(bool(values),"parameter bank");
    s::Program program; std::string error;
    require(program.initialize_window(std::move(*package),*values,error,eglGetProcAddress),error);
    s::Instance guest, other;
    const bool initialized = guest.initialize_continuation(program, 0, 96, 64, error) &&
        other.initialize_continuation(program, 0, 96, 64, error);
    require(initialized, "consumer initialization: " + error);
    GLuint texture=0,fbo=0; glGenTextures(1,&texture); glBindTexture(GL_TEXTURE_2D,texture);
    glTexStorage2D(GL_TEXTURE_2D,1,GL_RGBA8,96,64);
    glGenFramebuffers(1,&fbo); glBindFramebuffer(GL_FRAMEBUFFER,fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,texture,0);
    require(glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE,"framebuffer");
    s::Target target{fbo,texture,96,64}; target.clear_before_render=true;
    CBurnGround native, other_native;
    FieldShape native_field, other_field;
    auto runner = [&](s::Instance &consumer, CBurnGround &reference, Box logical,
                      std::uint32_t scope, std::uint64_t seed, FieldShape &field_shape, bool visual = false) {
        require(reference.initialize_stream(seed), "native reference stream initialization");
        ScreenFacts screen{};
        screen.monitor = 1;
        screen.enabled = true;
        screen.screen = logical;
        screen.scale = 1;
        screen.workspace = scope;
        const HyprimateContinuationOutputV1 output{{logical.x, logical.y, logical.w, logical.h}, 1, scope, 0, seed};
        return [&, screen, output, visual, tick = std::uint64_t{0}, time = 0.0](
                   const std::vector<BurnGroundRecord> &batch, double dt,
                   std::span<const HyprimateContinuationNoticeV1> notices = {}) mutable {
        const auto &[x, y, w, h] = screen.screen;
        const auto scope = output.regular_scope;
        std::array<HyprimateContinuationDrawV1, 2> draws{};
        time+=dt; ++tick;
        screen.now=Clock::time_point{}+std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(time));
        reference.tick(screen);
        std::vector<s::ContinuationInput> inputs; inputs.reserve(batch.size());
        for (const auto &r: batch) {
            inputs.push_back({std::uint64_t(r.seed_lo), r.progress, scope, std::as_bytes(std::span(&r, 1))});
            BurnParams p; p.variation=r.variation; p.front_width=r.front_width; p.fragment_density=r.fragment_density;
            p.smoke_density=r.smoke_density; p.ember_density=r.ember_density; p.wind_direction=r.wind_direction;
            p.wind_strength=r.wind_strength; p.gravity_strength=r.gravity_strength;
            p.scorch_lifetime=r.scorch_lifetime; p.healing_duration=r.healing_duration;
            const auto b=[](const float *v) { return Box{v[0],v[1],v[2],v[3]}; };
            Step step{}; step.monitor=1; step.workspace=scope; step.screen=screen.screen; step.window=r.seed_lo;
            step.capture=b(r.capture); step.elapsed=r.elapsed_s; step.movement_enabled=true;
            step.dying=r.flags & HYPRIMATE_WINDOW_DYING;
            if (r.motion_flags & HYPRIMATE_WINDOW_MOTION_SAMPLE) {
                Motion m{}; m.from_capture=b(r.from_capture); m.capture=b(r.to_capture);
                m.translated=r.motion_flags & HYPRIMATE_WINDOW_TRANSLATED;
                m.resized=r.motion_flags & HYPRIMATE_WINDOW_RESIZED; m.sample_seconds=r.sample_s; step.motion=m;
            }
            reference.stamp({b(r.capture),r.progress,r.event==HYPRIMATE_CLOSE,r.seed_lo},p,step,r.event<HYPRIMATE_MOVE);
        }
        for (const auto &notice:notices)
            if (notice.kind==HYPRIMATE_CONTINUATION_INTERRUPTED)
                reference.release_routed(notice.event_seed,notice.producer_token);
        HyprimateContinuationScreenV1 frame{tick,time,dt,96,64,{0,0}};
        HyprimateContinuationFrameResultV1 result{};
        const bool updated = consumer.update_continuation(frame, output, inputs, target, result, draws, error, notices);
        require(updated, "update: " + error);
        require(visual ? result.draw_count <= 1 :
                result.draw_count == (reference.active(1) ? 2u : 0u),
            "draw count differs at tick " + std::to_string(tick));
        field_shape = {};
        if (result.draw_count) {
            require(consumer.render_continuation(0,target,error),"draw: "+error);
            std::array<unsigned char,96*64*4> actual{}, expected{};
            glBindFramebuffer(GL_FRAMEBUFFER,fbo); glReadPixels(0,0,96,64,GL_RGBA,GL_UNSIGNED_BYTE,actual.data());
            field_shape.sample(actual);
            if (!visual) {
            for (const auto &a:reference.areas()) if (a.workspace==scope)
                for (std::size_t i=0;i<a.cells.size();++i) {
                    const auto &c=a.cells[i];
                    if (c.damage()>0) { expected[i*4]=std::max(expected[i*4],quant(c.damage())); expected[i*4+1]=std::max(expected[i*4+1],quant(c.heat())); }
                    if (c.movement_damage()>0) { expected[i*4+2]=std::max(expected[i*4+2],quant(c.movement_damage())); expected[i*4+3]=std::max(expected[i*4+3],quant(c.movement_heat())); }
                }
            require(actual==expected,"field differs at tick "+std::to_string(tick));
            require(consumer.render_continuation(1,target,error),"metadata draw: "+error);
            glReadPixels(0,0,96,64,GL_RGBA,GL_UNSIGNED_BYTE,actual.data());
            const auto value=[&](std::size_t index) {
                std::uint32_t bits=0;
                for (unsigned j=0;j<4;++j) bits|=std::uint32_t(actual[index*4+j])<<(j*8);
                return std::bit_cast<float>(bits);
            };
            std::size_t openings=0, particles=0;
            for (const auto &area:reference.areas()) {
                if (area.workspace!=scope) continue;
                for (std::size_t i=0;i<area.opening_count && openings<32;++i) {
                    const auto &o=area.openings[i]; const auto start=1+openings*8;
                    require(std::abs(value(start)-float((o.front.capture.x-x)/w))<1e-6F &&
                        std::abs(value(start+4)-float(o.front.progress))<1e-6F &&
                        std::abs(value(start+5)-burn_phase(o.front.seed))<1e-6F,"opening order differs");
                    ++openings;
                }
                for (std::size_t i=0;i<area.particle_count && particles<384;++i) {
                    const auto &p=area.particles[i]; const double radius=p.size*1.1+2;
                    if (p.position.x+radius<x || p.position.y+radius<y ||
                        p.position.x-radius>x+w || p.position.y-radius>y+h) continue;
                    const auto start=1+32*8+particles*11;
                    const auto check_debris = [&](const char *component, float actual_value,
                            float expected_value, float tolerance) {
                        require(std::isfinite(actual_value) && std::abs(actual_value - expected_value) < tolerance,
                            std::string("ordered debris ") + component + " differs at tick " +
                            std::to_string(tick) + " particle " + std::to_string(particles) +
                            ": expected " + std::to_string(expected_value) + " got " + std::to_string(actual_value));
                    };
                    check_debris("x", value(start), float(p.position.x-x), .002F);
                    check_debris("y", value(start+1), float(p.position.y-y), .002F);
                    check_debris("size", value(start+2), float(p.size), .002F);
                    check_debris("kind", value(start+10), float(p.kind), 1e-6F);
                    ++particles;
                }
            }
            require(actual[0]==openings && (unsigned(actual[1])+(unsigned(actual[2])<<8))==particles,
                "opening or debris count differs");
            }
        }
        require(consumer.accept_continuation(tick),"candidate acceptance");
        return result.status;
    };
    };
    auto run = runner(guest, native, {0, 0, 960, 640}, 11, 1, native_field);
    auto destination = runner(other, other_native, {960, 0, 960, 640}, 21, 9001, other_field);
    const Box isolated_a{130, 130, 260, 190}, isolated_b{175, 155, 260, 190};
    s::Instance move_only_consumer, close_only_consumer, overlap_consumer;
    require(move_only_consumer.initialize_continuation(program, 0, 96, 64, error) &&
        close_only_consumer.initialize_continuation(program, 0, 96, 64, error) &&
        overlap_consumer.initialize_continuation(program, 0, 96, 64, error),
        "isolated visual consumer initialization: " + error);
    CBurnGround move_only_native, close_only_native, overlap_native;
    FieldShape move_only_field, close_only_field, overlap_field;
    auto move_only = runner(move_only_consumer, move_only_native, {0, 0, 960, 640}, 11, 3101, move_only_field);
    auto close_only = runner(close_only_consumer, close_only_native, {0, 0, 960, 640}, 11, 3102, close_only_field);
    auto overlap = runner(overlap_consumer, overlap_native, {0, 0, 960, 640}, 11, 3103, overlap_field);
    move_only({record(HYPRIMATE_MOVE, isolated_a, isolated_b, 1.F, 301)}, .016);
    require(move_only_field.movement > 0 && move_only_field.scorch == 0,
        "Move continuation did not remain isolated in the movement channel");
    require(move_only_field.ragged_movement_edge(), "Move continuation has a rectangular edge");
    close_only({record(HYPRIMATE_CLOSE, isolated_a, isolated_a, .6F, 302)}, .016);
    require(close_only_field.scorch > 0 && close_only_field.movement == 0,
        "Close continuation did not remain isolated in the scorch channel");
    const std::vector<BurnGroundRecord> simultaneous{
        record(HYPRIMATE_CLOSE, isolated_a, isolated_a, .6F, 303),
        record(HYPRIMATE_MOVE, isolated_a, isolated_b, 1.F, 304)};
    overlap(simultaneous, .016);
    require(overlap_field.scorch > 0 && overlap_field.movement > 0 && overlap_field.overlap > 0,
        "overlapping Close and Move records did not retain both visible channels");
    for (int i = 0; i < 200; ++i) overlap({}, .025);
    require(overlap_field.scorch == 0 && overlap_field.movement == 0 &&
        overlap({}, .025) == HYPRIMATE_CONTINUATION_COMPLETE,
        "overlapping ground channels did not cleanly heal");

    s::Instance move_visual_consumer, no_debris_consumer, close_visual_consumer, overlap_visual_consumer;
    require(move_visual_consumer.initialize_continuation(program, 1, 96, 64, error) &&
        no_debris_consumer.initialize_continuation(program, 1, 96, 64, error) &&
        close_visual_consumer.initialize_continuation(program, 1, 96, 64, error) &&
        overlap_visual_consumer.initialize_continuation(program, 1, 96, 64, error),
        "POST_WINDOWS visual consumer initialization: " + error);
    CBurnGround move_visual_native, no_debris_native, close_visual_native, overlap_visual_native;
    FieldShape move_visual_pixels, no_debris_pixels, close_visual_pixels, overlap_visual_pixels;
    auto move_visual = runner(move_visual_consumer, move_visual_native, {0, 0, 960, 640}, 11, 4101, move_visual_pixels, true);
    auto no_debris = runner(no_debris_consumer, no_debris_native, {0, 0, 960, 640}, 11, 4101, no_debris_pixels, true);
    auto close_visual = runner(close_visual_consumer, close_visual_native, {0, 0, 960, 640}, 11, 4101, close_visual_pixels, true);
    auto overlap_visual = runner(overlap_visual_consumer, overlap_visual_native, {0, 0, 960, 640}, 11, 4101, overlap_visual_pixels, true);
    const Box visual_screen{0, 0, 960, 640}, visual_close{100, 130, 400, 250};
    const Box visual_from{400, 180, 320, 220}, visual_to{650, 200, 320, 220};
    auto move_record = record(HYPRIMATE_MOVE, visual_from, visual_to, 1.F, 401);
    move_visual({move_record}, .016);
    require(move_visual_pixels.visible > 0 && move_visual_pixels.ragged_visual_edge(),
        "POST_WINDOWS Move trail is invisible or has a rectangular edge");
    auto quiet_move_record = move_record;
    quiet_move_record.fragment_density = quiet_move_record.smoke_density = quiet_move_record.ember_density = 0;
    no_debris({quiet_move_record}, .016);
    const auto particle_count = [](const CBurnGround &ground) {
        std::size_t count = 0;
        for (const auto &area : ground.areas()) count += area.particle_count;
        return count;
    };
    require(particle_count(move_visual_native) > particle_count(no_debris_native) &&
        move_visual_pixels.differs(no_debris_pixels),
        "POST_WINDOWS rendering omitted movement debris instances");
    require(no_debris_pixels.warm > 0, "movement heat was not visible in the source-free visual output");
    auto close_record = record(HYPRIMATE_CLOSE, visual_close, visual_close, .9F, 402);
    close_visual({close_record}, .016);
    require(close_visual_pixels.visible > 0, "POST_WINDOWS Close rendered no visible pixels: " +
        std::to_string(close_visual_pixels.visible));
    require(close_visual_pixels.ragged_visual_edge(), "POST_WINDOWS Close edge profile is rectangular across " +
        std::to_string(close_visual_pixels.visible) + " visible pixels");
    const std::vector<BurnGroundRecord> visual_overlap{close_record, move_record};
    overlap_visual(visual_overlap, .016);
    const auto close_only_exclusive = close_visual_pixels.visible_in_x(visual_screen, 150, 350);
    const auto close_overlap_exclusive = overlap_visual_pixels.visible_in_x(visual_screen, 150, 350);
    require(close_only_exclusive > 0 && close_overlap_exclusive > 0,
        "Close contribution missing from its exclusive region: close=" + std::to_string(close_only_exclusive) +
        " overlap=" + std::to_string(close_overlap_exclusive));
    const auto move_only_exclusive = move_visual_pixels.visible_in_x(visual_screen, 550, 640);
    const auto move_overlap_exclusive = overlap_visual_pixels.visible_in_x(visual_screen, 550, 640);
    require(move_only_exclusive > 0 && move_overlap_exclusive > 0,
        "Move contribution missing from its exclusive region: move=" + std::to_string(move_only_exclusive) +
        " overlap=" + std::to_string(move_overlap_exclusive));
    require(overlap_visual_pixels.visible > 0, "POST_WINDOWS overlap rendered no visible pixels");
    require(overlap_visual_pixels.differs(move_visual_pixels), "POST_WINDOWS overlap did not add Close to the identical Move output");
    require(overlap_visual_pixels.differs(close_visual_pixels), "POST_WINDOWS overlap did not add Move to Close output");
    for (int i = 0; i < 200; ++i) overlap_visual({}, .025);
    require(overlap_visual({}, .025) == HYPRIMATE_CONTINUATION_COMPLETE && overlap_visual_pixels.visible == 0,
        "POST_WINDOWS visual continuation did not clean up after healing");
    // The same approved world geometry reaches both independent output Stores.
    // Their references see only the approved route and use independent RNG streams.
    const Box cross_a{795, 80, 250, 240}, cross_b{905, 104, 260, 225}, cross_c{985, 183, 220, 282};
    const auto cross_step = [&](const BurnGroundRecord &value) {
        run({value}, .016);
        destination({value}, .016);
    };
    cross_step(record(HYPRIMATE_OPEN, cross_a, cross_a, .35F, 71));
    cross_step(record(HYPRIMATE_CLOSE, cross_a, cross_a, .6F, 71));
    cross_step(record(HYPRIMATE_MOVE, cross_a, cross_b, 1, 72));
    cross_step(record(HYPRIMATE_RESIZE, cross_b, cross_c, 1, 72));
    require(native.active(1) && other_native.active(1), "diagonal sweep did not affect both output partitions");
    require(native_field.scorch > 0 && native_field.movement > 0 && native_field.overlap > 0,
        "ground replay did not preserve independent, overlapping scorch and movement channels");
    require(native_field.ragged_movement_edge(), "movement damage edge collapsed to a rectangular footprint");
    require(destination({}, .02) == HYPRIMATE_CONTINUATION_RUNNING, "destination clock advances independently");
    const Box a{100,100,250,190}, b{160,145,250,190}, c{200,145,180,240};
    run({record(HYPRIMATE_OPEN,a,a,.4F,1)},.016);
    run({record(HYPRIMATE_OPEN,a,a,1.F,1),record(HYPRIMATE_CLOSE,a,a,.55F,2)},.016);
    run({record(HYPRIMATE_MOVE,a,b,1,3)},.016);
    run({record(HYPRIMATE_RESIZE,b,c,1,3)},.016);
    const HyprimateContinuationNoticeV1 interrupted{3,1,3,11,HYPRIMATE_CONTINUATION_INTERRUPTED,1,0};
    run({},.016,std::span(&interrupted,1));
    for (int i=0;i<40;++i) run({record(HYPRIMATE_MOVE,{double(i*10),80,200,200},{double(i*10+10),90,200,200},1,10+i)},.016);
    for (int i=0;i<200;++i) run({},.025);
    require(run({},.025)==HYPRIMATE_CONTINUATION_COMPLETE,"terminal healing");
    require(native_field.scorch == 0 && native_field.movement == 0 && native_field.overlap == 0,
        "healed continuation retained visible scorch or movement field data");
    glDeleteFramebuffers(1,&fbo); glDeleteTextures(1,&texture);
    std::puts("Burn ground replay: separate channels, rendered POST_WINDOWS edges and debris, overlap cleanup, and cross-output sweep passed");
    return 0;
} catch (const std::exception &e) { std::fprintf(stderr,"Burn ground replay: %s\n",e.what()); return 1; }
