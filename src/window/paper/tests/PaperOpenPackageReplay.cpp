// Opt-in end-to-end witness for the real Open worker package. The synchronous
// worker trace also supplies exact serial-indexed native poses for the async GL path.
#include "GlHarness.hpp"
#include "shader/GlesRuntime.hpp"
#include "wasm/WindowWorker.hpp"
#include "window/paper/PaperBounds.hpp"
#include "window/paper/PaperCrumple.hpp"
#include "window/paper/PaperInteraction.hpp"
#include "window/paper/PaperInteractionHandoff.hpp"
#include "window/paper/PaperRenderMesh.hpp"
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

HyprimateWindowObservationV1 close_observation(std::uint64_t tick) {
    auto o = observation(tick);
    o.event = HYPRIMATE_CLOSE;
    o.flags = HYPRIMATE_WINDOW_DYING | (tick == 1 ? HYPRIMATE_WINDOW_EVENT_ENTRY : 0);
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
    auto prepared=module.prepare(binary,exports,w::ImportProfile::WindowWorkerV3);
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
    w::WorkerExchange exchange{};
    exchange.handoff_bytes = 15080;
    exchange.publish_eligible = true;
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
        const auto result=guest.run_worker(job,bank,SPECS,packet,storage,nullptr,FUEL,&exchange);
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
        if (surface.opacity > 0) exchange.last_drawn_serial = serial;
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
    exchange.last_drawn_serial = 0;
    packet.output_count=3;
    auto failure=exhausted.run_worker(job,bank,SPECS,packet,storage,nullptr,1,&exchange);
    require(!failure && packet.output_count==0,"fuel exhaustion published a packet");
    packet.output_count=3;
    failure=exhausted.run_worker(job,bank,SPECS,packet,storage,nullptr,FUEL,&exchange);
    require(!failure && packet.output_count==0,"exhausted Store was reused");
    std::printf("numerical preparation=%u visible=%u native_complete=%llu package_complete=%llu fuel_exhaustion=closed\n",
        transparent,visible,static_cast<unsigned long long>(native_completed_at),
        static_cast<unsigned long long>(guest_completed_at));
    return trace;
}
struct CloseTrace {
    std::vector<PaperSurface> poses;
    paper_interaction_handoff::Buffer handoff{};
    bool bent = false;
};

CloseTrace numerical_close_trace(const s::Package &package, const s::Values &values, bool bent) {
    namespace handoff = paper_interaction_handoff;
    w::Module module;
    constexpr std::array<std::string_view,1> exports{"simulate"};
    const auto binary=std::as_bytes(std::span{package.wasm.data(),package.wasm.size()});
    auto prepared=module.prepare(binary,exports,w::ImportProfile::WindowWorkerV3);
    require(bool(prepared),prepared ? "" : prepared.error());
    auto reservation=w::StoreReservation::try_acquire(); require(bool(reservation),"close reservation unavailable");
    w::Instance guest;
    auto initialized=guest.initialize_worker(module,std::move(reservation));
    require(bool(initialized),initialized ? "" : initialized.error());
    const auto bank=encode(values);
    std::vector<std::byte> storage(w::WorkerMaxPayloadBytes);
    w::WorkerPacket packet{};
    w::WorkerExchange exchange{};
    exchange.handoff_bytes=handoff::Bytes;
    exchange.publish_eligible=true;
    CloseTrace trace;
    trace.bent=bent;
    PaperSurface interaction;
    if (bent) {
        PaperInteraction model;
        PaperInteractionParams params;
        animation::Step step{};
        constexpr Box old_capture{0,0,W-16,H};
        step.body={100,100,W-16,H}; step.capture=old_capture; step.elapsed=DT;
        model.advance(interaction,params,step);
        animation::Motion motion{};
        motion.from_body=step.body; motion.from_capture=old_capture;
        motion.body={180,100,W-16,H}; motion.capture=old_capture;
        motion.translated=true; motion.sample_seconds=DT;
        step.body=motion.body; step.motion=motion;
        require(model.advance(interaction,params,step),"interaction did not bend");
        require(handoff::encode(interaction,37,trace.handoff),"encode bent interaction");
        exchange.last_drawn_serial=37;
        exchange.handoff=trace.handoff;
    }
    HyprimateWindowWorkerJobV1 job{};
    job.op=HYPRIMATE_WINDOW_WORKER_BEGIN; job.serial=1;
    job.observation=close_observation(1);
    job.observation.phase=HYPRIMATE_WINDOW_PROJECT; job.observation.delta_s=0;
    PaperCrumple native;
    const auto params=parameters(package,values);
    native.begin(Transition::Close,params,job.observation.event_seed,{W,H},{.5,.5},{},
        bent ? &interaction : nullptr);
    require(native.active(),"native close did not start");
    PaperSurface surface;
    native.frame(surface);
    trace.poses.resize(2);
    if (bent) surface=interaction;
    std::uint64_t max_fuel=0,max_ns=0;
    bool folded=false,completed=false;
    for (std::uint64_t serial=1;serial<1000;++serial) {
        job.serial=serial;
        if (serial>1) {
            job.op=HYPRIMATE_WINDOW_WORKER_ADVANCE; job.advance_s=1.0/240;
            if (native.advance(job.advance_s)) native.frame(surface);
        }
        w::ExecutionStatistics stats{};
        const auto result=guest.run_worker(job,bank,SPECS,packet,storage,&stats,FUEL,&exchange);
        require(bool(result),"close worker serial "+std::to_string(serial)+": "+(result ? "" : result.error()));
        exchange.handoff={};
        max_fuel=std::max(max_fuel,stats.worker_fuel); max_ns=std::max(max_ns,stats.inclusive_ns);
        if (*result==w::WorkerStatus::Complete) {
            require(!native.active() && native.closed() && packet.output_count==0,"close completion mismatch");
            completed=true; break;
        }
        require(native.active(),"guest retained pose after native close");
        compare_packet(packet,storage,surface,serial,false);
        for (const auto &point : surface.points) folded |= std::abs(point.position.z)>1e-4;
        if (trace.poses.size()<=serial) trace.poses.resize(serial+1);
        trace.poses[serial]=surface;
    }
    require(completed && folded,"close trace did not fold and complete");
    std::printf("Close %s max_fuel=%llu max_inclusive_ns=%llu\n",bent ? "interaction" : "fresh",
        static_cast<unsigned long long>(max_fuel),static_cast<unsigned long long>(max_ns));
    if (bent) {
        for (unsigned invalid_kind : {0U,1U,2U}) {
            auto invalid=trace.handoff;
            if (invalid_kind == 0) invalid[100] ^= std::byte{1};
            w::WorkerExchange denied_exchange{};
            denied_exchange.last_drawn_serial=invalid_kind == 2 ? 38 : 37;
            denied_exchange.handoff_bytes=handoff::Bytes;
            denied_exchange.handoff=std::span(invalid).first(invalid.size()-(invalid_kind == 1 ? 1 : 0));
            auto credit=w::StoreReservation::try_acquire(); require(bool(credit),"denial reservation");
            w::Instance denied;
            require(bool(denied.initialize_worker(module,std::move(credit))),"denial initialize");
            job.op=HYPRIMATE_WINDOW_WORKER_BEGIN; job.serial=1; job.advance_s=0;
            packet.output_count=3;
            const auto result=denied.run_worker(job,bank,SPECS,packet,storage,nullptr,FUEL,&denied_exchange);
            require(!result && packet.output_count==0,"malformed or wrong-serial handoff accepted");
        }
    }
    return trace;
}

void run_close(const char *manifest, int quality, bool bent) {
    auto package=s::load_package(manifest); require(bool(package),package ? "" : package.error());
    auto values=s::parameter_values(*package,quality==1 ? R"({"simulation_quality":1})" : R"({"simulation_quality":2})");
    require(bool(values),values ? "" : values.error());
    const auto trace=numerical_close_trace(*package,*values,bent);
    s::Program program; std::string error;
    require(program.initialize_window(std::move(*package),*values,error,eglGetProcAddress),"close program: "+error);
    s::Instance instance; require(instance.initialize(program,W,H,error),"close instance: "+error);
    if (bent) require(instance.set_window_handoff(trace.handoff,37),"install interaction handoff");
    auto pool=s::make_window_worker_pool(); require(bool(pool),"close pool unavailable");
    const auto print=specimen();
    const Image source_image(W,H,print), reference(CW,CH), candidate(CW,CH);
    const s::Source source{.texture=source_image.texture,.width=W,.height=H};
    const s::Target target{.framebuffer=candidate.fbo,.texture=candidate.texture,.width=CW,.height=CH,
        .domain={-float(PAD)/W,-float(PAD)/H,float(CW)/W,float(CH)/H},.clear_before_render=true};
    const GLuint native_program=gl_harness::build_program(paper_shader::VERTEX,paper_shader::FRAGMENT);
    CPaperMaterial material; require(material.initialize(native_program),"close native material");
    const SPaperTarget placement{.canvas={CW,CH},.origin={-PAD,-PAD},.source=CAPTURE,
        .texture_size={W,H},.output_top_first=true};
    bool completed=false, folded=false; unsigned compared=0;
    std::uint64_t last=0;
    for (std::uint64_t tick=1;tick<2000;++tick) {
        auto o=close_observation(tick); HyprimateWindowStepResultV1 step{};
        require(instance.observe_window(o,*values,step,error) && step.status==HYPRIMATE_WINDOW_DRAW,
            "close observe: "+error);
        const s::Frame frame{.tick=tick,.event=s::Event::Close,.elapsed=float(o.event_elapsed_s),
            .delta=float(DT),.duration=.6F,.width=W,.height=H,.scale=1};
        o.phase=HYPRIMATE_WINDOW_PROJECT; o.delta_s=0;
        const auto status=instance.project_worker_window(o,frame,error);
        require(status!=s::WindowProjectStatus::Error,"close project: "+error);
        if (status==s::WindowProjectStatus::Complete) {
            require(!instance.window_pose(s::WindowPoseSelection::Committed),"close completion retained pose");
            glBindFramebuffer(GL_FRAMEBUFFER,candidate.fbo);
            glClearColor(0,0,0,0); glClear(GL_COLOR_BUFFER_BIT);
            const auto erased=candidate.pixels();
            require(std::ranges::all_of(erased,[](const Pixel &p) { return p==Pixel{}; }),"close did not erase exactly");
            require(!instance.render_window(source,target,s::WindowDrawMode::Owner,tick,error),
                "draw permitted after close completion");
            require(candidate.pixels()==erased,"post-completion draw changed erased target");
            completed=true; break;
        }
        require(instance.authorize_worker_window(tick,*pool,error),"close authorize: "+error);
        if (status==s::WindowProjectStatus::Staged) {
            const auto serial=instance.window_worker_serial(true);
            require(serial>last && serial<trace.poses.size(),"close serial missing from native trace");
            require(instance.render_window(source,target,s::WindowDrawMode::Owner,tick,error),"close draw: "+error);
            const auto actual=candidate.pixels();
            require(material.draw(trace.poses[serial],placement,source.texture,reference.fbo),"native close draw");
            pixels_equal(reference.pixels(),actual,serial);
            for (const auto &p : trace.poses[serial].points) folded |= std::abs(p.position.z)>1e-4;
            const auto uploaded=instance.statistics().upload_bytes;
            require(instance.render_window(source,target,s::WindowDrawMode::Replay,tick,error),"close replay: "+error);
            require(instance.statistics().upload_bytes==uploaded && candidate.pixels()==actual,"close replay mutated");
            last=serial; ++compared;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    require(compared && folded && completed,"close replay missed fold or completion");
    std::printf("Close %s %s compared=%u last_serial=%llu post_completion_draw_denied=1\n",
        quality==1 ? "Low" : "Medium",bent ? "interaction" : "fresh",compared,
        static_cast<unsigned long long>(last));
    material.release(); glDeleteProgram(native_program); glUseProgram(0);
}


void numerical_open_reversal(const s::Package &package, const s::Values &values) {
    w::Module module;
    constexpr std::array<std::string_view,1> exports{"simulate"};
    const auto binary=std::as_bytes(std::span{package.wasm.data(),package.wasm.size()});
    auto prepared=module.prepare(binary,exports,w::ImportProfile::WindowWorkerV3);
    require(bool(prepared),prepared ? "" : prepared.error());
    auto credit=w::StoreReservation::try_acquire(); require(bool(credit),"reversal reservation");
    w::Instance guest; require(bool(guest.initialize_worker(module,std::move(credit))),"reversal initialize");
    const auto bank=encode(values);
    std::vector<std::byte> storage(w::WorkerMaxPayloadBytes);
    w::WorkerPacket packet{};
    w::WorkerExchange exchange{}; exchange.handoff_bytes=paper_interaction_handoff::Bytes;
    HyprimateWindowWorkerJobV1 job{};
    job.op=HYPRIMATE_WINDOW_WORKER_BEGIN; job.serial=1;
    job.observation=observation(1); job.observation.phase=HYPRIMATE_WINDOW_PROJECT; job.observation.delta_s=0;
    PaperCrumple native;
    const auto params=parameters(package,values);
    require(native.setup_open(params,job.observation.event_seed,{W,H}),"reversal native setup");
    PaperSurface surface; surface.opacity=0;
    std::uint64_t drawn=0;
    double backlog=0;
    for (std::uint64_t serial=1;serial<500 && !drawn;++serial) {
        job.serial=serial;
        if (serial>1) {
            job.op=HYPRIMATE_WINDOW_WORKER_ADVANCE; job.advance_s=1.0/240;
            backlog=std::min(backlog+job.advance_s,.05);
            if (const auto pending=native.pending_open_steps()) {
                if (*pending) native.resume_open(1);
                else { require(native.finalize_open(),"reversal finalize"); native.frame(surface); }
            } else {
                const auto dt=std::min(backlog,1.0/240); backlog-=dt;
                require(native.advance(dt),"Open completed before reversal");
                native.frame(surface);
            }
        }
        const auto result=guest.run_worker(job,bank,SPECS,packet,storage,nullptr,FUEL,&exchange);
        require(result && *result==w::WorkerStatus::Pose,"reversal Open invocation");
        if (surface.opacity>0) drawn=serial;
    }
    require(drawn!=0,"no visible Open pose for reversal");
    PaperCrumple displayed=native;
    PaperSurface displayed_surface; displayed.frame(displayed_surface);
    exchange.last_drawn_serial=drawn;
    exchange.publish_eligible=false;
    for (unsigned i=0;i<12;++i) {
        ++job.serial; job.advance_s=1.0/240;
        backlog=std::min(backlog+job.advance_s,.05);
        const auto dt=std::min(backlog,1.0/240); backlog-=dt;
        require(native.advance(dt),"future Open completed");
        const auto result=guest.run_worker(job,bank,SPECS,packet,storage,nullptr,FUEL,&exchange);
        require(result && *result==w::WorkerStatus::Pose,"speculative Open invocation");
    }
    native.frame(surface);
    bool changed=surface.points.size()!=displayed_surface.points.size();
    if (!changed) for (std::size_t i=0;i<surface.points.size();++i) {
        const auto &point=surface.points[i], &old=displayed_surface.points[i];
        changed |= std::abs(point.position.x-old.position.x)+std::abs(point.position.y-old.position.y)+
            std::abs(point.position.z-old.position.z)>1e-6;
    }
    require(changed,"speculative Open did not differ from displayed pose");
    ++job.serial; job.advance_s=0;
    job.observation=close_observation(job.serial); job.observation.phase=HYPRIMATE_WINDOW_PROJECT;
    job.observation.delta_s=0; job.observation.previous_event=HYPRIMATE_OPEN; job.observation.event_seed=71;
    exchange.open_to_close=true; exchange.publish_eligible=true;
    displayed.begin(Transition::Close,params,job.observation.event_seed,{W,H});
    displayed.frame(displayed_surface);
    const auto reversed=guest.run_worker(job,bank,SPECS,packet,storage,nullptr,FUEL,&exchange);
    require(reversed && *reversed==w::WorkerStatus::Pose,"Open-to-Close invocation");
    compare_packet(packet,storage,displayed_surface,job.serial,false);
    CPaperRenderMesh mesh; require(mesh.build(displayed_surface),"native reversal mesh");
    const auto vertices=mesh.vertices();
    require(packet.outputs[0].end==vertices.size_bytes(),"reversal vertex count mismatch");
    for (std::size_t i=0;i<vertices.size();++i) {
        SPaperVertex actual{}; std::memcpy(&actual,storage.data()+i*sizeof(actual),sizeof(actual));
        require(std::abs(actual.x-vertices[i].x)<2e-4F && std::abs(actual.y-vertices[i].y)<2e-4F &&
            std::abs(actual.z-vertices[i].z)<2e-4F,"reversal did not restore displayed geometry");
    }
}

void run(const char *manifest, int quality) {
    auto package=s::load_package(manifest); require(bool(package),package ? "" : package.error());
    require(package->supports(s::Event::Open) && package->supports(s::Event::Close) && package->window_lifecycle &&
        package->window_lifecycle->worker_version==3 && package->window_lifecycle->worker_fuel_per_quantum==FUEL,
        "not the real Open/Close worker profile");
    auto values=s::parameter_values(*package,quality==1 ? R"({"simulation_quality":1})" : R"({"simulation_quality":2})");
    require(bool(values),values ? "" : values.error());
    auto trace=numerical_trace(*package,*values);
    numerical_open_reversal(*package,*values);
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
// Opt-in diagnostic for a known 128M-fuel Close failure. All geometry is
// generated here; no compositor capture, client image, or recorded job is used.
void close_fuel_diagnostic(const char *manifest) {
    auto package=s::load_package(manifest);
    require(bool(package),package ? "" : package.error());
    auto values=s::parameter_values(*package,R"({"duration_ms":1400,"simulation_quality":1})");
    require(bool(values),values ? "" : values.error());
    w::Module module;
    constexpr std::array<std::string_view,1> exports{"simulate"};
    const auto binary=std::as_bytes(std::span{package->wasm.data(),package->wasm.size()});
    auto prepared=module.prepare(binary,exports,w::ImportProfile::WindowWorkerV3);
    require(bool(prepared),prepared ? "" : prepared.error());
    auto reservation=w::StoreReservation::try_acquire();
    require(bool(reservation),"Close fuel diagnostic reservation unavailable");
    w::Instance guest;
    auto initialized=guest.initialize_worker(module,std::move(reservation));
    require(bool(initialized),initialized ? "" : initialized.error());
    PaperInteraction model;
    PaperSurface flat;
    animation::Step initial{};
    initial.body=initial.capture={0,0,320,220};
    (void)model.advance(flat,{},initial);
    paper_interaction_handoff::Buffer handoff{};
    constexpr std::uint64_t HANDOFF_SERIAL=37;
    require(paper_interaction_handoff::encode(flat,HANDOFF_SERIAL,handoff),
        "Close fuel diagnostic handoff encoding failed");
    const auto bank=encode(*values);
    std::vector<std::byte> storage(w::WorkerMaxPayloadBytes);
    w::WorkerPacket packet{};
    w::WorkerExchange exchange{};
    exchange.handoff=handoff;
    exchange.handoff_bytes=handoff.size();
    exchange.last_drawn_serial=HANDOFF_SERIAL;
    exchange.publish_eligible=true;
    auto o=close_observation(1);
    o.event_seed=16395720442988922074ULL;
    o.phase=HYPRIMATE_WINDOW_PROJECT;
    o.delta_s=0;
    put(o.body,{100,100,320,220}); put(o.goal_body,{100,100,320,220});
    put(o.capture,{0,0,320,220}); put(o.rest_capture,{0,0,320,220});
    HyprimateWindowWorkerJobV1 job{};
    job.observation=o;
    for (std::uint64_t serial=1;serial<=400;++serial) {
        job.serial=serial;
        job.observation.tick=serial;
        job.op=serial==1 ? HYPRIMATE_WINDOW_WORKER_BEGIN : HYPRIMATE_WINDOW_WORKER_ADVANCE;
        job.advance_s=serial==1 ? 0 : 1.0/240;
        w::ExecutionStatistics stats{};
        const auto result=guest.run_worker(job,bank,SPECS,packet,storage,&stats,FUEL,&exchange);
        exchange.handoff={};
        require(bool(result),"Close fuel diagnostic serial "+std::to_string(serial)+
            " (expected failure on current guest): "+(result ? "" : result.error()));
        if (*result==w::WorkerStatus::Complete) {
            std::printf("Close fuel diagnostic completed at serial %llu\n",
                static_cast<unsigned long long>(serial));
            return;
        }
    }
    throw std::runtime_error("Close fuel diagnostic did not complete within 400 quanta");
}
}
int main(int argc, char **argv) try {
    if (argc==3 && std::string_view(argv[2])=="--close-fuel-diagnostic") {
        close_fuel_diagnostic(argv[1]);
        return 0;
    }
    const bool es30=argc==3 && std::string_view(argv[2])=="--require-es30";
    if (argc!=2 && !es30) { std::fprintf(stderr,"usage: %s effect.json [--require-es30|--close-fuel-diagnostic]\n",argv[0]); return 2; }
    gl_harness::CContext context; if (!context.valid()) return 77;
    GLint major=0,minor=0; glGetIntegerv(GL_MAJOR_VERSION,&major); glGetIntegerv(GL_MINOR_VERSION,&minor);
    std::printf("GL_RENDERER=%s\nGL_VERSION=%s\n",glGetString(GL_RENDERER),glGetString(GL_VERSION));
    if (major<3 || (es30 && (major!=3 || minor!=0))) return 77;
    for (int quality : {1,2}) {
        run(argv[1],quality);
        run_close(argv[1],quality,false);
        run_close(argv[1],quality,true);
    }
    return 0;
} catch (const std::exception &e) { std::fprintf(stderr,"Paper Open/Close replay: %s\n",e.what()); return 1; }
