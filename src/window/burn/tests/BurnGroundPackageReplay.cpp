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
    auto runner = [&](s::Instance &consumer, CBurnGround &reference, Box logical,
                      std::uint32_t scope, std::uint64_t seed) {
        require(reference.initialize_stream(seed), "native reference stream initialization");
        ScreenFacts screen{};
        screen.monitor = 1;
        screen.enabled = true;
        screen.screen = logical;
        screen.scale = 1;
        screen.workspace = scope;
        const HyprimateContinuationOutputV1 output{{logical.x, logical.y, logical.w, logical.h}, 1, scope, 0, seed};
        return [&, screen, output, tick = std::uint64_t{0}, time = 0.0](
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
        require(result.draw_count == (reference.active(1) ? 2u : 0u),
            "draw count differs at tick " + std::to_string(tick));
        if (result.draw_count) {
            require(consumer.render_continuation(0,target,error),"draw: "+error);
            std::array<unsigned char,96*64*4> actual{}, expected{};
            glBindFramebuffer(GL_FRAMEBUFFER,fbo); glReadPixels(0,0,96,64,GL_RGBA,GL_UNSIGNED_BYTE,actual.data());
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
                    require(std::abs(value(start)-float(p.position.x-x))<.002F &&
                        std::abs(value(start+1)-float(p.position.y-y))<.002F &&
                        std::abs(value(start+2)-float(p.size))<.002F &&
                        std::abs(value(start+10)-float(p.kind))<1e-6F,"ordered debris differs");
                    ++particles;
                }
            }
            require(actual[0]==openings && (unsigned(actual[1])+(unsigned(actual[2])<<8))==particles,
                "opening or debris count differs");
        }
        require(consumer.accept_continuation(tick),"candidate acceptance");
        return result.status;
    };
    };
    auto run = runner(guest, native, {0, 0, 960, 640}, 11, 1);
    auto destination = runner(other, other_native, {960, 0, 960, 640}, 21, 9001);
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
    glDeleteFramebuffers(1,&fbo); glDeleteTextures(1,&texture);
    std::puts("Burn ground replay: cross-output sweep, ordered debris, and terminal healing passed");
    return 0;
} catch (const std::exception &e) { std::fprintf(stderr,"Burn ground replay: %s\n",e.what()); return 1; }
