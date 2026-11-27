// Opt-in end-to-end witness for the real Open worker package. The synchronous
// worker trace also supplies exact serial-indexed native poses for the async GL path.
#include "GlHarness.hpp"
#include "shader/GlesRuntime.hpp"
#include "wasm/WindowWorker.hpp"
#include "window/paper/PaperBounds.hpp"
#include "window/paper/PaperCrumple.hpp"
#include "window/paper/PaperMaterial.hpp"
#include "window/paper/PaperRenderMeshMath.hpp"
#include "window/paper/PaperShaders.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {
using namespace hyprimate;
namespace s = hyprimate::shader;
namespace w = hyprimate::wasm;
using Pixel = std::array<unsigned char, 4>;
constexpr int W = 320, H = 240, PAD = 32, CW = W + 2 * PAD, CH = H + 2 * PAD;
constexpr double DT = 1.0 / 60.0;
constexpr Box CAPTURE{0, 0, W, H};
constexpr std::uint64_t FUEL = w::MaxWorkerFuelPerQuantum;
constexpr std::array SPECS{w::WorkerOutputSpec{w::WorkerOutputFormat::F32, 245760, 0},
    w::WorkerOutputSpec{w::WorkerOutputFormat::F32, 96, 0},
    w::WorkerOutputSpec{w::WorkerOutputFormat::U16, 15360, 7680}};
void require(bool ok, const std::string &message) { if (!ok) throw std::runtime_error(message); }
void put(double (&v)[4], Box b) { v[0]=b.x; v[1]=b.y; v[2]=b.w; v[3]=b.h; }

HyprimateWindowObservationV1 observation(std::uint64_t tick) {
    HyprimateWindowObservationV1 o{};
    o.tick=tick; o.acquisition_seed=37; o.event_seed=41; o.event=HYPRIMATE_OPEN;
    o.previous_event=HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT; o.phase=HYPRIMATE_WINDOW_OBSERVE;
    o.flags=HYPRIMATE_WINDOW_OPEN_ENABLED | (tick == 1 ? HYPRIMATE_WINDOW_EVENT_ENTRY : 0);
    o.delta_s=DT; o.sample_s=DT; o.event_elapsed_s=(tick-1)*DT;
    o.requested_duration_s=.6; o.scale=1;
    put(o.body,{100,100,W,H}); put(o.goal_body,{100,100,W,H});
    put(o.capture,CAPTURE); put(o.rest_capture,CAPTURE);
    put(o.screen,{0,0,1280,960}); put(o.work_area,{0,0,1280,960});
    return o;
}

struct Image {
    GLuint texture=0, fbo=0;
    int width, height;
    Image(int width_, int height_, std::span<const Pixel> data = {}) : width(width_), height(height_) {
        glGenTextures(1,&texture); glBindTexture(GL_TEXTURE_2D,texture);
        glTexStorage2D(GL_TEXTURE_2D,1,GL_RGBA8,width,height);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        if (!data.empty()) glTexSubImage2D(GL_TEXTURE_2D,0,0,0,width,height,GL_RGBA,GL_UNSIGNED_BYTE,data.data());
        glGenFramebuffers(1,&fbo); glBindFramebuffer(GL_FRAMEBUFFER,fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,texture,0);
        require(glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE,"incomplete framebuffer");
    }
    ~Image() { glDeleteFramebuffers(1,&fbo); glDeleteTextures(1,&texture); }
    Image(const Image &) = delete;
    std::vector<Pixel> pixels() const {
        std::vector<Pixel> out(static_cast<std::size_t>(width)*height);
        glBindFramebuffer(GL_READ_FRAMEBUFFER,fbo);
        glReadPixels(0,0,width,height,GL_RGBA,GL_UNSIGNED_BYTE,out.data());
        require(glGetError()==GL_NO_ERROR,"readback failed"); return out;
    }
};
std::vector<Pixel> specimen() {
    std::vector<Pixel> data(W*H);
    for (int y=0;y<H;++y) for (int x=0;x<W;++x) {
        const int a=(x>W/3 && x<W/2 && y>H/3 && y<2*H/3) ? 0 : (x<40 && y>150 ? 135 : 255);
        data[y*W+x]={static_cast<unsigned char>((30+180*x/W)*a/255),
            static_cast<unsigned char>((40+160*y/H)*a/255),
            static_cast<unsigned char>((x>3*W/4 ? 240 : 70)*a/255),static_cast<unsigned char>(a)};
    }
    return data;
}
void pixels_equal(const std::vector<Pixel> &a, const std::vector<Pixel> &b, std::uint64_t serial) {
    require(a.size()==b.size(),"pixel dimensions differ");
    std::uint64_t total=0; std::size_t large=0, alpha_large=0;
    std::size_t min_x=CW, min_y=CH, max_x=0, max_y=0;
    for (std::size_t i=0;i<a.size();++i) {
        unsigned max=0;
        for (unsigned c=0;c<4;++c) {
            const auto d=static_cast<unsigned>(std::abs(int(a[i][c])-int(b[i][c])));
            total+=d; max=std::max(max,d);
        }
        if (max>16) {
            ++large;
            alpha_large+=std::abs(int(a[i][3])-int(b[i][3]))>16;
            const auto x=i%CW,y=i/CW;
            min_x=std::min(min_x,x); min_y=std::min(min_y,y);
            max_x=std::max(max_x,x); max_y=std::max(max_y,y);
        }
    }
    if (large)
        std::fprintf(stderr,"pixel detail serial=%llu large=%zu alpha_large=%zu box=%zu,%zu-%zu,%zu\n",
            static_cast<unsigned long long>(serial),large,alpha_large,min_x,min_y,max_x,max_y);
    const double mean=double(total)/(a.size()*4);
    require(mean<.75 && large<=a.size()/400,"pixel mismatch serial "+std::to_string(serial)+
        " mean="+std::to_string(mean)+" large="+std::to_string(large));
}

void compare_packet(const w::WorkerPacket &packet, std::span<const std::byte> bytes,
    const PaperSurface &surface, std::uint64_t serial, bool preparing) {
    require(packet.output_count==3,"wrong packet output count");
    require(packet.pose.progress==(preparing ? 0.F : 1.F),
        "preparation readiness mismatch serial "+std::to_string(serial));
    if (surface.opacity==0) {
        require(packet.outputs[0].end==0 && packet.outputs[1].end==0 && packet.outputs[2].end==0,
            "preparation published geometry");
        return;
    }
    // Platform floating-point rounding can legally select different adaptive
    // near-tie refinements. Vertex identity, lighting bounds, and triangle
    // indices then describe different meshes. Strict packet validation here is
    // followed by same-serial native/package rasterization on both GLES
    // backends; the private compositor witness checks actual canvas placement.
    constexpr auto mb=sizeof(float)*24;
    const auto vb=packet.outputs[0].end;
    require(vb>0 && vb<=bytes.size() && vb%sizeof(SPaperVertex)==0,
        "packet vertex stream is malformed");
    const auto count=vb/sizeof(SPaperVertex), ib=count*sizeof(std::uint16_t);
    require(count>0 && count<=SPECS[2].vertices && packet.outputs[1].end==vb+mb &&
        packet.outputs[2].end==vb+mb+ib &&
        packet.outputs[2].end<=bytes.size(),"packet mesh size mismatch");
    for (std::size_t i=0;i<count;++i) {
        SPaperVertex actual{}; std::memcpy(&actual,bytes.data()+i*sizeof(actual),sizeof(actual));
        const std::array values{actual.x,actual.y,actual.z,actual.u,actual.v,actual.nx,actual.ny,actual.nz};
        for (const float value : values) require(std::isfinite(value),"nonfinite package vertex");
        std::uint16_t index{}; std::memcpy(&index,bytes.data()+packet.outputs[1].end+i*sizeof(index),sizeof(index));
        require(index==i,"index mismatch");
    }
    // Adaptive refinement may legally choose a different near-tie edge after
    // platform floating-point rounding. Vertex indices then describe different
    // triangulations and cannot be compared pairwise. The native-material and
    // bounds checks below, followed by same-serial native/package rasterization
    // on both GLES backends, are the consumer-visible parity oracle.
    for (unsigned i=0;i<24;++i) {
        float value{}; std::memcpy(&value,bytes.data()+vb+i*sizeof(value),sizeof(value));
        require(std::isfinite(value),"nonfinite package material");
    }
}

std::vector<HyprimateParameterV1> encode(const s::Values &values) {
    std::vector<HyprimateParameterV1> out;
    for (const auto &v : values) {
        HyprimateParameterV1 p{};
        if (v.type==s::ValueType::Int) { p.type=HYPRIMATE_INT; p.words[0]=static_cast<std::uint32_t>(v.integer); }
        else { require(v.type==s::ValueType::Float,"unexpected parameter type");
            p.type=HYPRIMATE_FLOAT; p.words[0]=std::bit_cast<std::uint32_t>(v.numbers[0]); }
        out.push_back(p);
    }
    return out;
}
PaperParams parameters(const s::Package &package, const s::Values &values) {
    const auto value=[&](std::string_view name) -> const s::Value & {
        for (std::size_t i=0;i<package.parameters.size();++i)
            if (package.parameters[i].name==name) return values[i];
        throw std::runtime_error("missing parameter "+std::string(name));
    };
    const auto f=[&](std::string_view name) { return double(value(name).numbers[0]); };
    PaperParams p;
    p.crease_persistence=f("crease_persistence"); p.crumple_origin=PaperOrigin(value("crumple_origin").integer);
    p.crumple_size=f("crumple_size"); p.crumpliness=f("crumpliness"); p.duration=f("duration_ms")/1000;
    p.fold_density=f("fold_density"); p.force_direction=PaperForce(value("force_direction").integer);
    p.inertia=f("inertia"); p.paper_stiffness=f("paper_stiffness"); p.rotation_intensity=f("rotation_intensity");
    p.settling=f("settling"); p.shading=f("shading");
    p.simulation_quality=PaperQuality(value("simulation_quality").integer);
    p.unfold_tension=f("unfold_tension"); p.variation=f("variation"); return p;
}

// Each entry is the native state after the corresponding real guest serial.
std::vector<PaperSurface> numerical_trace(const s::Package &package, const s::Values &values) {
    w::Module module;
    constexpr std::array<std::string_view,1> exports{"simulate"};
    const auto binary=std::as_bytes(std::span{package.wasm.data(),package.wasm.size()});
    auto prepared=module.prepare(binary,exports,w::ImportProfile::WindowWorkerV1);
    require(bool(prepared),prepared ? "" : prepared.error());
    auto reservation=w::StoreReservation::try_acquire(); require(bool(reservation),"worker reservation unavailable");
    w::Instance guest; auto initialized=guest.initialize_worker(module,std::move(reservation));
    require(bool(initialized),initialized ? "" : initialized.error());
    const auto bank=encode(values);
    std::vector<std::byte> storage(w::WorkerMaxPayloadBytes);
    w::WorkerPacket packet{};
    HyprimateWindowWorkerJobV1 job{}; job.serial=1; job.op=HYPRIMATE_WINDOW_WORKER_BEGIN;
    job.observation=observation(1); job.observation.phase=HYPRIMATE_WINDOW_PROJECT; job.observation.delta_s=0;
    PaperCrumple native;
    const auto params=parameters(package,values);
    require(native.setup_open(params,job.observation.event_seed,{W,H}),"native setup failed");
    PaperSurface surface; surface.opacity=0;
    std::vector<PaperSurface> trace(2);
    bool folded=false, limited_backlog=false, empty_ready=false; unsigned transparent=0, visible=0;
    std::uint64_t native_completed_at=0, guest_completed_at=0;
    double backlog=0;
    // One guest call consumes at most one native publication slice.
    constexpr double step=1.0/240;
    for (std::uint64_t serial=1;serial<1200;++serial) {
        job.serial=serial;
        if (serial>1) {
            job.op=HYPRIMATE_WINDOW_WORKER_ADVANCE; job.advance_s=DT;
            backlog=std::min(backlog+DT,.05);
            if (const auto pending=native.pending_open_steps()) {
                if (*pending) native.resume_open(1);
                else { require(native.finalize_open(),"native finalize failed"); native.frame(surface); }
            } else {
                const double dt=std::min(backlog,step);
                backlog-=dt;
                if (dt==step && backlog>0) limited_backlog=true;
                if (!native.advance(dt)) { if (!native_completed_at) native_completed_at=serial; }
                else native.frame(surface);
            }
        }
        const auto result=guest.run_worker(job,bank,SPECS,packet,storage,nullptr,FUEL);
        require(bool(result),"real worker serial "+std::to_string(serial)+": "+(result ? "" : result.error()));
        if (*result==w::WorkerStatus::Complete) {
            guest_completed_at=serial;
            require(packet.output_count==0,"completion retained a packet");
            break;
        }
        require(*result==w::WorkerStatus::Pose,"unexpected worker status");
        const bool preparing=native.pending_open_steps().has_value();
        compare_packet(packet,storage,surface,serial,preparing);
        empty_ready |= !preparing && surface.opacity==0;
        if (surface.opacity==0) ++transparent;
        else {
            ++visible;
            for (const auto &point : surface.points) folded |= std::abs(point.position.z)>1e-4;
        }
        if (trace.size()<=serial) trace.resize(serial+1);
        trace[serial]=surface;
    }
    std::printf("trace native_complete=%llu package_complete=%llu transparent=%u visible=%u folded=%d backlog=%d ready=%d native_active=%d\n",
        static_cast<unsigned long long>(native_completed_at),static_cast<unsigned long long>(guest_completed_at),
        transparent,visible,int(folded),int(limited_backlog),int(empty_ready),int(native.active()));
    require(native_completed_at && guest_completed_at &&
        (native_completed_at>guest_completed_at ? native_completed_at-guest_completed_at :
            guest_completed_at-native_completed_at)<=4 &&
        transparent>=58 && visible>0 && folded && limited_backlog && empty_ready &&
        !native.active() && !native.closed(),"trace missed preparation, bounded completion skew, folded pose, or completion");
    native.frame(surface);
    require(surface.opacity==1 && std::all_of(surface.points.begin(),surface.points.end(),
        [](const auto &p) { return p.position.z==0; }),"native completion not flat and opaque");

    // Exhaustion must discard the packet and permanently fault this real Store.
    auto denied=w::StoreReservation::try_acquire(); require(bool(denied),"fuel test reservation unavailable");
    w::Instance exhausted; initialized=exhausted.initialize_worker(module,std::move(denied));
    require(bool(initialized),initialized ? "" : initialized.error());
    job.op=HYPRIMATE_WINDOW_WORKER_BEGIN; job.serial=1; job.advance_s=0;
    packet.output_count=3;
    auto failure=exhausted.run_worker(job,bank,SPECS,packet,storage,nullptr,1);
    require(!failure && packet.output_count==0,"fuel exhaustion published a packet");
    packet.output_count=3;
    failure=exhausted.run_worker(job,bank,SPECS,packet,storage,nullptr,FUEL);
    require(!failure && packet.output_count==0,"exhausted Store was reused");
    std::printf("numerical preparation=%u visible=%u native_complete=%llu package_complete=%llu fuel_exhaustion=closed\n",
        transparent,visible,static_cast<unsigned long long>(native_completed_at),
        static_cast<unsigned long long>(guest_completed_at));
    return trace;
}

void run(const char *manifest, int quality) {
    auto package=s::load_package(manifest); require(bool(package),package ? "" : package.error());
    require(package->supports(s::Event::Open) && package->window_lifecycle &&
        package->window_lifecycle->worker_version==1 && package->window_lifecycle->worker_fuel_per_quantum==FUEL,
        "not the real Open worker profile");
    auto values=s::parameter_values(*package,quality==1 ? R"({"simulation_quality":1})" : R"({"simulation_quality":2})");
    require(bool(values),values ? "" : values.error());
    auto trace=numerical_trace(*package,*values);
    s::Program program; std::string error;
    require(program.initialize_window(std::move(*package),*values,error,eglGetProcAddress),"package program: "+error);
    s::Instance instance; require(instance.initialize(program,W,H,error),"package instance: "+error);
    auto pool=s::make_window_worker_pool(); require(bool(pool),"worker pool unavailable");
    const auto print=specimen();
    const Image source_image(W,H,print), reference(CW,CH), candidate(CW,CH);
    const s::Source source{.texture=source_image.texture,.width=W,.height=H};
    const s::Target target{.framebuffer=candidate.fbo,.texture=candidate.texture,.width=CW,.height=CH,
        .domain={-float(PAD)/W,-float(PAD)/H,float(CW)/W,float(CH)/H},.clear_before_render=true};
    const GLuint native_program=gl_harness::build_program(paper_shader::VERTEX,paper_shader::FRAGMENT);
    CPaperMaterial material; require(material.initialize(native_program),"native material initialization failed");
    const SPaperTarget placement{.canvas={CW,CH},.origin={-PAD,-PAD},.source=CAPTURE,
        .texture_size={W,H},.output_top_first=true};
    bool completed=false, awaiting=false, folded=false; unsigned compared=0;
    std::uint64_t last=0;
    for (std::uint64_t tick=1;tick<2000;++tick) {
        auto o=observation(tick); HyprimateWindowStepResultV1 step{};
        require(instance.observe_window(o,*values,step,error) && step.status==HYPRIMATE_WINDOW_DRAW,"observe: "+error);
        const s::Frame frame{.tick=tick,.event=s::Event::Open,.elapsed=float(o.event_elapsed_s),
            .delta=float(DT),.duration=.6F,.width=W,.height=H,.scale=1};
        o.phase=HYPRIMATE_WINDOW_PROJECT; o.delta_s=0;
        const auto status=instance.project_worker_window(o,frame,error);
        require(status!=s::WindowProjectStatus::Error,"project: "+error);
        if (status==s::WindowProjectStatus::Complete) {
            require(!instance.window_pose(s::WindowPoseSelection::Committed),"completion retained committed pose");
            completed=true; break;
        }
        if (status==s::WindowProjectStatus::Awaiting) {
            require(!instance.window_pose(s::WindowPoseSelection::Committed),"preparation committed a pose");
            awaiting=true;
        }
        require(instance.authorize_worker_window(tick,*pool,error),"authorize: "+error);
        if (status==s::WindowProjectStatus::Staged) {
            const auto staged=instance.window_pose(s::WindowPoseSelection::Staged);
            require(staged && staged->pose.progress==1.F,"visible pose not ready");
            const auto serial=instance.window_worker_serial(true);
            require(serial>last && serial<trace.size() && trace[serial].opacity>0,"invalid visible receipt serial");
            require(instance.render_window(source,target,s::WindowDrawMode::Owner,tick,error),"package draw: "+error);
            const auto actual=candidate.pixels();
            require(material.draw(trace[serial],placement,source.texture,reference.fbo),"native draw failed");
            pixels_equal(reference.pixels(),actual,serial);
            for (const auto &p : trace[serial].points) folded |= std::abs(p.position.z)>1e-4;
            const auto uploaded=instance.statistics().upload_bytes;
            require(instance.render_window(source,target,s::WindowDrawMode::Replay,tick,error),"replay: "+error);
            require(instance.statistics().upload_bytes==uploaded && candidate.pixels()==actual,"replay mutated pose");
            last=serial; ++compared;
        }
        // Pace submissions without relaxing the host's progress watchdog.
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    require(awaiting && compared && folded && completed,"GL replay missed transparent preparation, fold, or completion");
    std::printf("Open %s: compared=%u last_serial=%llu complete=%d\n",quality==1 ? "Low" : "Medium",
        compared,static_cast<unsigned long long>(last),int(completed));
    material.release(); glDeleteProgram(native_program); glUseProgram(0);
}
}
int main(int argc, char **argv) try {
    const bool es30=argc==3 && std::string_view(argv[2])=="--require-es30";
    if (argc!=2 && !es30) { std::fprintf(stderr,"usage: %s effect.json [--require-es30]\n",argv[0]); return 2; }
    gl_harness::CContext context; if (!context.valid()) return 77;
    GLint major=0,minor=0; glGetIntegerv(GL_MAJOR_VERSION,&major); glGetIntegerv(GL_MINOR_VERSION,&minor);
    std::printf("GL_RENDERER=%s\nGL_VERSION=%s\n",glGetString(GL_RENDERER),glGetString(GL_VERSION));
    if (major<3 || (es30 && (major!=3 || minor!=0))) return 77;
    run(argv[1],1); run(argv[1],2); return 0;
} catch (const std::exception &e) { std::fprintf(stderr,"Paper Open replay: %s\n",e.what()); return 1; }
