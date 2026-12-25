#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <vector>

#include <hyprland/src/desktop/DesktopTypes.hpp>
#include <hyprland/src/render/Framebuffer.hpp>

#include "compositors/hyprland/gl/CompositorContext.hpp"
#include "gl/WindowLayerMix.hpp"
#include "window/WindowAnimationPort.hpp"

// Blends from the last image of one effect to the first images of the next when they take
// over from each other in one window. Images are private copies, only ever shown on the
// output they were made for, and never reach a capture or an effect's input.
class CWindowEffectHandoff {
  public:
    using Image = SP<Render::IFramebuffer>;
    using Clock = std::chrono::steady_clock;
    // Row zero is the top. The box is in the output's transformed pixels.
    struct Layer {
        Image color, matte;
        hyprimate::Box box{};
    };
    struct Output {
        hyprimate::animation::MonitorId monitor = 0;
        double scale = 0;
        std::uint32_t transform = 0;
        double width = 0, height = 0;
        bool operator==(const Output &) const = default;
    };

    CWindowEffectHandoff() = default;
    ~CWindowEffectHandoff();
    CWindowEffectHandoff(const CWindowEffectHandoff &) = delete;
    CWindowEffectHandoff &operator=(const CWindowEffectHandoff &) = delete;
    CWindowEffectHandoff(CWindowEffectHandoff &&) = delete;
    CWindowEffectHandoff &operator=(CWindowEffectHandoff &&) = delete;

    [[nodiscard]] static Output output_of(
        const PHLMONITOR &monitor, hyprimate::animation::MonitorId id);

    // Nothing is copied unless the user mixes effects.
    void enable(bool enabled) noexcept;
    [[nodiscard]] bool enabled() const noexcept {
        return m_enabled;
    }

    // The outgoing effect is about to end; its last image waits for finish().
    void stage(
        hyprimate::animation::WindowId window, hyprimate::animation::Handle outgoing) noexcept;
    // Without an incoming effect the image is dropped.
    void finish(hyprimate::animation::WindowId window,
        std::optional<hyprimate::animation::Handle> incoming) noexcept;
    void release(hyprimate::animation::Handle handle) noexcept;
    void forget(hyprimate::animation::WindowId window) noexcept;
    void clear() noexcept;

    // Once per output frame, before drawing: repaints where outgoing images are or just were.
    void damage(const PHLMONITOR &monitor, hyprimate::animation::MonitorId id);

    // The outgoing image to blend from or, until the incoming effect draws, to keep showing.
    [[nodiscard]] const Layer *outgoing(hyprimate::animation::Handle incoming) const noexcept;
    [[nodiscard]] const Layer *outgoing(
        hyprimate::animation::Handle incoming, const Output &output) const noexcept;

    // Covers box. The first drawn incoming image starts the blend. The result is valid until
    // the window's next image.
    [[nodiscard]] std::optional<Layer> mix(hyprimate::animation::Handle incoming,
        const Output &output,
        const Layer &layer,
        const hyprimate::Box &box,
        float opacity,
        bool drawn,
        bool reusable);
    // Remembers an unblended image of a mapped window.
    void show(hyprimate::animation::WindowId window,
        hyprimate::animation::Handle handle,
        const Output &output,
        const Layer &layer);

    static bool copy(const Image &from,
        const hyprimate::Box &from_area,
        const Image &to,
        const hyprimate::Box &to_area);

  private:
    struct Shown {
        hyprimate::animation::Handle handle{};
        Output output;
        Layer layer;
        hyprimate::gl::CompositorContextOwner owner;
        Clock::time_point time;
        bool reusable = false;
        void drop() noexcept;
    };
    struct Entry {
        hyprimate::animation::WindowId window = 0;
        Shown shown, outgoing;
        std::optional<hyprimate::animation::Handle> incoming;
        Clock::time_point staged;
        std::optional<Clock::time_point> started;
        void drop_outgoing() noexcept;
        [[nodiscard]] bool expired(Clock::time_point now) const noexcept;
    };
    [[nodiscard]] Entry *find(hyprimate::animation::WindowId window) noexcept;
    [[nodiscard]] const Entry *find_incoming(hyprimate::animation::Handle handle) const noexcept;
    [[nodiscard]] std::uint64_t bytes() const noexcept;
    [[nodiscard]] bool fit(
        Shown &shown, Image &image, const hyprimate::Box &box, const Image &like) const;
    [[nodiscard]] bool blend(const Image &from,
        const hyprimate::Box &from_box,
        const Image &to,
        const hyprimate::Box &to_box,
        float opacity,
        float weight,
        const Image &target,
        const hyprimate::Box &box);

    std::vector<Entry> m_entries;
    hyprimate::gl::WindowLayerMix m_mix;
    hyprimate::gl::CompositorContextOwner m_mix_owner;
    bool m_enabled = false;
};
