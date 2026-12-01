#include <bit>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <chrono>
#include <thread>
#include <span>

#include "GlHarness.hpp"
#include "shader/GlesRuntime.hpp"
#include "wasm/WindowWorker.hpp"
#include "window/paper/PaperBounds.hpp"
#include "window/paper/PaperInteraction.hpp"
#include "window/paper/PaperInteractionHandoff.hpp"
#include "window/paper/PaperMaterial.hpp"
#include "window/paper/PaperShaders.hpp"

namespace {
using namespace hyprimate;
namespace s = hyprimate::shader;
namespace w = hyprimate::wasm;
constexpr int PAD = 32;
constexpr double DT = 1.0 / 60.0;
using Pixel = std::array<unsigned char, 4>;
void require(bool ok, const std::string &message) { if (!ok) throw std::runtime_error(message); }
void put(double (&v)[4], Box b) { v[0]=b.x; v[1]=b.y; v[2]=b.w; v[3]=b.h; }
struct Image {
    GLuint texture=0, fbo=0;
    int width, height;
    Image(int w, int h, const std::vector<Pixel> &data = {}) : width(w), height(h) {
        glGenTextures(1,&texture); glBindTexture(GL_TEXTURE_2D,texture);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,w,h,0,GL_RGBA,GL_UNSIGNED_BYTE,
            data.empty() ? nullptr : data.data());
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
std::vector<Pixel> specimen(int w, int h) {
    std::vector<Pixel> data(static_cast<std::size_t>(w)*h);
    for (int y=0;y<h;++y) for (int x=0;x<w;++x) {
        const int a=(x>w/3 && x<w/2 && y>h/3 && y<2*h/3) ? 0 : 255;
        data[static_cast<std::size_t>(y)*w+x]={static_cast<unsigned char>((30+180*x/w)*a/255),
            static_cast<unsigned char>((40+160*y/h)*a/255),
            static_cast<unsigned char>((x>w*3/4 ? 240 : 70)*a/255),static_cast<unsigned char>(a)};
    }
    return data;
}
void compare(const std::vector<Pixel> &a, const std::vector<Pixel> &b, unsigned tick) {
    require(a.size()==b.size(),"image sizes differ");
    std::uint64_t total=0; std::size_t large=0;
    for (std::size_t i=0;i<a.size();++i) {
        unsigned maximum=0;
        for (unsigned c=0;c<4;++c) {
            const auto d=static_cast<unsigned>(std::abs(int(a[i][c])-int(b[i][c])));
            total+=d; maximum=std::max(maximum,d);
        }
        large+=maximum>16;
    }
    const double mean=double(total)/(a.size()*4);
    require(mean<.75 && large<=a.size()/400,
        "pixel mismatch tick " + std::to_string(tick) + " mean=" + std::to_string(mean) +
        " large=" + std::to_string(large));
}
void run(const char *manifest, bool custom) {
    auto package=s::load_package(manifest); require(bool(package),package ? "" : package.error());
    require(package->supports(s::Event::Resize) && !package->supports(s::Event::Move) &&
        package->window_lifecycle && package->window_lifecycle->worker_version==3,
        "wrong package profile");
    auto values=s::parameter_values(*package, custom ?
        R"({"move_style":1,"glide_friction":0.35,"resize_fold_intensity":0.8,"resize_curl_intensity":0.7,"resize_crease_density":0.3,"stiffness":0.4,"inertia":0.6,"settle_damping":0.7,"shading":0.55})" : "{}");
    require(bool(values),values ? "" : values.error());
    s::Program program; std::string error;
    require(program.initialize_window(std::move(*package),*values,error,eglGetProcAddress),error);
    s::Instance instance; require(instance.initialize(program,320,240,error),error);
    instance.profile_wasm(true);
    wasm::WindowWorkerPool pool{2};
    const GLuint native_program=gl_harness::build_program(paper_shader::VERTEX,paper_shader::FRAGMENT);
    CPaperMaterial material; require(material.initialize(native_program),"native material initialization");
    PaperInteraction solver; PaperSurface surface; PaperInteractionParams params{};
    params.stiffness=.75F; params.inertia=.45F; params.settle_damping=.8F;
    params.flutter={.air_resistance=.65F,.intensity=.5F,.frequency=1.2F,.lift=.3F,.torsion=.4F};
    params.glide={.friction=.6F,.corner_lift=.25F,.edge_curl=.3F,.shadow_separation=.2F};
    params.resize={.fold_intensity=.6F,.curl_intensity=.45F,.crease_density=.5F};
    if (custom) {
        params.style=PaperMoveStyle::Glide; params.glide.friction=.35F;
        params.resize={.fold_intensity=.8F,.curl_intensity=.7F,.crease_density=.3F};
        params.stiffness=.4F; params.inertia=.6F; params.settle_damping=.7F;
    }
    constexpr std::array<Box,8> trace{{{100,100,320,240},{100,100,335,250},
        {90,100,354,260},{90,95,328,244},{100,105,310,228},{100,105,342,249},
        {100,105,360,260},{100,105,350,255}}};
    std::vector<PaperSurface> references(301);
    std::vector<Box> captures(301);
    unsigned held=0,released=0,draws=0; bool complete=false;
    std::uint64_t native_completion_tick=0,worker_completion_tick=0;
    for (std::uint64_t tick=1;tick<=300;++tick) {
        const auto previous=trace[std::min<std::size_t>(tick-1,trace.size()-1)];
        const auto body=trace[std::min<std::size_t>(tick,trace.size()-1)];
        const Box capture{0,0,body.w,body.h}, old_capture{0,0,previous.w,previous.h};
        const bool moving=tick<trace.size();
        animation::Step step{}; step.elapsed=DT; step.body=body; step.capture=capture;
        if (moving) step.motion=animation::Motion{.from_body=previous,.from_capture=old_capture,
            .body=body,.capture=capture,.translated=previous.x!=body.x || previous.y!=body.y,
            .resized=true,.capture_changed=true,.sample_seconds=DT};
        // BEGIN initializes the worker before its first sampled ADVANCE on this tick.
        if (tick==1) {
            auto initial=step;
            initial.elapsed=0; initial.motion.reset();
            solver.advance(surface,params,initial);
        }
        const bool native_active=solver.advance(surface,params,step);
        const bool active=tick==1 || native_active;
        if (!active && !native_completion_tick) native_completion_tick=tick;
        surface.shading=custom ? .55F : .7F;
        references[tick]=surface; captures[tick]=capture;
        HyprimateWindowObservationV1 o{};
        o.tick=tick; o.acquisition_seed=37; o.event_seed=41; o.event=HYPRIMATE_RESIZE;
        o.previous_event=tick==1 ? HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT : std::uint32_t{HYPRIMATE_RESIZE};
        o.phase=HYPRIMATE_WINDOW_OBSERVE; o.flags=HYPRIMATE_WINDOW_MOVEMENT_ENABLED |
            (moving ? HYPRIMATE_WINDOW_RESIZE_HELD : 0) | (tick==1 ? HYPRIMATE_WINDOW_EVENT_ENTRY : 0);
        o.delta_s=DT; o.event_elapsed_s=tick*DT; o.requested_duration_s=1; o.scale=1;
        put(o.body,body); put(o.capture,capture); put(o.goal_body,body); put(o.rest_capture,capture);
        put(o.screen,{0,0,1280,960}); put(o.work_area,{0,0,1280,960});
        if (moving) {
            o.motion_flags=HYPRIMATE_WINDOW_MOTION_SAMPLE|HYPRIMATE_WINDOW_RESIZED|HYPRIMATE_WINDOW_CAPTURE_CHANGED;
            if (step.motion->translated) o.motion_flags|=HYPRIMATE_WINDOW_TRANSLATED;
            o.sample_s=DT; put(o.motion_from_body,previous); put(o.motion_from_capture,old_capture);
            put(o.motion_body,body); put(o.motion_capture,capture);
        }
        HyprimateWindowStepResultV1 result{};
        require(instance.observe_window(o,*values,result,error),"observe: "+error);
        require(result.status==HYPRIMATE_WINDOW_DRAW || result.status==HYPRIMATE_WINDOW_COMPLETE,
            "invalid worker observation status at tick "+std::to_string(tick));
        o.phase=HYPRIMATE_WINDOW_PROJECT; o.delta_s=0;
        const s::Frame frame{.tick=tick,.event=s::Event::Resize,.elapsed=float(tick*DT),.delta=float(DT),
            .duration=1,.width=float(body.w),.height=float(body.h),.scale=1};
        const auto status=instance.project_worker_window(o,frame,error);
        require(status!=s::WindowProjectStatus::Error,
            "project tick "+std::to_string(tick)+": "+error);
        if (status==s::WindowProjectStatus::Complete) {
            complete=true; worker_completion_tick=tick;
            require(!instance.window_pose(s::WindowPoseSelection::Committed),
                "completion retained committed pose"); break;
        }
        require(instance.authorize_worker_window(tick,pool,error),"authorize: "+error);
        if (status==s::WindowProjectStatus::Staged) {
            const auto *pose=instance.window_pose(s::WindowPoseSelection::Staged);
            require(pose && pose->frame.tick>0 && pose->frame.tick<references.size(),
                "missing staged pose provenance");
            const auto selected_tick=pose->frame.tick;
            const auto selected_capture=captures[selected_tick];
            const auto &native_surface=references[selected_tick];
            const auto native_bounds=paper_bounds(native_surface,selected_capture);
            const std::array expected{native_bounds.x,native_bounds.y,native_bounds.w,native_bounds.h};
            const int w=int(selected_capture.w),h=int(selected_capture.h),cw=w+2*PAD,ch=h+2*PAD;
            const Image source_image(w,h,specimen(w,h)), reference(cw,ch), candidate(cw,ch);
            const s::Source source{.texture=source_image.texture,.width=unsigned(w),.height=unsigned(h)};
            const s::Target target{.framebuffer=candidate.fbo,.texture=candidate.texture,.width=unsigned(cw),
                .height=unsigned(ch),.domain={-float(PAD)/w,-float(PAD)/h,float(cw)/w,float(ch)/h},
                .clear_before_render=true};
            require(instance.render_window(source,target,s::WindowDrawMode::Owner,tick,error),"owner: "+error);
            const auto pixels=candidate.pixels();
            const SPaperTarget placement{.canvas={double(cw),double(ch)},.origin={-PAD,-PAD},
                .source=selected_capture,.texture_size={double(w),double(h)},.output_top_first=true};
            require(material.draw(native_surface,placement,source.texture,reference.fbo),"native render");
            const auto serial=instance.window_worker_serial(false);
            require(serial && instance.accept_window_worker_raster(serial),"scene receipt rejected");
            compare(reference.pixels(),pixels,static_cast<unsigned>(selected_tick));
            for (unsigned i=0;i<4;++i)
                require(std::abs(expected[i]-pose->pose.bounds[i])<.002,
                    "bounds mismatch tick="+std::to_string(selected_tick)+" component="+std::to_string(i)+
                    " native="+std::to_string(expected[i])+" worker="+std::to_string(pose->pose.bounds[i]));
            const auto before=instance.statistics().upload_bytes, calls=instance.wasm_statistics().host_calls;
            require(instance.render_window(source,target,s::WindowDrawMode::Replay,tick,error),"replay: "+error);
            require(instance.statistics().upload_bytes==before && instance.wasm_statistics().host_calls==calls,
                "replay advanced guest or uploaded state");
            require(pixels==candidate.pixels(),"replay changed committed image");
            ++draws;
        }
        if (moving) ++held; else ++released;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const auto completion_skew=native_completion_tick>worker_completion_tick ?
        native_completion_tick-worker_completion_tick : worker_completion_tick-native_completion_tick;
    require(held==7 && released>=10 && complete && draws>0 && native_completion_tick &&
        worker_completion_tick && completion_skew<=1,
        "missing resize phases or completion outside one queued tick");
    material.release(); glDeleteProgram(native_program); glUseProgram(0);
    w::Module module;
    constexpr std::array<std::string_view,1> exports{"simulate"};
    const auto binary=std::as_bytes(std::span{program.package().wasm.data(),program.package().wasm.size()});
    const auto prepared=module.prepare(binary,exports,w::ImportProfile::WindowWorkerV3);
    require(bool(prepared),prepared ? "" : prepared.error());
    const auto worker_rejects=[&](HyprimateWindowObservationV1 observation) {
        std::vector<HyprimateParameterV1> bank;
        for (const auto &value : *values) {
            HyprimateParameterV1 parameter{};
            if (value.type==s::ValueType::Int) {
                parameter.type=HYPRIMATE_INT;
                parameter.words[0]=static_cast<std::uint32_t>(value.integer);
            } else {
                parameter.type=HYPRIMATE_FLOAT;
                parameter.words[0]=std::bit_cast<std::uint32_t>(value.numbers[0]);
            }
            bank.push_back(parameter);
        }
        auto reservation=w::StoreReservation::try_acquire();
        require(bool(reservation),"invalid Resize worker reservation unavailable");
        w::Instance guest;
        require(bool(guest.initialize_worker(module,std::move(reservation))),
            "invalid Resize worker initialization failed");
        constexpr std::array specs{w::WorkerOutputSpec{w::WorkerOutputFormat::F32,15000,0},
            w::WorkerOutputSpec{w::WorkerOutputFormat::F32,96,0}};
        std::vector<std::byte> storage(w::WorkerMaxPayloadBytes);
        w::WorkerPacket packet{};
        w::WorkerExchange exchange{};
        exchange.handoff_bytes=paper_interaction_handoff::V3Bytes;
        exchange.publish_eligible=true;
        HyprimateWindowWorkerJobV1 job{};
        job.op=HYPRIMATE_WINDOW_WORKER_BEGIN; job.serial=1;
        observation.phase=HYPRIMATE_WINDOW_PROJECT; observation.delta_s=0;
        job.observation=observation;
        auto result=guest.run_worker(job,bank,specs,packet,storage,nullptr,
            w::MaxWorkerFuelPerQuantum,&exchange);
        while (result && *result==w::WorkerStatus::Pending) {
            std::this_thread::yield();
            result=guest.run_worker(job,bank,specs,packet,storage,nullptr,
                w::MaxWorkerFuelPerQuantum,&exchange);
        }
        return !result && packet.output_count==0;
    };
    HyprimateWindowObservationV1 o{}; o.tick=1; o.event=HYPRIMATE_RESIZE;
    o.previous_event=HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT; o.phase=HYPRIMATE_WINDOW_PROJECT;
    o.flags=HYPRIMATE_WINDOW_EVENT_ENTRY|HYPRIMATE_WINDOW_MOVEMENT_ENABLED;
    o.delta_s=0; o.requested_duration_s=1; o.scale=1;
    put(o.body,trace[0]); put(o.capture,{0,0,320,240}); put(o.goal_body,trace[0]);
    put(o.rest_capture,{0,0,320,240}); put(o.screen,{0,0,1280,960}); put(o.work_area,{0,0,1280,960});
    auto invalid=o; invalid.scale=1.25;
    require(worker_rejects(invalid),"Resize guest accepted fractional scale");
    invalid=o; put(invalid.capture,{0,0,961,240});
    require(worker_rejects(invalid),"Resize guest accepted oversized capture");
    invalid=o; put(invalid.capture,{.5,0,320,240});
    require(worker_rejects(invalid),"Resize guest accepted fractional capture");
    HyprimateWindowStepResultV1 rejected{};
    s::Instance bad_project; require(bad_project.initialize(program,320,240,error),error);
    put(o.capture,{0,0,335,250}); put(o.body,trace[1]);
    o.motion_flags=HYPRIMATE_WINDOW_MOTION_SAMPLE|HYPRIMATE_WINDOW_RESIZED|
        HYPRIMATE_WINDOW_CAPTURE_CHANGED;
    o.sample_s=DT; put(o.motion_from_body,trace[0]); put(o.motion_from_capture,{0,0,320,240});
    put(o.motion_body,trace[1]); put(o.motion_capture,{0,0,335,250});
    o.phase=HYPRIMATE_WINDOW_OBSERVE; o.delta_s=DT;
    require(bad_project.observe_window(o,*values,rejected,error) && rejected.status==HYPRIMATE_WINDOW_DRAW,
        "valid resize observation rejected: "+error);
    o.phase=HYPRIMATE_WINDOW_PROJECT; o.delta_s=0; put(o.capture,{0,0,961,250});
    const s::Frame bad_frame{.tick=1,.event=s::Event::Resize,.duration=1,.width=961,.height=250,.scale=1};
    require(!bad_project.project_window(o,bad_frame,error) &&
        !bad_project.window_pose(s::WindowPoseSelection::Staged),"unsupported Project published a pose");
    std::printf("Paper Resize %s: held=%u release=%u complete=%d\n",custom?"custom":"default",held,released,int(complete));
}
}
int main(int argc,char **argv) try {
    const bool es30=argc==3 && std::string_view(argv[2])=="--require-es30";
    if (argc!=2 && !es30) { std::fprintf(stderr,"usage: %s effect.json [--require-es30]\n",argv[0]); return 2; }
    gl_harness::CContext context; if (!context.valid()) return 77;
    GLint major=0,minor=0; glGetIntegerv(GL_MAJOR_VERSION,&major); glGetIntegerv(GL_MINOR_VERSION,&minor);
    if (es30 && (major!=3 || minor!=0)) return 77;
    run(argv[1],false); run(argv[1],true); return 0;
} catch (const std::exception &e) { std::fprintf(stderr,"Paper Resize replay: %s\n",e.what()); return 1; }
