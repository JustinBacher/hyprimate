// One prepared raster variant drawn on a GLES 2.0 context from a
// sidecar-translated ESSL 1.00 pair. This TU consumes the loader's Gles2SidecarOutcome records
// directly; it includes neither glslang nor SPIRV-Cross and never touches the GLES 3.x path. The
// host-facing draw boundary is the runtime's own Frame / Source / Target / Values contracts
// (GlesRuntime.hpp); named values are derived internally under the GlesRuntime.cpp
// builtin/parameter conventions, so Program/Instance need no parallel request schema.
//
// Every decline happens before the first caller-visible GL mutation; the state
// a draw touches is restored exactly on every exit path. Without a VAO, the
// owned attribute location's array state is saved and restored through the
// ES2-core per-index queries. abandon() covers context loss: after it the
// destructor never touches GL again.

#pragma once

#include <array>
#include <cstddef>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <GLES3/gl3.h>

#include "gl/Gles2Capabilities.hpp"
#include "gl/Gles2SidecarLoader.hpp"
#include "shader/GlesRuntime.hpp"
#include "shader/GlesRuntimePrivate.hpp"
#include "shader/PackedFieldUniformNames.hpp"

namespace hyprimate::shader {
    class Gles2RasterTargets;

    // One admitted packed uint field sampler: the reflected sampler name the
    // shader reports (hc_tex_<alias>), the texture to bind, the logical extent the
    // lowering exposes as the size uniform, the physical extent (logical width *
    // lanes) the texel grid actually spans, and the lane count (1..4). Views are
    // packed uint only; float field kinds are not representable here.
    struct SampledFieldView {
        std::string name;  // authored sampler alias or generated sampler name
        GLuint texture;
        gles_detail::Extent logical;
        gles_detail::Extent physical;
        unsigned lanes;
    };

    // Builtin uniform slots, mirroring the ES3 Uniform enum order
    // (GlesRuntimePrivate.hpp) and the BUILTINS name table (GlesProgram.cpp),
    // so gating ranges stay identical. Slots marked unservable below decline
    // explicitly when the linked program activates them.
    enum BuiltinUniform : std::size_t {
        BuiltinProgress = 0,
        BuiltinElapsed,
        BuiltinDelta,
        BuiltinDuration,
        BuiltinScale,
        BuiltinSizeXY,
        BuiltinTargetSize,
        BuiltinPointer,
        BuiltinSeed,
        BuiltinSourceUV,
        BuiltinDomain,
        BuiltinPhysicalOrigin,  // unservable: final-pass host pixels
        BuiltinPhysicalSource,  // unservable: final-pass host pixels
        BuiltinEventID,
        BuiltinPointerValid,
        BuiltinFullscreen,
        BuiltinIteration,
        BuiltinIterations,
        BuiltinDestinationUV,
        BuiltinGeometry,
        BuiltinPreviousGeometry,
        BuiltinVelocity,
        BuiltinDirection,
        BuiltinHeld,
        BuiltinSettling,
        BuiltinBlurMask,
        BuiltinOutputSize,
        BuiltinOutputOrigin,
        BuiltinOutputRect,
        BuiltinOriginalUV,
        BuiltinOriginalAvailable,
        BuiltinProcessedAvailable,
        BuiltinStateAvailable,
        BuiltinDisturbancesAvailable,
        BuiltinInteractionCount,
        BuiltinWorkspaceLiveMix,
        BuiltinWorkspaceSameWallpaper,
        BuiltinSnapshotBacking,
        BuiltinSnapshotCropOrigin,
        BuiltinSnapshotRect,
        BuiltinWindowBody,
        BuiltinWindowGoalBody,
        BuiltinWindowCursor,
        BuiltinWindowCursorValid,
        BuiltinDragVelocity,
        BuiltinDragVelocityValid,
        BuiltinLowerSceneAvailable,
        BuiltinLowerSceneUV,
        BuiltinWindowRounding,
        BuiltinWindowRadii,
        BuiltinWindowRoundingPower,
        BuiltinSceneProjection,
        BuiltinSceneInverse,
        BuiltinSceneFrom,
        BuiltinSceneTo,
        BuiltinSceneCamera,
        BuiltinSceneOrigin,
        BuiltinSceneOptions,
        BuiltinItemTransform,  // unservable: per-item card draws
        BuiltinItemGeometry,  // unservable: per-item card draws
        BuiltinItemMaterial,  // unservable: per-item card draws
        BuiltinItemTint,  // unservable: per-item card draws
        BuiltinCount,
    };

    // True when the slot has no direct-raster value source in Frame / Source /
    // Target / Values; an active such uniform declines at prepare.
    [[nodiscard]] constexpr bool builtin_unservable(std::size_t slot) noexcept {
        return slot == BuiltinPhysicalOrigin || slot == BuiltinPhysicalSource ||
               slot == BuiltinItemTransform || slot == BuiltinItemGeometry ||
               slot == BuiltinItemMaterial || slot == BuiltinItemTint;
    }

    // Per-draw values that belong to the pass schedule rather than the frame:
    // hypr_iteration / hypr_iterations and the frame's expanded hypr_seed.
    struct Gles2DrawContext {
        unsigned iteration = 0, iterations = 1;
        std::array<float, 4> seed{};
    };

    class Gles2RasterPass {
      public:
        Gles2RasterPass(const Gles2RasterPass &) = delete;
        Gles2RasterPass &operator=(const Gles2RasterPass &) = delete;
        Gles2RasterPass(Gles2RasterPass &&) noexcept;
        Gles2RasterPass &operator=(Gles2RasterPass &&) noexcept;

        // Deletes the program, buffer and VAO. Requires the owning context
        // current; after abandon() it never touches GL.
        ~Gles2RasterPass();

        // Consumes one validated raster-only pass and the sidecar-admitted
        // ESSL 1.00 pair. All declines (profile, pass layout, highp, required
        // extensions, the generated default-quad contract, servable builtin /
        // parameter / sampler / texture-size coverage) happen before any
        // caller-visible GL state changes; GL-object creation failures clean
        // up their own objects. The location-dependent coverage checks run
        // after linking because active uniforms are only observable then.
        [[nodiscard]] static std::expected<Gles2RasterPass, std::string> prepare(
            const gl::Gles2Capabilities &capabilities,
            const Package &package,
            const Pass &pass,
            const Gles2SidecarOutcome &vertex,
            const Gles2SidecarOutcome &fragment,
            std::span<const GLuint> volume_textures = {},
            std::span<const SampledFieldView> field_views = {});

        // One default-quad draw into the caller's current framebuffer and
        // viewport. The caller owns framebuffer binding, viewport and clears;
        // this draw never sets them. Conservative Target contract: clipped
        // submissions (clips, private clip, final viewport), physical
        // placement and the destination extent decline explicitly instead of
        // being approximated. Every input check runs before the first GL call.
        // context feeds hypr_iteration, hypr_iterations and hypr_seed.
        [[nodiscard]] std::expected<void, std::string> draw(const Frame &frame,
            const Source &source,
            const Target &target,
            const Values &values,
            const Gles2RasterTargets *resources = nullptr,
            const Gles2DrawContext &context = {}) const;

        [[nodiscard]] bool uses_destination() const noexcept;

        // Context loss: forgets the GL objects without releasing them.
        void abandon() noexcept;

      private:
        Gles2RasterPass() = default;

        // One reflected uniform resolved against the linked program: either a
        // builtin slot, a package parameter (positional, GlesProgram.cpp
        // convention), a derived texture size (binding.source sampler) or a
        // lowered uint32 (integer value, float pair).
        struct UniformSlot {
            std::string name;
            std::size_t builtin = 0;  // BuiltinUniform + 1; 0: not a builtin
            std::size_t parameter = 0;  // parameter index + 1; 0: not a parameter
            ValueType parameter_type = ValueType::Float;  // parameter slots only
            std::optional<Ref> tex_source;
            std::optional<gles_detail::Extent> field_extent;
            std::optional<gles_detail::Extent> field_texsize;  // packed field textureSize: vec2
            bool lowered_uint = false;
            GLint location = -1;
        };
        struct SamplerSlot {
            std::string name;
            GLint location = -1;
            GLuint unit = 0;
            Ref source;
            GLuint volume = 0;
            bool native_volume = false;
            bool grid_fetch = false;
            std::optional<std::size_t> field_view;
            // True exactly for borrowed (non-Texture) samplers that need a
            // per-draw sampling-scope override; computed once in prepare and
            // used by BOTH the bind and the restore loop.
            bool borrows_sampling_scope = false;
        };

        gl::Gles2Capabilities m_capabilities;
        bool m_vertex_array_path = false;
        GLuint m_program_value2 = 0, m_buffer_value2 = 0, m_vertex_array_value2 = 0;
        GLint vertex_id_location = -1;
        bool blend_enabled = false;
        GLenum blend_equation = GL_FUNC_ADD;
        GLenum m_blend_source = GL_ONE;
        GLenum m_blend_destination = GL_ZERO;
        // Mesh draw contract (primitive mode, vertex count) and depth contract
        // (test, clear, write) captured from the pass at prepare so draw()
        // reproduces the admitted geometry and restores every state it touches.
        GLenum m_primitive = GL_TRIANGLE_STRIP;
        GLsizei m_vertex_count_value2 = 4;
        DepthTest m_depth_test = DepthTest::Disabled;
        bool m_depth_clear = false;
        bool m_depth_write = true;
        bool m_uses_environment = false;
        std::size_t m_parameter_count = 0;
        std::vector<UniformSlot> m_uniforms_value2;
        std::vector<SamplerSlot> m_samplers_value2;
        std::vector<SampledFieldView> m_field_views;
    };
}  // namespace hyprimate::shader