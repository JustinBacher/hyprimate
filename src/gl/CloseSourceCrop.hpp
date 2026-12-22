#pragma once

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

#include <GLES3/gl3.h>

#include "gl/GlScopes.hpp"
#include "gl/Storage.hpp"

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
        constexpr double maxCoord = static_cast<double>(std::numeric_limits<GLint>::max());
        if (!std::isfinite(source.x) || !std::isfinite(source.y) || !std::isfinite(source.w) ||
            !std::isfinite(source.h) || !(source.w > 0) || !(source.h > 0)) {
            return std::nullopt;
        }
        if (!std::isfinite(backing.x) || !std::isfinite(backing.y) || !std::isfinite(backing.w) ||
            !std::isfinite(backing.h) || backing.x != 0 || backing.y != 0 || !(backing.w > 0) ||
            !(backing.h > 0) || std::floor(backing.w) != backing.w ||
            std::floor(backing.h) != backing.h || backing.w > maxCoord || backing.h > maxCoord) {
            return std::nullopt;
        }
        const double cropX = std::floor(source.x), cropY = std::floor(source.y);
        const double cropRight = std::ceil(source.x + source.w),
                     cropBottom = std::ceil(source.y + source.h);
        const double cropW = cropRight - cropX, cropH = cropBottom - cropY;
        if (!(cropW >= 1) || !(cropH >= 1) || cropW > maxCoord || cropH > maxCoord ||
            std::fabs(cropX) > maxCoord || std::fabs(cropY) > maxCoord || cropRight > maxCoord ||
            cropBottom > maxCoord) {
            return std::nullopt;
        }
        const double left = std::max(cropX, backing.x), top = std::max(cropY, backing.y);
        const double right = std::min(cropRight, backing.w),
                     bottom = std::min(cropBottom, backing.h);
        if (!(right > left && bottom > top)) return std::nullopt;
        CloseCropPlan plan;
        plan.crop = {cropX, cropY, cropW, cropH};
        plan.width = static_cast<GLint>(cropW);
        plan.height = static_cast<GLint>(cropH);
        plan.source_left = static_cast<GLint>(left);
        plan.source_top = static_cast<GLint>(top);
        plan.source_right = static_cast<GLint>(right);
        plan.source_bottom = static_cast<GLint>(bottom);
        plan.destination_left = static_cast<GLint>(left - cropX);
        plan.destination_top = static_cast<GLint>(top - cropY);
        plan.destination_right = static_cast<GLint>(right - cropX);
        plan.destination_bottom = static_cast<GLint>(bottom - cropY);
        plan.clear_first = cropX < backing.x || cropY < backing.y || cropRight > backing.w ||
                           cropBottom > backing.h;
        return plan;
    }

    // The production clear+blit: clear the whole destination to transparent
    // when the crop reaches outside the backing snapshot, then blit exactly
    // the planned visible intersection from source_fbo into draw_fbo.
    // Fail closed: an inconsistent plan, a zero or incomplete framebuffer, or
    // any GL error from the clear/blit itself leaves the destination untouched
    // by any copy and returns false. Errors queued before entry are drained
    // as the baseline (see clear_preexisting_gl_errors) so an unrelated
    // earlier error cannot reject a valid crop, while framebuffer
    // completeness is still checked explicitly for both targets. The
    // deletion-registered/sanitized binding restore covers read/draw
    // bindings. Rasterizer-discard state, the source read buffer selection,
    // and scissor state are restored on every path.
    [[nodiscard]] inline bool blit_close_crop(
        GLuint source_fbo, GLuint draw_fbo, const CloseCropPlan &plan) {
        if (!clear_preexisting_gl_errors()) return false;
        const GLint sourceWidth = plan.source_right - plan.source_left;
        const GLint sourceHeight = plan.source_bottom - plan.source_top;
        if (source_fbo == 0 || draw_fbo == 0 || plan.width <= 0 || plan.height <= 0 ||
            sourceWidth <= 0 || sourceHeight <= 0 || plan.source_left < 0 || plan.source_top < 0 ||
            plan.destination_left < 0 || plan.destination_top < 0 ||
            plan.destination_right > plan.width || plan.destination_bottom > plan.height ||
            plan.destination_right - plan.destination_left != sourceWidth ||
            plan.destination_bottom - plan.destination_top != sourceHeight) {
            return false;
        }
        detail::SNoShadow shadow;
        const FramebufferScissorScope<detail::SNoShadow> framebufferScope{
            shadow, source_fbo, draw_fbo};
        if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return false;
        if (glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return false;
        GLint read_buffer = 0;
        glGetIntegerv(GL_READ_BUFFER, &read_buffer);
        bool success = true;
        if (plan.clear_first) {
            {
                const RasterizerDiscardDisabledScope rasterizerDiscardScope;
                const ColorMaskScope maskScope;
                if (!maskScope) return false;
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
