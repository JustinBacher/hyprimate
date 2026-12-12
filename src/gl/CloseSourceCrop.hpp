#pragma once

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

#include <GLES3/gl32.h>

#include "gl/RawGlState.hpp"

namespace hyprimate::gl {
    // Geometry for isolating one native close snapshot rectangle. The crop is
    // the source expanded outward to integer texels (floor/ceil); the blit
    // copies only its intersection with the backing snapshot into the crop
    // image, at the matching crop-relative destination offset.
    struct CloseCropRect {
        double x = 0, y = 0, w = 0, h = 0;
        bool operator==(const CloseCropRect &) const = default;
    };

    struct CloseCropPlan {
        CloseCropRect crop{};
        GLint width = 0, height = 0;
        GLint source_left = 0, source_top = 0, source_right = 0, source_bottom = 0;
        GLint destination_left = 0, destination_top = 0, destination_right = 0,
              destination_bottom = 0;
        // The crop reaches outside the backing snapshot, so the destination
        // must be cleared to transparent before the visible intersection is
        // blitted over it.
        bool clear_first = false;
        bool operator==(const CloseCropPlan &) const = default;
    };

    // Fail-closed planning: non-finite or empty source, a backing snapshot
    // that is not a positive integral rectangle at the origin, an empty
    // intersection, or a crop beyond GLint texel range all yield no plan.
    [[nodiscard]] inline std::optional<CloseCropPlan> plan_close_crop(
        const CloseCropRect &source, const CloseCropRect &backing) noexcept {
        constexpr double MAX_COORD = static_cast<double>(std::numeric_limits<GLint>::max());
        if (!std::isfinite(source.x) || !std::isfinite(source.y) || !std::isfinite(source.w) ||
            !std::isfinite(source.h) || !(source.w > 0) || !(source.h > 0)) {
            return std::nullopt;
        }
        if (!std::isfinite(backing.x) || !std::isfinite(backing.y) || !std::isfinite(backing.w) ||
            !std::isfinite(backing.h) || backing.x != 0 || backing.y != 0 || !(backing.w > 0) ||
            !(backing.h > 0) || std::floor(backing.w) != backing.w ||
            std::floor(backing.h) != backing.h || backing.w > MAX_COORD || backing.h > MAX_COORD) {
            return std::nullopt;
        }
        const double crop_x = std::floor(source.x), crop_y = std::floor(source.y);
        const double crop_right = std::ceil(source.x + source.w),
                     crop_bottom = std::ceil(source.y + source.h);
        const double crop_w = crop_right - crop_x, crop_h = crop_bottom - crop_y;
        if (!(crop_w >= 1) || !(crop_h >= 1) || crop_w > MAX_COORD || crop_h > MAX_COORD ||
            std::fabs(crop_x) > MAX_COORD || std::fabs(crop_y) > MAX_COORD ||
            crop_right > MAX_COORD || crop_bottom > MAX_COORD) {
            return std::nullopt;
        }
        const double left = std::max(crop_x, backing.x), top = std::max(crop_y, backing.y);
        const double right = std::min(crop_right, backing.w),
                     bottom = std::min(crop_bottom, backing.h);
        if (!(right > left && bottom > top)) return std::nullopt;
        CloseCropPlan plan;
        plan.crop = {crop_x, crop_y, crop_w, crop_h};
        plan.width = static_cast<GLint>(crop_w);
        plan.height = static_cast<GLint>(crop_h);
        plan.source_left = static_cast<GLint>(left);
        plan.source_top = static_cast<GLint>(top);
        plan.source_right = static_cast<GLint>(right);
        plan.source_bottom = static_cast<GLint>(bottom);
        plan.destination_left = static_cast<GLint>(left - crop_x);
        plan.destination_top = static_cast<GLint>(top - crop_y);
        plan.destination_right = static_cast<GLint>(right - crop_x);
        plan.destination_bottom = static_cast<GLint>(bottom - crop_y);
        plan.clear_first = crop_x < backing.x || crop_y < backing.y || crop_right > backing.w ||
                           crop_bottom > backing.h;
        return plan;
    }

    namespace detail {
        // Establishes the error baseline for one scoped operation: discards
        // errors queued before the operation begins (by definition not errors
        // of this operation) so a later glGetError measures only this
        // operation. Bounded like the diagnostics snapshot drain: a context
        // that keeps reporting errors never yields a baseline, so the caller
        // fails closed instead of spinning. This is not a global swallow --
        // errors raised by the operation itself are queued after this drain
        // and are still observed by the caller's post-operation check.
        inline bool clear_preexisting_gl_errors() {
            int remaining = 16;
            while (remaining > 0 && glGetError() != GL_NO_ERROR) --remaining;
            return remaining > 0;
        }

        // The enclosing caller restores the compositor's own bindings itself,
        // so the nested clear must not update any host shadow to the temporary
        // destination.
        struct SCloseCropNoShadow {
            void forget_framebuffer(GLuint) const {
            }
            void sync(const SRawGlShadowState &) const {
            }
        };

        struct CloseCropBindings {
            GLint read = 0, draw = 0;
            bool scissor = false;
            CloseCropBindings() {
                glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
                glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
                scissor = glIsEnabled(GL_SCISSOR_TEST) != GL_FALSE;
                glDisable(GL_SCISSOR_TEST);
            }
            ~CloseCropBindings() {
                glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(read));
                glBindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(draw));
                if (scissor)
                    glEnable(GL_SCISSOR_TEST);
                else
                    glDisable(GL_SCISSOR_TEST);
            }
            CloseCropBindings(const CloseCropBindings &) = delete;
            CloseCropBindings &operator=(const CloseCropBindings &) = delete;
        };
    }  // namespace detail

    // The production clear+blit: clear the whole destination to transparent
    // when the crop reaches outside the backing snapshot, then blit exactly
    // the planned visible intersection from source_fbo into draw_fbo.
    // Fail closed: an inconsistent plan, a zero or incomplete framebuffer, or
    // any GL error from the clear/blit itself leaves the destination untouched
    // by any copy and returns false. Errors queued before entry are drained
    // as the baseline (see clear_preexisting_gl_errors) so an unrelated
    // earlier error cannot reject a valid crop, while framebuffer
    // completeness is still checked explicitly for both targets. Read/draw
    // bindings, the read buffer selection on the source, and scissor state
    // are restored on every path.
    [[nodiscard]] inline bool blit_close_crop(
        GLuint source_fbo, GLuint draw_fbo, const CloseCropPlan &plan) {
        if (!detail::clear_preexisting_gl_errors()) return false;
        const GLint source_width = plan.source_right - plan.source_left;
        const GLint source_height = plan.source_bottom - plan.source_top;
        if (source_fbo == 0 || draw_fbo == 0 || plan.width <= 0 || plan.height <= 0 ||
            source_width <= 0 || source_height <= 0 || plan.source_left < 0 ||
            plan.source_top < 0 || plan.destination_left < 0 || plan.destination_top < 0 ||
            plan.destination_right > plan.width || plan.destination_bottom > plan.height ||
            plan.destination_right - plan.destination_left != source_width ||
            plan.destination_bottom - plan.destination_top != source_height) {
            return false;
        }
        const detail::CloseCropBindings bindings;
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw_fbo);
        if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return false;
        glBindFramebuffer(GL_READ_FRAMEBUFFER, source_fbo);
        if (glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return false;
        GLint read_buffer = 0;
        glGetIntegerv(GL_READ_BUFFER, &read_buffer);
        bool success = true;
        if (plan.clear_first) {
            detail::SCloseCropNoShadow shadow;
            {
                const CRawGlState<1, detail::SCloseCropNoShadow> clear_guard{
                    {.viewport_width = plan.width,
                        .viewport_height = plan.height,
                        .framebuffer = draw_fbo},
                    shadow};
                constexpr GLfloat transparent[4]{};
                glClearBufferfv(GL_COLOR, 0, transparent);
            }
            success = glGetError() == GL_NO_ERROR;
        }
        if (success) {
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            glBlitFramebuffer(plan.source_left,
                plan.source_top,
                plan.source_right,
                plan.source_bottom,
                plan.destination_left,
                plan.destination_top,
                plan.destination_right,
                plan.destination_bottom,
                GL_COLOR_BUFFER_BIT,
                GL_NEAREST);
            glReadBuffer(static_cast<GLenum>(read_buffer));
            success = glGetError() == GL_NO_ERROR;
        }
        return success;
    }
}  // namespace hyprimate::gl
