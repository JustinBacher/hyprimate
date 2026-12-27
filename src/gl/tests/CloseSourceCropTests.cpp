#include <array>
#include <cstdint>
#include <limits>
#include <vector>

#include "Check.hpp"
#include "GlHarness.hpp"
#include "gl/CloseSourceCrop.hpp"

namespace {
    using hyprimate::gl::CloseCropPlan;
    using hyprimate::gl::CloseCropRect;
    using Pixel = std::array<std::uint8_t, 4>;
    constexpr Pixel DIRTY{200, 201, 202, 203};
    using PixelU = std::array<std::uint32_t, 4>;
    constexpr PixelU UINT_FILL{200, 201, 202, 203};
    constexpr Pixel TRANSPARENT{0, 0, 0, 0};
    constexpr CloseCropRect BACKING{0, 0, 6, 5};

    // Every texel distinct and unlike both the dirty fill and transparent.
    Pixel source_pixel(GLint x, GLint y) {
        return {static_cast<std::uint8_t>(17 + x * 37),
            static_cast<std::uint8_t>(19 + y * 41),
            static_cast<std::uint8_t>(23 + (x + y) * 13),
            255};
    }

    struct Target {
        GLuint texture = 0, framebuffer = 0;
        GLint width = 0, height = 0;
        ~Target() {
            if (framebuffer) glDeleteFramebuffers(1, &framebuffer);
            if (texture) glDeleteTextures(1, &texture);
        }
        Target(Target &&other) noexcept
            : texture(other.texture),
              framebuffer(other.framebuffer),
              width(other.width),
              height(other.height) {
            other.texture = 0;
            other.framebuffer = 0;
        }
        Target &operator=(Target &&) = delete;
        Target(const Target &) = delete;
        Target &operator=(const Target &) = delete;
        Target() = default;
    };

    Target make_target(GLint width, GLint height, const std::vector<Pixel> &pixels) {
        Target target;
        target.width = width;
        target.height = height;
        glGenTextures(1, &target.texture);
        glGenFramebuffers(1, &target.framebuffer);
        glBindTexture(GL_TEXTURE_2D, target.texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(
            GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target.framebuffer);
        glFramebufferTexture2D(
            GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target.texture, 0);
        return target;
    }

    std::vector<Pixel> filled(GLint width, GLint height, Pixel pixel) {
        return std::vector<Pixel>(static_cast<std::size_t>(width * height), pixel);
    }

    std::vector<PixelU> filled_u32(GLint width, GLint height, PixelU pixel) {
        return std::vector<PixelU>(static_cast<std::size_t>(width * height), pixel);
    }

    // A GL_RGBA32UI (unsigned-integer) counterpart of make_target, attached
    // at COLOR_ATTACHMENT0. Such a framebuffer is complete in GLES3, but an
    // unsigned-normalized source blitted into it crosses component classes.
    Target make_integer_target(GLint width, GLint height, const std::vector<PixelU> &pixels) {
        Target target;
        target.width = width;
        target.height = height;
        glGenTextures(1, &target.texture);
        glGenFramebuffers(1, &target.framebuffer);
        glBindTexture(GL_TEXTURE_2D, target.texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D,
            0,
            GL_RGBA32UI,
            width,
            height,
            0,
            GL_RGBA_INTEGER,
            GL_UNSIGNED_INT,
            pixels.data());
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target.framebuffer);
        glFramebufferTexture2D(
            GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target.texture, 0);
        return target;
    }

    std::vector<Pixel> source_pixels(GLint width, GLint height) {
        std::vector<Pixel> pixels;
        for (GLint y = 0; y < height; ++y)
            for (GLint x = 0; x < width; ++x) pixels.push_back(source_pixel(x, y));
        return pixels;
    }

    std::vector<Pixel> read_target(const Target &target) {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, target.framebuffer);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glDisable(GL_SCISSOR_TEST);
        std::vector<Pixel> pixels(static_cast<std::size_t>(target.width * target.height));
        glReadPixels(0, 0, target.width, target.height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        return pixels;
    }

    std::vector<PixelU> read_integer_target(const Target &target) {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, target.framebuffer);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glDisable(GL_SCISSOR_TEST);
        std::vector<PixelU> pixels(static_cast<std::size_t>(target.width * target.height));
        glReadPixels(
            0, 0, target.width, target.height, GL_RGBA_INTEGER, GL_UNSIGNED_INT, pixels.data());
        return pixels;
    }

    GLint integer(GLenum name) {
        GLint value = 0;
        glGetIntegerv(name, &value);
        return value;
    }

    void check_plan(const CloseCropRect &source, const CloseCropPlan &expected) {
        const auto plan = hyprimate::gl::plan_close_crop(source, BACKING);
        CHECK(plan.has_value());
        if (plan) CHECK(*plan == expected);
    }

    void plan_geometry() {
        // Negative fractional offsets expand outward: -2.2/-1.7 floor to -3/-2
        // and the far edges ceil to 3/3, so the visible 3x3 intersection lands
        // at destination offset (3,2) in a 6x5 crop that must be cleared.
        check_plan({-2.2, -1.7, 5.0, 4.0},
            CloseCropPlan{{-3, -2, 6, 5}, 6, 5, 0, 0, 3, 3, 3, 2, 6, 5, true});
        // Positive fractional offsets past the right/bottom backing edges.
        check_plan(
            {4.6, 3.4, 4.0, 3.0}, CloseCropPlan{{4, 3, 5, 4}, 5, 4, 4, 3, 6, 5, 0, 0, 2, 2, true});
        // Fully interior fractional source: floor/ceil expansion, no clear.
        check_plan(
            {1.2, 0.8, 3.0, 2.0}, CloseCropPlan{{1, 0, 4, 3}, 4, 3, 1, 0, 5, 3, 0, 0, 4, 3, false});
        // Exact full-backing source.
        check_plan({0, 0, 6, 5}, CloseCropPlan{{0, 0, 6, 5}, 6, 5, 0, 0, 6, 5, 0, 0, 6, 5, false});
        // Fail closed.
        CHECK(!hyprimate::gl::plan_close_crop({10, 0, 2, 2}, BACKING));
        CHECK(!hyprimate::gl::plan_close_crop({-5, 0, 2, 2}, BACKING));
        CHECK(!hyprimate::gl::plan_close_crop({0, 0, 0, 2}, BACKING));
        CHECK(!hyprimate::gl::plan_close_crop(
            {std::numeric_limits<double>::quiet_NaN(), 0, 2, 2}, BACKING));
        CHECK(!hyprimate::gl::plan_close_crop({0, 0, 2, 2}, {1, 0, 6, 5}));
        CHECK(!hyprimate::gl::plan_close_crop({0, 0, 2, 2}, {0, 0, 6.5, 5}));
    }

    // Runs the production blit from the 6x5 backing into a dirty destination
    // under hostile caller state, then requires every destination texel to be
    // exact: copied source pixels inside the intersection, transparent outside
    // it when cleared, the untouched dirty fill when not.
    void blit_case(const CloseCropRect &source) {
        const auto plan = hyprimate::gl::plan_close_crop(source, BACKING);
        CHECK(plan.has_value());
        if (!plan) return;
        const Target backing = make_target(6, 5, source_pixels(6, 5));
        const Target destination =
            make_target(plan->width, plan->height, filled(plan->width, plan->height, DIRTY));
        CHECK(glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        std::array<GLuint, 2> sentinels{};
        glGenFramebuffers(2, sentinels.data());
        glBindFramebuffer(GL_READ_FRAMEBUFFER, sentinels[0]);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, sentinels[1]);
        glViewport(1, 2, 3, 4);
        glEnable(GL_SCISSOR_TEST);
        glScissor(0, 0, 1, 1);
        CHECK(glGetError() == GL_NO_ERROR);
        CHECK(hyprimate::gl::blit_close_crop(backing.framebuffer, destination.framebuffer, *plan));
        CHECK(static_cast<GLuint>(integer(GL_READ_FRAMEBUFFER_BINDING)) == sentinels[0]);
        CHECK(static_cast<GLuint>(integer(GL_DRAW_FRAMEBUFFER_BINDING)) == sentinels[1]);
        std::array<GLint, 4> viewport{};
        glGetIntegerv(GL_VIEWPORT, viewport.data());
        CHECK((viewport == std::array<GLint, 4>{1, 2, 3, 4}));
        CHECK(glIsEnabled(GL_SCISSOR_TEST) == GL_TRUE);
        std::array<GLint, 4> scissor{};
        glGetIntegerv(GL_SCISSOR_BOX, scissor.data());
        CHECK((scissor == std::array<GLint, 4>{0, 0, 1, 1}));
        CHECK(glGetError() == GL_NO_ERROR);
        const std::vector<Pixel> actual = read_target(destination);
        CHECK(actual.size() == static_cast<std::size_t>(plan->width * plan->height));
        for (GLint y = 0; y < plan->height; ++y) {
            for (GLint x = 0; x < plan->width; ++x) {
                const bool inside = x >= plan->destination_left && x < plan->destination_right &&
                                    y >= plan->destination_top && y < plan->destination_bottom;
                const Pixel expected =
                    inside ? source_pixel(plan->source_left + (x - plan->destination_left),
                                 plan->source_top + (y - plan->destination_top))
                           : (plan->clear_first ? TRANSPARENT : DIRTY);
                CHECK(actual[static_cast<std::size_t>(y * plan->width + x)] == expected);
            }
        }
        glDeleteFramebuffers(2, sentinels.data());
        glDisable(GL_SCISSOR_TEST);
    }

    // A clear_first plan must still produce transparent texels outside the
    // intersection and copy the source inside it when the caller has
    // rasterizer discard enabled and every color-mask component disabled:
    // neither must suppress the clear, and the caller's rasterizer-discard
    // and color-mask state must be restored afterwards, along with the
    // framebuffer bindings, viewport, and scissor state.
    void clear_first_case() {
        const auto plan = hyprimate::gl::plan_close_crop({-2.2, -1.7, 5.0, 4.0}, BACKING);
        CHECK(plan.has_value());
        if (!plan) return;
        CHECK(plan->clear_first);
        const Target backing = make_target(6, 5, source_pixels(6, 5));
        const Target destination =
            make_target(plan->width, plan->height, filled(plan->width, plan->height, DIRTY));
        CHECK(glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
        std::array<GLuint, 2> sentinels{};
        glGenFramebuffers(2, sentinels.data());
        glBindFramebuffer(GL_READ_FRAMEBUFFER, sentinels[0]);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, sentinels[1]);
        glViewport(1, 2, 3, 4);
        glEnable(GL_SCISSOR_TEST);
        glScissor(0, 0, 1, 1);
        glEnable(GL_RASTERIZER_DISCARD);
        glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        CHECK(glGetError() == GL_NO_ERROR);
        CHECK(hyprimate::gl::blit_close_crop(backing.framebuffer, destination.framebuffer, *plan));
        CHECK(static_cast<GLuint>(integer(GL_READ_FRAMEBUFFER_BINDING)) == sentinels[0]);
        CHECK(static_cast<GLuint>(integer(GL_DRAW_FRAMEBUFFER_BINDING)) == sentinels[1]);
        std::array<GLint, 4> viewport{};
        glGetIntegerv(GL_VIEWPORT, viewport.data());
        CHECK((viewport == std::array<GLint, 4>{1, 2, 3, 4}));
        CHECK(glIsEnabled(GL_SCISSOR_TEST) == GL_TRUE);
        std::array<GLint, 4> scissor{};
        glGetIntegerv(GL_SCISSOR_BOX, scissor.data());
        CHECK((scissor == std::array<GLint, 4>{0, 0, 1, 1}));
        CHECK(glIsEnabled(GL_RASTERIZER_DISCARD) == GL_TRUE);
        std::array<GLboolean, 4> color_mask{};
        glGetBooleanv(GL_COLOR_WRITEMASK, color_mask.data());
        CHECK((color_mask == std::array<GLboolean, 4>{GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE}));
        CHECK(glGetError() == GL_NO_ERROR);
        const std::vector<Pixel> actual = read_target(destination);
        CHECK(actual.size() == static_cast<std::size_t>(plan->width * plan->height));
        for (GLint y = 0; y < plan->height; ++y) {
            for (GLint x = 0; x < plan->width; ++x) {
                const bool inside = x >= plan->destination_left && x < plan->destination_right &&
                                    y >= plan->destination_top && y < plan->destination_bottom;
                const Pixel expected =
                    inside ? source_pixel(plan->source_left + (x - plan->destination_left),
                                 plan->source_top + (y - plan->destination_top))
                           : TRANSPARENT;
                CHECK(actual[static_cast<std::size_t>(y * plan->width + x)] == expected);
            }
        }
        glDeleteFramebuffers(2, sentinels.data());
        glDisable(GL_RASTERIZER_DISCARD);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDisable(GL_SCISSOR_TEST);
    }

    void fail_closed_cases() {
        const auto plan = hyprimate::gl::plan_close_crop({1.2, 0.8, 3.0, 2.0}, BACKING);
        CHECK(plan.has_value());
        if (!plan) return;
        const Target backing = make_target(6, 5, source_pixels(6, 5));
        const Target destination =
            make_target(plan->width, plan->height, filled(plan->width, plan->height, DIRTY));
        const std::vector<Pixel> dirty = filled(plan->width, plan->height, DIRTY);
        // Zero framebuffers and an inconsistent plan copy nothing.
        CHECK(!hyprimate::gl::blit_close_crop(0, destination.framebuffer, *plan));
        CHECK(!hyprimate::gl::blit_close_crop(backing.framebuffer, 0, *plan));
        CloseCropPlan tampered = *plan;
        tampered.destination_right += 1;
        CHECK(!hyprimate::gl::blit_close_crop(
            backing.framebuffer, destination.framebuffer, tampered));
        CHECK(read_target(destination) == dirty);
        // An incomplete destination framebuffer is rejected and bindings restored.
        GLuint incomplete = 0;
        glGenFramebuffers(1, &incomplete);
        std::array<GLuint, 2> sentinels{};
        glGenFramebuffers(2, sentinels.data());
        glBindFramebuffer(GL_READ_FRAMEBUFFER, sentinels[0]);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, sentinels[1]);
        CHECK(!hyprimate::gl::blit_close_crop(backing.framebuffer, incomplete, *plan));
        CHECK(static_cast<GLuint>(integer(GL_READ_FRAMEBUFFER_BINDING)) == sentinels[0]);
        CHECK(static_cast<GLuint>(integer(GL_DRAW_FRAMEBUFFER_BINDING)) == sentinels[1]);
        glDeleteFramebuffers(2, sentinels.data());
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDeleteFramebuffers(1, &incomplete);
        // A pre-existing GL error is an unrelated earlier operation's, not
        // this crop's: it establishes no baseline failure. The blit drains
        // it at entry, then succeeds exactly -- destination texels are the
        // source pixels inside the intersection and the dirty fill outside
        // it (this plan does not clear). Two injections prove the drain
        // loops rather than popping a single error.
        glEnable(GL_TEXTURE_2D);  // Invalid capability in GLES, independent of object naming.
        glEnable(GL_TEXTURE_2D);
        CHECK(hyprimate::gl::blit_close_crop(backing.framebuffer, destination.framebuffer, *plan));
        CHECK(glGetError() == GL_NO_ERROR);
        {
            const std::vector<Pixel> actual = read_target(destination);
            CHECK(actual.size() == static_cast<std::size_t>(plan->width * plan->height));
            for (GLint y = 0; y < plan->height; ++y) {
                for (GLint x = 0; x < plan->width; ++x) {
                    const bool inside = x >= plan->destination_left &&
                                        x < plan->destination_right && y >= plan->destination_top &&
                                        y < plan->destination_bottom;
                    const Pixel expected =
                        inside ? source_pixel(plan->source_left + (x - plan->destination_left),
                                     plan->source_top + (y - plan->destination_top))
                               : (plan->clear_first ? TRANSPARENT : DIRTY);
                    CHECK(actual[static_cast<std::size_t>(y * plan->width + x)] == expected);
                }
            }
        }
        // Own-operation errors are not stale and must still reject. The
        // source (RGBA8) and destination (RGBA32UI) are each individually
        // framebuffer-complete and the plan is valid, so neither the CPU
        // validation nor the explicit completeness checks can reject this
        // call: only glBlitFramebuffer itself can, because the two color
        // attachments are in different component classes (unsigned
        // normalized vs unsigned integer), which production detects via a
        // nonzero GL error rather than a specific enum. A source attached
        // only at COLOR_ATTACHMENT1 cannot prove this (Mesa accepts that
        // blit), so the invalidity is probed directly first (asserting
        // only a nonzero error), then through the production wrapper,
        // which must copy nothing.
        {
            const Target integerDestination = make_integer_target(
                plan->width, plan->height, filled_u32(plan->width, plan->height, UINT_FILL));
            const std::vector<PixelU> integerDirty =
                filled_u32(plan->width, plan->height, UINT_FILL);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, backing.framebuffer);
            CHECK(glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, integerDestination.framebuffer);
            CHECK(glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            glBlitFramebuffer(plan->source_left,
                plan->source_top,
                plan->source_right,
                plan->source_bottom,
                plan->destination_left,
                plan->destination_top,
                plan->destination_right,
                plan->destination_bottom,
                GL_COLOR_BUFFER_BIT,
                GL_NEAREST);
            CHECK(glGetError() != GL_NO_ERROR);
            CHECK(read_integer_target(integerDestination) == integerDirty);
            CHECK(!hyprimate::gl::blit_close_crop(
                backing.framebuffer, integerDestination.framebuffer, *plan));
            CHECK(read_integer_target(integerDestination) == integerDirty);
            CHECK(glGetError() == GL_NO_ERROR);
        }
        // The drain is a baseline, not a global swallow: with a pre-existing
        // error present an incomplete destination is still rejected by its
        // explicit framebuffer-status check, and nothing is copied.
        GLuint incomplete2 = 0;
        glGenFramebuffers(1, &incomplete2);
        glEnable(GL_TEXTURE_2D);
        CHECK(!hyprimate::gl::blit_close_crop(backing.framebuffer, incomplete2, *plan));
        CHECK(glGetError() == GL_NO_ERROR);
        glDeleteFramebuffers(1, &incomplete2);
        // Likewise a tampered plan is still rejected on CPU validation even
        // with a pre-existing error queued; the entry baseline drains that
        // injection first, so the queue is clean afterwards.
        glEnable(GL_TEXTURE_2D);
        CHECK(!hyprimate::gl::blit_close_crop(
            backing.framebuffer, destination.framebuffer, tampered));
        CHECK(glGetError() == GL_NO_ERROR);
    }
}  // namespace

int main() {
    const gl_harness::CContext context{16, 16};
    if (!context.valid()) {
        return 77;
    }
    plan_geometry();
    blit_case({-2.2, -1.7, 5.0, 4.0});
    blit_case({4.6, 3.4, 4.0, 3.0});
    blit_case({1.2, 0.8, 3.0, 2.0});
    blit_case({2, 1, 2, 2});
    blit_case({0, 0, 6, 5});
    clear_first_case();
    fail_closed_cases();
    return g_failures == 0 ? 0 : 1;
}
