#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include "GlHarness.hpp"
#include "shader/GlesRuntime.hpp"
#include "window/burn/BurnMaterial.hpp"
#include "window/burn/BurnShaders.hpp"

namespace s = hyprimate::shader;
using hyprimate::Box;
namespace {
constexpr unsigned WIDTH = 96, HEIGHT = 64, CANVAS_W = 384, CANVAS_H = 256;
constexpr Box CAPTURE{200, 180, WIDTH, HEIGHT};
constexpr std::uint64_t SEED = 0x879a43d6f219b012ULL;
constexpr double DT = 1.0 / 64.0, DURATION = 1.5;
void require(bool ok, const std::string &message) { if (!ok) throw std::runtime_error(message); }
void put(double (&v)[4], Box b) { v[0]=b.x; v[1]=b.y; v[2]=b.w; v[3]=b.h; }
HyprimateWindowObservationV1 observation(std::uint64_t tick) {
    HyprimateWindowObservationV1 o{};
    o.tick=tick; o.acquisition_seed=SEED+1; o.event_seed=SEED; o.event=HYPRIMATE_OPEN;
    o.previous_event=HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT; o.phase=HYPRIMATE_WINDOW_OBSERVE;
    o.flags=HYPRIMATE_WINDOW_OPEN_ENABLED | HYPRIMATE_WINDOW_WORKSPACE_VISIBLE;
    if (tick==1) o.flags |= HYPRIMATE_WINDOW_EVENT_ENTRY;
    o.delta_s=DT; o.event_elapsed_s=tick*DT; o.requested_duration_s=DURATION; o.scale=1;
    put(o.body,CAPTURE); put(o.capture,CAPTURE); put(o.goal_body,CAPTURE); put(o.rest_capture,CAPTURE);
    put(o.screen,{0,0,1280,960}); put(o.work_area,{0,0,1280,960});
    return o;
}
GLuint texture(unsigned w, unsigned h, const void *data = nullptr) {
    GLuint result=0; glGenTextures(1,&result); glBindTexture(GL_TEXTURE_2D,result);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,w,h,0,GL_RGBA,GL_UNSIGNED_BYTE,data); return result;
}
GLuint framebuffer(GLuint color) {
    GLuint f=0; glGenFramebuffers(1,&f); glBindFramebuffer(GL_FRAMEBUFFER,f);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,color,0);
    require(glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE,"framebuffer incomplete"); return f;
}
std::vector<unsigned char> pixels(GLuint f) {
    std::vector<unsigned char> data(CANVAS_W*CANVAS_H*4);
    glBindFramebuffer(GL_FRAMEBUFFER,f); glReadPixels(0,0,CANVAS_W,CANVAS_H,GL_RGBA,GL_UNSIGNED_BYTE,data.data());
    return data;
}
void compare(const std::vector<unsigned char> &a, const std::vector<unsigned char> &b, unsigned tick) {
    std::size_t bad=0, covered=0;
    for (std::size_t p=0; p<a.size(); p+=4) {
        covered += a[p+3]!=0 || b[p+3]!=0;
        bool differs=false;
        for (unsigned c=0;c<4;++c) differs |= std::abs(int(a[p+c])-int(b[p+c]))>3;
        bad += differs;
    }
    require(bad <= std::max<std::size_t>(4,covered/500),
        "RGBA mismatch at tick " + std::to_string(tick) + ": " + std::to_string(bad));
}
}
int main(int argc, char **argv) try {
    const bool es30=argc==3 && std::string_view(argv[2])=="--require-es30";
    if (argc!=2 && !es30) { std::fprintf(stderr,"usage: %s effect.json [--require-es30]\n",argv[0]); return 2; }
    gl_harness::CContext context(CANVAS_W,CANVAS_H);
    if (!context.valid()) return 77;
    GLint major=0,minor=0; glGetIntegerv(GL_MAJOR_VERSION,&major); glGetIntegerv(GL_MINOR_VERSION,&minor);
    if (es30 && (major!=3 || minor!=0)) return 77;
    auto loaded=s::load_package(argv[1]); require(bool(loaded),loaded ? "" : loaded.error());
    require(loaded->supports(s::Event::Open) && loaded->supports(s::Event::Close) &&
        loaded->supports(s::Event::Move) && loaded->supports(s::Event::Resize),"Burn events missing");
    require(loaded->window_lifecycle && loaded->window_lifecycle->settle_open_fade,
        "opening fade settlement missing");
    auto defaults=s::parameter_values(*loaded); require(bool(defaults),defaults ? "" : defaults.error());
    s::Program program; std::string error;
    require(program.initialize_window(std::move(*loaded),*defaults,error,eglGetProcAddress),error);
    std::vector<unsigned char> image(WIDTH*HEIGHT*4);
    for (unsigned y=0;y<HEIGHT;++y) for (unsigned x=0;x<WIDTH;++x) {
        const unsigned i=(y*WIDTH+x)*4, alpha=48+(x*7+y*11)%208;
        image[i]=static_cast<unsigned char>((25+2*x)*alpha/255);
        image[i+1]=static_cast<unsigned char>((20+3*y)*alpha/255);
        image[i+2]=static_cast<unsigned char>((35+x+y)*alpha/255);
        image[i+3]=static_cast<unsigned char>(alpha);
    }
    const GLuint src=texture(WIDTH,HEIGHT,image.data()), pkg=texture(CANVAS_W,CANVAS_H), ref=texture(CANVAS_W,CANVAS_H);
    const GLuint pkg_fbo=framebuffer(pkg), ref_fbo=framebuffer(ref);
    const GLuint native_program=gl_harness::build_program(burn_shader::vertex(),burn_shader::fragment());
    require(native_program!=0,"native shader compile failed");
    CBurnMaterial material; require(material.initialize(native_program),"native material initialization failed");
    const SBurnTarget placement{.canvas={CANVAS_W,CANVAS_H},.origin={0,0},
        .source={144,96,WIDTH,HEIGHT},.texture_origin={144,96},.texture_size={WIDTH,HEIGHT},
        .alpha=1,.output_top_first=true};
    const s::Source source{src,WIDTH,HEIGHT};
    s::Source isolated=source;
    isolated.snapshot_sampling=s::IsolatedSnapshotSampling{
        {static_cast<GLint>(WIDTH+8),static_cast<GLint>(HEIGHT+8)}, {4,4},
        {4,4,static_cast<float>(WIDTH),static_cast<float>(HEIGHT)}};
    s::Target target{pkg_fbo,pkg,CANVAS_W,CANVAS_H}; target.domain={-1.5F,-1.5F,4,4};
    target.clear_before_render=true;
    target.window_scratch=s::WindowScratch{CANVAS_W,CANVAS_H,CANVAS_W*CANVAS_H*4};
    s::Instance instance; require(instance.initialize(program,WIDTH,HEIGHT,error),error);
    instance.profile_wasm(true);
    hyprimate::BurnParams params; params.duration=DURATION;
    params.curl=static_cast<float>(.8); params.ember_density=static_cast<float>(.65);
    params.fragment_density=static_cast<float>(.55); params.variation=static_cast<float>(.7);
    hyprimate::BurnSimulation native; native.open(CAPTURE,params,SEED);
    unsigned compared=0, complete=0; bool particles=false;
    for (unsigned tick=1;tick<300;++tick) {
        auto wire=observation(tick); native.advance(DT,CAPTURE);
        HyprimateWindowStepResultV1 step{};
        require(instance.observe_window(wire,*defaults,step,error),"observe: "+error);
        require(step.status==(native.active()?HYPRIMATE_WINDOW_DRAW:HYPRIMATE_WINDOW_COMPLETE),"handoff tick differs");
        require(step.action==(tick==1?HYPRIMATE_WINDOW_DRIVE:HYPRIMATE_WINDOW_ACTION_NONE),"body action differs");
        if (!native.active()) { complete=tick; break; }
        wire.phase=HYPRIMATE_WINDOW_PROJECT; wire.delta_s=0;
        s::Frame frame{.tick=tick,.seed=SEED,.event=s::Event::Open,.elapsed=float(tick*DT),
            .duration=float(DURATION),.width=WIDTH,.height=HEIGHT,.scale=1};
        require(instance.project_window(wire,frame,error),"project: "+error);
        auto *pose=instance.window_pose(s::WindowPoseSelection::Staged); require(pose && pose->tick==tick,"staged pose");
        auto bounds=native.bounds(); bounds.x-=CAPTURE.x; bounds.y-=CAPTURE.y;
        const std::array expected{bounds.x,bounds.y,bounds.w,bounds.h};
        for (unsigned i=0;i<4;++i) require(std::abs(pose->pose.bounds[i]-expected[i])<.002,"native bounds differ");
        if (tick==1) require(!instance.render_window(source,target,s::WindowDrawMode::Replay,tick,error),"uncommitted replay admitted");
        require(instance.render_window(source,target,s::WindowDrawMode::Owner,tick,error),"render: "+error);
        const auto gpu=instance.statistics().upload_bytes;
        const auto calls=instance.wasm_statistics().host_calls;
        auto actual=pixels(pkg_fbo);
        require(material.draw(native,placement,src,ref_fbo),"native material draw");
        auto reference=pixels(ref_fbo); compare(reference,actual,tick); ++compared;
        particles |= !native.particles().empty();
        require(instance.render_window(source,target,s::WindowDrawMode::Replay,tick,error),"committed replay: "+error);
        require(instance.statistics().upload_bytes==gpu && instance.wasm_statistics().host_calls==calls,
            "replay mutated guest or uploaded data");
        compare(actual,pixels(pkg_fbo),tick);
        require(!instance.render_window(source,target,s::WindowDrawMode::Replay,tick+1,error),"wrong-tick replay admitted");
    }
    require(compared>96 && particles && complete>96,"opening or debris handoff not exercised");
    require(native.front().progress==1 && native.particles().empty(),"native handoff is not settled");
    require(material.draw(native,placement,src,ref_fbo),"native settled draw");
    const auto settled=pixels(ref_fbo);
    for (unsigned y=0;y<HEIGHT;++y) for (unsigned x=0;x<WIDTH;++x)
        for (unsigned c=0;c<4;++c)
            require(std::abs(int(settled[((y+96)*CANVAS_W+x+144)*4+c])-int(image[(y*WIDTH+x)*4+c]))<=1,
                "settled material is not the exact source handoff");
    s::Instance unsupported; require(unsupported.initialize(program,WIDTH,HEIGHT,error),error);
    auto invalid=observation(1); invalid.scale=1.25;
    HyprimateWindowStepResultV1 rejected{};
    require(!unsupported.observe_window(invalid,*defaults,rejected,error),"fractional scale was accepted");
    const auto parameter_index=[&](std::string_view name) {
        const auto &parameters=program.package().parameters;
        const auto it=std::find_if(parameters.begin(),parameters.end(),
            [&](const auto &p) { return p.name==name; });
        require(it!=parameters.end(),"missing parameter: "+std::string(name));
        return static_cast<std::size_t>(it-parameters.begin());
    };
    const auto consume_index=parameter_index("consume");
    const auto direction_index=parameter_index("debris_direction");
    unsigned close_compared=0;
    for (unsigned mode=0;mode<2;++mode) for (unsigned direction=0;direction<4;++direction) {
        auto values=*defaults;
        values[consume_index].integer=static_cast<int>(mode);
        values[direction_index].integer=static_cast<int>(direction);
        auto close_params=params;
        close_params.consume=mode!=0;
        close_params.direction=static_cast<hyprimate::BurnDirection>(direction);
        hyprimate::BurnSimulation expected;
        expected.close(CAPTURE,close_params,SEED);
        s::Instance closing; require(closing.initialize(program,WIDTH,HEIGHT,error),error);
        bool saw_fragments=false;
        unsigned terminal=0;
        for (unsigned tick=1;tick<700;++tick) {
            auto wire=observation(tick);
            wire.event=HYPRIMATE_CLOSE;
            wire.flags|=HYPRIMATE_WINDOW_DYING;
            expected.advance(DT,CAPTURE);
            HyprimateWindowStepResultV1 step{};
            require(closing.observe_window(wire,values,step,error),"close observe: "+error);
            require(step.status==(expected.active()?HYPRIMATE_WINDOW_DRAW:HYPRIMATE_WINDOW_COMPLETE),
                "close completion differs");
            require(step.action==HYPRIMATE_WINDOW_ACTION_NONE,"close drove body");
            if (!expected.active()) { terminal=tick; break; }
            wire.phase=HYPRIMATE_WINDOW_PROJECT; wire.delta_s=0;
            s::Frame frame{.tick=tick,.seed=SEED,.event=s::Event::Close,.elapsed=float(tick*DT),
                .duration=float(DURATION),.width=WIDTH,.height=HEIGHT,.scale=1};
            require(closing.project_window(wire,frame,error),"close project: "+error);
            const auto *pose=closing.window_pose(s::WindowPoseSelection::Staged);
            require(pose && pose->tick==tick,"close staged pose");
            auto b=expected.bounds();
            const double right=std::min(b.x+b.w,1280.0), bottom=std::min(b.y+b.h,960.0);
            b.x=std::max(b.x,0.0); b.y=std::max(b.y,0.0);
            b.w=std::max(0.0,right-b.x); b.h=std::max(0.0,bottom-b.y);
            const std::array bounds{b.x-CAPTURE.x,b.y-CAPTURE.y,b.w,b.h};
            for (unsigned i=0;i<4;++i)
                require(std::abs(pose->pose.bounds[i]-bounds[i])<.002,"close native bounds differ");
            require(closing.render_window(source,target,s::WindowDrawMode::Owner,tick,error),"close render: "+error);
            const auto actual=pixels(pkg_fbo);
            require(material.draw(expected,placement,src,ref_fbo),"native close draw");
            compare(pixels(ref_fbo),actual,tick);
            ++close_compared;
            saw_fragments |= !expected.fragments().empty();
            require(expected.front().progress>=0 && expected.front().progress<=1,"invalid native close front");
            const auto uploads=closing.statistics().upload_bytes, calls=closing.wasm_statistics().host_calls;
            require(closing.render_window(source,target,s::WindowDrawMode::Replay,tick,error),"close replay: "+error);
            require(closing.statistics().upload_bytes==uploads && closing.wasm_statistics().host_calls==calls,
                "close replay mutated guest or uploaded");
            compare(actual,pixels(pkg_fbo),tick);
            if (tick==48) {
                require(closing.render_window(isolated,target,s::WindowDrawMode::Replay,tick,error),
                    "isolated crop replay: "+error);
                compare(actual,pixels(pkg_fbo),tick);
            }
        }
        const auto case_name=" mode="+std::to_string(mode)+" direction="+std::to_string(direction);
        require(terminal>=96,"close did not complete at native terminal"+case_name);
        // This 96x64 crop cannot accrue even one fragment emission credit at
        // default density, including curl's lower 6000-pixel divisor.
        require(!saw_fragments,"small native close unexpectedly emitted fragments"+case_name);
        require(expected.front().progress==0 && expected.fragments().empty() && expected.particles().empty(),
            "close completed with visible model");
        require(material.draw(expected,placement,src,ref_fbo),"native close terminal draw");
        const auto terminal_pixels=pixels(ref_fbo);
        require(std::all_of(terminal_pixels.begin(),terminal_pixels.end(),[](unsigned char c) { return c==0; }),
            "close terminal is not transparent");
    }
    // Default density on the small crop is intentionally too low to emit a
    // flake. Exercise the same material with a larger crop and the supported
    // maximum densities, retaining separate coverage for every close direction.
    {
        constexpr unsigned W=384,H=256,CW=768,CH=512;
        constexpr Box capture{200,180,W,H};
        std::vector<unsigned char> large_image(W*H*4);
        for (unsigned y=0;y<H;++y) for (unsigned x=0;x<W;++x)
            std::copy_n(image.data()+((y%HEIGHT)*WIDTH+x%WIDTH)*4,4,
                large_image.data()+(y*W+x)*4);
        const GLuint large_src=texture(W,H,large_image.data());
        const GLuint large_pkg=texture(CW,CH), large_ref=texture(CW,CH);
        const GLuint large_pkg_fbo=framebuffer(large_pkg), large_ref_fbo=framebuffer(large_ref);
        const s::Source large_source{large_src,W,H};
        s::Target large_target{large_pkg_fbo,large_pkg,CW,CH};
        large_target.domain={-.5F,-.5F,2,2};
        large_target.clear_before_render=true;
        large_target.window_scratch=s::WindowScratch{CW,CH,CW*CH*4};
        const SBurnTarget large_placement{.canvas={CW,CH},.origin={0,0},
            .source={W/2,H/2,W,H},.texture_origin={W/2,H/2},.texture_size={W,H},
            .alpha=1,.output_top_first=true};
        const auto read_large=[&](GLuint fbo) {
            std::vector<unsigned char> out(CW*CH*4);
            glBindFramebuffer(GL_FRAMEBUFFER,fbo);
            glReadPixels(0,0,CW,CH,GL_RGBA,GL_UNSIGNED_BYTE,out.data());
            return out;
        };
        for (unsigned mode=0;mode<2;++mode) for (unsigned direction=0;direction<4;++direction) {
            auto values=*defaults;
            values[consume_index].integer=static_cast<int>(mode);
            values[direction_index].integer=static_cast<int>(direction);
            values[parameter_index("ember_density")].numbers[0]=2;
            values[parameter_index("fragment_density")].numbers[0]=2;
            auto close_params=params;
            close_params.consume=mode!=0;
            close_params.direction=static_cast<hyprimate::BurnDirection>(direction);
            close_params.ember_density=2; close_params.fragment_density=2;
            hyprimate::BurnSimulation expected; expected.close(capture,close_params,SEED);
            s::Instance closing; require(closing.initialize(program,W,H,error),error);
            bool compared_aged=false, compared_child=false, compared_tail=false, terminal=false;
            for (unsigned tick=1;tick<700;++tick) {
                auto wire=observation(tick); wire.event=HYPRIMATE_CLOSE;
                wire.flags|=HYPRIMATE_WINDOW_DYING;
                put(wire.body,capture); put(wire.capture,capture);
                put(wire.goal_body,capture); put(wire.rest_capture,capture);
                expected.advance(DT,capture);
                HyprimateWindowStepResultV1 step{};
                require(closing.observe_window(wire,values,step,error),"large close observe: "+error);
                require(step.status==(expected.active()?HYPRIMATE_WINDOW_DRAW:HYPRIMATE_WINDOW_COMPLETE),
                    "large close completion differs");
                if (!expected.active()) { terminal=true; break; }
                const bool aged=std::any_of(expected.fragments().begin(),expected.fragments().end(),
                    [](const auto &f) { return f.age>=.12; });
                const bool child=std::any_of(expected.fragments().begin(),expected.fragments().end(),
                    [](const auto &f) { return f.layer!=0; });
                const bool tail=expected.front().progress==0;
                if ((!aged || compared_aged) && (!child || compared_child) && (!tail || compared_tail)) continue;
                wire.phase=HYPRIMATE_WINDOW_PROJECT; wire.delta_s=0;
                s::Frame frame{.tick=tick,.seed=SEED,.event=s::Event::Close,.elapsed=float(tick*DT),
                    .duration=float(DURATION),.width=W,.height=H,.scale=1};
                require(closing.project_window(wire,frame,error),"large close project: "+error);
                require(closing.render_window(large_source,large_target,s::WindowDrawMode::Owner,tick,error),
                    "large close render: "+error);
                require(material.draw(expected,large_placement,large_src,large_ref_fbo),"large native close draw");
                compare(read_large(large_ref_fbo),read_large(large_pkg_fbo),tick);
                compared_aged |= aged; compared_child |= child; compared_tail |= tail;
            }
            const auto case_name=" mode="+std::to_string(mode)+" direction="+std::to_string(direction);
            require(terminal,"large close did not terminate"+case_name);
            require(compared_aged,"no aged fragment was compared"+case_name);
            require(mode!=0 || compared_child,"no subdivided curl fragment was compared"+case_name);
            require(compared_tail,"no post-sheet debris was compared"+case_name);
        }
        glDeleteFramebuffers(1,&large_pkg_fbo); glDeleteFramebuffers(1,&large_ref_fbo);
        glDeleteTextures(1,&large_src); glDeleteTextures(1,&large_pkg); glDeleteTextures(1,&large_ref);
    }
    // A retained close must preserve the actual presented Open solver, including
    // its seed and particles, not just restart an apparently similar front.
    {
        s::Instance retained; require(retained.initialize(program,WIDTH,HEIGHT,error),error);
        hyprimate::BurnSimulation expected; expected.open(CAPTURE,params,SEED);
        for (unsigned tick=1;tick<=24;++tick) {
            auto wire=observation(tick); expected.advance(DT,CAPTURE);
            HyprimateWindowStepResultV1 step{};
            require(retained.observe_window(wire,*defaults,step,error),"retained open observe: "+error);
            wire.phase=HYPRIMATE_WINDOW_PROJECT; wire.delta_s=0;
            s::Frame frame{.tick=tick,.seed=SEED,.event=s::Event::Open,.elapsed=float(tick*DT),
                .duration=float(DURATION),.width=WIDTH,.height=HEIGHT,.scale=1};
            require(retained.project_window(wire,frame,error),"retained open project: "+error);
            require(retained.render_window(source,target,s::WindowDrawMode::Owner,tick,error),"retained open render: "+error);
        }
        expected.close(CAPTURE,params,SEED+19);
        for (unsigned tick=25;tick<700;++tick) {
            auto wire=observation(tick); wire.event=HYPRIMATE_CLOSE;
            wire.event_seed=SEED+19; wire.previous_event=HYPRIMATE_OPEN;
            wire.flags|=HYPRIMATE_WINDOW_DYING;
            if (tick==25) wire.flags|=HYPRIMATE_WINDOW_EVENT_ENTRY|HYPRIMATE_WINDOW_RETAINED_EVENT_ENTRY;
            expected.advance(DT,CAPTURE);
            HyprimateWindowStepResultV1 step{};
            require(retained.observe_window(wire,*defaults,step,error),"retained close observe: "+error);
            require(step.status==(expected.active()?HYPRIMATE_WINDOW_DRAW:HYPRIMATE_WINDOW_COMPLETE),
                "retained close completion differs");
            if (!expected.active()) break;
            wire.phase=HYPRIMATE_WINDOW_PROJECT; wire.delta_s=0;
            s::Frame frame{.tick=tick,.seed=SEED+19,.event=s::Event::Close,.elapsed=float((tick-24)*DT),
                .duration=float(DURATION),.width=WIDTH,.height=HEIGHT,.scale=1};
            require(retained.project_window(wire,frame,error),"retained close project: "+error);
            require(retained.render_window(source,target,s::WindowDrawMode::Owner,tick,error),"retained close render: "+error);
            require(material.draw(expected,placement,src,ref_fbo),"native retained draw");
            compare(pixels(ref_fbo),pixels(pkg_fbo),tick);
        }
        require(!expected.active() && expected.front().progress==0,"retained close did not terminate");
    }
    {
        s::Instance uncommitted; require(uncommitted.initialize(program,WIDTH,HEIGHT,error),error);
        auto wire=observation(1);
        HyprimateWindowStepResultV1 step{};
        require(uncommitted.observe_window(wire,*defaults,step,error),"uncommitted open observe: "+error);
        wire=observation(2); wire.event=HYPRIMATE_CLOSE; wire.previous_event=HYPRIMATE_OPEN;
        wire.flags|=HYPRIMATE_WINDOW_EVENT_ENTRY|HYPRIMATE_WINDOW_RETAINED_EVENT_ENTRY|HYPRIMATE_WINDOW_DYING;
        require(!uncommitted.observe_window(wire,*defaults,step,error),"uncommitted retained close accepted");
    }
    {
        s::Instance zero; require(zero.initialize(program,WIDTH,HEIGHT,error),error);
        auto wire=observation(1); wire.delta_s=0; wire.event_elapsed_s=0;
        HyprimateWindowStepResultV1 step{};
        require(zero.observe_window(wire,*defaults,step,error),"zero open observe: "+error);
        wire.phase=HYPRIMATE_WINDOW_PROJECT;
        s::Frame frame{.tick=1,.seed=SEED,.event=s::Event::Open,.duration=float(DURATION),
            .width=WIDTH,.height=HEIGHT,.scale=1};
        require(step.status==HYPRIMATE_WINDOW_DRAW,"zero open did not retain ownership");
        const bool projected=zero.project_window(wire,frame,error);
        require(projected,"zero open project: "+error);
        const bool rendered=zero.render_window(source,target,s::WindowDrawMode::Owner,1,error);
        require(rendered,"zero open render: "+error);
        const auto zero_pixels=pixels(pkg_fbo);
        require(std::all_of(zero_pixels.begin(),zero_pixels.end(),[](unsigned char c) { return c==0; }),
            "zero open did not render transparently");
        wire=observation(2); wire.event=HYPRIMATE_CLOSE; wire.previous_event=HYPRIMATE_OPEN;
        wire.flags|=HYPRIMATE_WINDOW_EVENT_ENTRY|HYPRIMATE_WINDOW_RETAINED_EVENT_ENTRY|HYPRIMATE_WINDOW_DYING;
        require(!zero.observe_window(wire,*defaults,step,error),"zero-history retained close accepted");
    }
    {
        s::Instance changed; require(changed.initialize(program,WIDTH,HEIGHT,error),error);
        auto wire=observation(1); wire.event=HYPRIMATE_CLOSE; wire.flags|=HYPRIMATE_WINDOW_DYING;
        HyprimateWindowStepResultV1 step{};
        require(changed.observe_window(wire,*defaults,step,error),"fixed close observe: "+error);
        wire=observation(2); wire.event=HYPRIMATE_CLOSE; wire.flags|=HYPRIMATE_WINDOW_DYING;
        wire.capture[0]+=1;
        require(!changed.observe_window(wire,*defaults,step,error),"recentered close accepted");
    }
    {
        s::Instance fractional; require(fractional.initialize(program,WIDTH,HEIGHT,error),error);
        auto wire=observation(1); wire.event=HYPRIMATE_CLOSE; wire.flags|=HYPRIMATE_WINDOW_DYING;
        wire.scale=1.25;
        HyprimateWindowStepResultV1 step{};
        require(!fractional.observe_window(wire,*defaults,step,error),"fractional close accepted");
    }
    {
        const GLuint color=texture(1,1), fbo=framebuffer(color);
        s::Target offscreen{fbo,color,1,1};
        offscreen.domain={float((1000-CAPTURE.x)/WIDTH),float((1000-CAPTURE.y)/HEIGHT),
            1.F/WIDTH,1.F/HEIGHT};
        offscreen.clear_before_render=true;
        offscreen.window_scratch=s::WindowScratch{1,1,4};
        s::Instance closing; require(closing.initialize(program,WIDTH,HEIGHT,error),error);
        hyprimate::BurnSimulation expected; expected.close(CAPTURE,params,SEED);
        bool projected=false, terminal=false;
        for (unsigned tick=1;tick<700;++tick) {
            auto wire=observation(tick); wire.event=HYPRIMATE_CLOSE;
            wire.flags|=HYPRIMATE_WINDOW_DYING;
            put(wire.screen,{1000,1000,1280,960}); put(wire.work_area,{1000,1000,1280,960});
            expected.advance(DT,CAPTURE);
            HyprimateWindowStepResultV1 step{};
            require(closing.observe_window(wire,*defaults,step,error),"offscreen observe: "+error);
            require(step.status==(expected.active()?HYPRIMATE_WINDOW_DRAW:HYPRIMATE_WINDOW_COMPLETE),
                "offscreen terminal differs");
            if (!expected.active()) { terminal=true; break; }
            if (tick!=1) continue;
            wire.phase=HYPRIMATE_WINDOW_PROJECT; wire.delta_s=0;
            s::Frame frame{.tick=tick,.seed=SEED,.event=s::Event::Close,.elapsed=float(DT),
                .duration=float(DURATION),.width=WIDTH,.height=HEIGHT,.scale=1};
            require(closing.project_window(wire,frame,error),"offscreen project: "+error);
            const auto *pose=closing.window_pose(s::WindowPoseSelection::Staged);
            require(pose && pose->pose.bounds[0]==1000-CAPTURE.x &&
                pose->pose.bounds[1]==1000-CAPTURE.y && pose->pose.bounds[2]==1 &&
                pose->pose.bounds[3]==1,"offscreen pose not transparent placeholder");
            require(closing.render_window(source,offscreen,s::WindowDrawMode::Owner,tick,error),"offscreen render: "+error);
            std::array<unsigned char,4> rgba{};
            glBindFramebuffer(GL_FRAMEBUFFER,fbo);
            glReadPixels(0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE,rgba.data());
            require(rgba==std::array<unsigned char,4>{},"offscreen presentation was not transparent");
            projected=true;
        }
        require(projected && terminal,"offscreen close did not finish");
        glDeleteFramebuffers(1,&fbo); glDeleteTextures(1,&color);
    }
    for (const auto event : {HYPRIMATE_MOVE, HYPRIMATE_RESIZE}) {
        s::Instance motion; require(motion.initialize(program,WIDTH,HEIGHT,error),error);
        auto wire=observation(1); wire.event=event;
        wire.flags|=HYPRIMATE_WINDOW_MOVEMENT_ENABLED;
        wire.motion_flags=HYPRIMATE_WINDOW_MOTION_SAMPLE|HYPRIMATE_WINDOW_TRANSLATED;
        if (event==HYPRIMATE_RESIZE) wire.motion_flags|=HYPRIMATE_WINDOW_RESIZED;
        put(wire.motion_from_body,CAPTURE); put(wire.motion_from_capture,CAPTURE);
        put(wire.motion_body,{CAPTURE.x+12,CAPTURE.y+8,CAPTURE.w,CAPTURE.h});
        put(wire.motion_capture,{CAPTURE.x+12,CAPTURE.y+8,CAPTURE.w,CAPTURE.h});
        wire.sample_s=DT;
        HyprimateWindowStepResultV1 step{};
        require(motion.observe_window(wire,*defaults,step,error),"motion observe: "+error);
        require(step.status==HYPRIMATE_WINDOW_NATIVE,"motion must leave the client native");
        wire.tick++; wire.flags&=~HYPRIMATE_WINDOW_EVENT_ENTRY;
        wire.motion_flags|=HYPRIMATE_WINDOW_WORKSPACE_SHIFTED;
        require(motion.observe_window(wire,*defaults,step,error),"shifted motion observe: "+error);
        require(step.status==HYPRIMATE_WINDOW_DECLINE,"workspace displacement must decline");
    }
    require(close_compared>0,"no close frames compared");
    material.release(); glDeleteProgram(native_program);
    glDeleteFramebuffers(1,&pkg_fbo); glDeleteFramebuffers(1,&ref_fbo);
    glDeleteTextures(1,&src); glDeleteTextures(1,&pkg); glDeleteTextures(1,&ref);
    std::printf("Burn Open: %u frames; handoff tick %u; Close: %u frames\n",compared,complete,close_compared);
    return 0;
} catch (const std::exception &e) { std::fprintf(stderr,"Burn replay: %s\n",e.what()); return 1; }
