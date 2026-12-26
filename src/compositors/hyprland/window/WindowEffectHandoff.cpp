#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/Texture.hpp>
#include <hyprland/src/render/gl/GLFramebuffer.hpp>

#include "WindowEffectHandoff.hpp"
#include "compositors/hyprland/gl/NativeFramebuffer.hpp"
#include "compositors/hyprland/gl/NativeResource.hpp"
#include "compositors/hyprland/gl/RawGlBracket.hpp"
#include "compositors/hyprland/shader/HyprShaderTarget.hpp"
#include "gl/GlScopes.hpp"

using namespace hyprimate;
using namespace hyprimate::animation;

namespace {
    constexpr std::uint64_t MAX_BYTES = 64ULL << 20U;
    // An older image no longer shows where the window is.
    constexpr std::chrono::milliseconds MAX_AGE{100};

    GLuint framebuffer_id(const CWindowEffectHandoff::Image &image) {
        auto *framebuffer = dynamic_cast<Render::GL::CGLFramebuffer *>(image.get());
        return framebuffer && image->isAllocated() ? framebuffer->getFBID() : 0;
    }
    GLuint texture_id(const CWindowEffectHandoff::Image &image) {
        const auto texture = image ? image->getTexture() : nullptr;
        return texture ? texture->m_texID : 0;
    }
    std::array<GLint, 4> pixels(const Box &box) {
        return {static_cast<GLint>(box.x),
            static_cast<GLint>(box.y),
            static_cast<GLint>(box.w),
            static_cast<GLint>(box.h)};
    }
    Box intersection(const Box &a, const Box &b) {
        const double x = std::max(a.x, b.x), y = std::max(a.y, b.y);
        return {.x = x,
            .y = y,
            .w = std::max(0.0, std::min(a.x + a.w, b.x + b.w) - x),
            .h = std::max(0.0, std::min(a.y + a.h, b.y + b.h) - y)};
    }
    std::uint64_t image_bytes(const CWindowEffectHandoff::Image &image) {
        if (!image) return 0;
        return static_cast<std::uint64_t>(image->m_size.x * image->m_size.y) *
               shader::hyprland::drm_bytes_per_pixel(image->m_drmFormat);
    }
}  // namespace

void CWindowEffectHandoff::Shown::drop() noexcept {
    gl::release_native(layer.color, owner);
    gl::release_native(layer.matte, owner);
    layer = {};
    owner.reset();
    reusable = false;
}

void CWindowEffectHandoff::Entry::drop_outgoing() noexcept {
    outgoing.drop();
    incoming.reset();
    started.reset();
}

bool CWindowEffectHandoff::Entry::expired(Clock::time_point now) const noexcept {
    return started ? now - *started >= gl::WINDOW_HANDOFF_BLEND
                   : now - staged >= gl::WINDOW_HANDOFF_PENDING;
}

CWindowEffectHandoff::~CWindowEffectHandoff() {
    clear();
    const gl::ScopedCompositorContext context{m_mix_owner};
    m_mix.reset(static_cast<bool>(context));
}

CWindowEffectHandoff::Output CWindowEffectHandoff::output_of(
    const PHLMONITOR &monitor, MonitorId id) {
    return {.monitor = id,
        .scale = monitor->m_scale,
        .transform = static_cast<std::uint32_t>(monitor->m_transform),
        .width = monitor->m_transformedSize.x,
        .height = monitor->m_transformedSize.y};
}

void CWindowEffectHandoff::enable(bool enabled) noexcept {
    m_enabled = enabled;
    if (!enabled) clear();
}

void CWindowEffectHandoff::clear() noexcept {
    for (auto &entry : m_entries) {
        entry.shown.drop();
        entry.drop_outgoing();
    }
    m_entries.clear();
}

CWindowEffectHandoff::Entry *CWindowEffectHandoff::find(WindowId window) noexcept {
    const auto found = std::ranges::find(m_entries, window, &Entry::window);
    return found == m_entries.end() ? nullptr : &*found;
}

const CWindowEffectHandoff::Entry *CWindowEffectHandoff::find_incoming(
    Handle handle) const noexcept {
    const auto found = std::ranges::find_if(
        m_entries, [&](const Entry &entry) { return entry.incoming == handle; });
    return found == m_entries.end() ? nullptr : &*found;
}

void CWindowEffectHandoff::stage(WindowId window, Handle outgoing) noexcept {
    auto *entry = find(window);
    if (!entry) return;
    entry->drop_outgoing();
    const auto now = Clock::now();
    auto &shown = entry->shown;
    if (shown.layer.color && shown.reusable && shown.handle == outgoing &&
        now - shown.time <= MAX_AGE) {
        entry->outgoing = std::exchange(shown, {});
        entry->staged = now;
    } else
        shown.drop();
}

void CWindowEffectHandoff::finish(WindowId window, std::optional<Handle> incoming) noexcept {
    auto *entry = find(window);
    if (!entry) return;
    if (incoming && entry->outgoing.layer.color)
        entry->incoming = incoming;
    else
        entry->drop_outgoing();
}

void CWindowEffectHandoff::release(Handle handle) noexcept {
    for (auto &entry : m_entries) {
        if (entry.shown.handle == handle) entry.shown.drop();
        if (entry.incoming == handle) entry.drop_outgoing();
    }
    std::erase_if(m_entries,
        [](const Entry &entry) { return !entry.shown.layer.color && !entry.outgoing.layer.color; });
}

void CWindowEffectHandoff::forget(WindowId window) noexcept {
    if (auto *entry = find(window)) {
        entry->shown.drop();
        entry->drop_outgoing();
    }
}

void CWindowEffectHandoff::damage(const PHLMONITOR &monitor, MonitorId id) {
    if (!monitor || m_entries.empty()) return;
    const auto now = Clock::now();
    for (auto &entry : m_entries) {
        if (!entry.outgoing.layer.color || entry.outgoing.output.monitor != id) continue;
        const auto &box = entry.outgoing.layer.box;
        monitor->addDamage(CBox{box.x, box.y, box.w, box.h});
        if (entry.expired(now))
            entry.drop_outgoing();
        else
            monitor->scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_ANIMATION);
    }
}

const CWindowEffectHandoff::Layer *CWindowEffectHandoff::outgoing(Handle incoming) const noexcept {
    const auto *entry = find_incoming(incoming);
    return entry && entry->outgoing.layer.color && !entry->expired(Clock::now())
               ? &entry->outgoing.layer
               : nullptr;
}

const CWindowEffectHandoff::Layer *CWindowEffectHandoff::outgoing(
    Handle incoming, const Output &output) const noexcept {
    const auto *entry = find_incoming(incoming);
    return entry && entry->outgoing.output == output ? outgoing(incoming) : nullptr;
}

std::uint64_t CWindowEffectHandoff::bytes() const noexcept {
    std::uint64_t total = 0;
    for (const auto &entry : m_entries)
        for (const auto *shown : {&entry.shown, &entry.outgoing})
            total += image_bytes(shown->layer.color) + image_bytes(shown->layer.matte);
    return total;
}

bool CWindowEffectHandoff::fit(
    Shown &shown, Image &image, const Box &box, const Image &like) const {
    if (image && gl::native_current(image) && image->m_size == Vector2D{box.w, box.h} &&
        shader::hyprland::same_encoding(image, like))
        return true;
    gl::release_native(image, shown.owner);
    const auto size = shader::hyprland::extent(box.w, box.h);
    if (!size || !shown.owner.ensure_current()) return false;
    const auto format = shader::hyprland::alpha_format(like->m_drmFormat);
    const auto added =
        std::uint64_t{size->width} * size->height * shader::hyprland::drm_bytes_per_pixel(format);
    if (bytes() + added > MAX_BYTES) return false;
    image = gl::retain_native(g_pHyprRenderer->createFB("hyprimate effect handoff"));
    if (!image ||
        !gl::allocate_framebuffer(
            *image, static_cast<int>(size->width), static_cast<int>(size->height), format)) {
        gl::release_native(image, shown.owner);
        return false;
    }
    image->setImageDescription(like->imageDescription());
    return true;
}

bool CWindowEffectHandoff::copy(
    const Image &from, const Box &from_area, const Image &to, const Box &to_area) {
    const auto source = framebuffer_id(from), target = framebuffer_id(to);
    if (!source || !target || source == target) return false;
    const auto a = pixels(from_area), b = pixels(to_area);
    gl::detail::SHyprlandRawGlShadow shadow;
    const gl::FramebufferScissorScope framebuffers{shadow, source, target};
    const gl::ReadBufferScope read;
    glBlitFramebuffer(a[0],
        a[1],
        a[0] + a[2],
        a[1] + a[3],
        b[0],
        b[1],
        b[0] + b[2],
        b[1] + b[3],
        GL_COLOR_BUFFER_BIT,
        GL_NEAREST);
    return true;
}

bool CWindowEffectHandoff::blend(const Image &from,
    const Box &from_box,
    const Image &to,
    const Box &to_box,
    float opacity,
    float weight,
    const Image &target,
    const Box &box) {
    const gl::CurrentCompositorContext current;
    if (!current) return false;
    if (!m_mix_owner.ensure_current(current)) {
        // Names from a replaced backend must not be deleted in the new context.
        m_mix.reset(false);
        m_mix_owner.reset();
        if (!m_mix_owner.ensure_current(current)) return false;
    }
    const auto framebuffer = framebuffer_id(target);
    const auto area = pixels(box);
    return framebuffer &&
           m_mix.draw<gl::CRawGlBracket<2>>({.texture = texture_id(from), .box = pixels(from_box)},
               {.texture = texture_id(to), .box = pixels(to_box), .opacity = opacity},
               {area[0], area[1]},
               weight,
               {.viewport_width = area[2], .viewport_height = area[3], .framebuffer = framebuffer});
}

std::optional<CWindowEffectHandoff::Layer> CWindowEffectHandoff::mix(Handle incoming,
    const Output &output,
    const Layer &layer,
    const Box &box,
    float opacity,
    bool drawn,
    bool reusable) {
    if (!outgoing(incoming, output)) return std::nullopt;
    const auto found = std::ranges::find_if(
        m_entries, [&](const Entry &entry) { return entry.incoming == incoming; });
    auto &entry = *found;
    const auto &from = entry.outgoing.layer;
    auto &shown = entry.shown;
    const auto now = Clock::now();
    const bool ready = gl::native_current(from.color) &&
                       (!from.matte || gl::native_current(from.matte)) &&
                       shader::hyprland::same_encoding(from.color, layer.color) &&
                       fit(shown, shown.layer.color, box, layer.color) &&
                       (!layer.matte || fit(shown, shown.layer.matte, box, layer.matte));
    if (drawn && !entry.started) entry.started = now;
    // The first drawn image already contributes a little.
    const float weight = drawn ? gl::window_handoff_weight(std::max<Clock::duration>(
                                     now - *entry.started, std::chrono::milliseconds{1}))
                               : 0;
    if (!ready ||
        !blend(from.color,
            from.box,
            layer.color,
            layer.box,
            opacity,
            weight,
            shown.layer.color,
            box) ||
        // An effect without a matte had no blur behind it.
        (layer.matte && !blend(from.matte,
                            from.box,
                            layer.matte,
                            layer.box,
                            opacity,
                            weight,
                            shown.layer.matte,
                            box))) {
        // damage() repaints the outgoing image's place once it has expired.
        entry.staged = {};
        entry.started = Clock::time_point{};
        shown.drop();
        return std::nullopt;
    }
    if (!layer.matte) gl::release_native(shown.layer.matte, shown.owner);
    shown.handle = incoming;
    shown.output = output;
    shown.layer.box = box;
    shown.time = now;
    shown.reusable = reusable;
    return shown.layer;
}

void CWindowEffectHandoff::show(
    WindowId window, Handle handle, const Output &output, const Layer &layer) {
    if (!m_enabled || !layer.color) return;
    auto *entry = find(window);
    if (!entry) entry = &m_entries.emplace_back(Entry{.window = window});
    auto &shown = entry->shown;
    const Box area = intersection(layer.box, {0, 0, output.width, output.height});
    const Box source{area.x - layer.box.x, area.y - layer.box.y, area.w, area.h};
    const Box target{0, 0, area.w, area.h};
    if (!is_usable(area) || !fit(shown, shown.layer.color, area, layer.color) ||
        !copy(layer.color, source, shown.layer.color, target) ||
        (layer.matte && (!fit(shown, shown.layer.matte, area, layer.matte) ||
                            !copy(layer.matte, source, shown.layer.matte, target)))) {
        shown.drop();
        return;
    }
    if (!layer.matte) gl::release_native(shown.layer.matte, shown.owner);
    shown.handle = handle;
    shown.output = output;
    shown.layer.box = area;
    shown.time = Clock::now();
    shown.reusable = true;
}
