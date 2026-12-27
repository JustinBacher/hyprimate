#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace hyprimate::shader {
    enum class Event { Open, Close, Move, Resize, Workspace, Wallpaper };
    enum class ContinuationPlacement : std::uint8_t { PostWallpaper, UnderOwner, PostWindows };

    enum class Side { Single, Read, Write };
    enum class ResourceKind {
        Source,
        Output,
        Texture,
        Buffer,
        Field,
        Destination,
        Original,
        Processed,
        EnvironmentState,
        Disturbances,
        WorkspaceView,
        MeshIndices,
        WorkspaceItem,
        LowerScene,
        WorkspaceInventory
    };
    struct Ref {
        ResourceKind kind = ResourceKind::Source;
        std::uint16_t index = 0;
        Side side = Side::Single;
        bool operator==(const Ref &) const = default;
    };

    enum class ValueType { Float, Int, Bool, Vec2, Vec3, Vec4 };
    struct Value {
        ValueType type = ValueType::Float;
        std::array<float, 4> numbers{};
        int integer = 0;
        bool operator==(const Value &) const = default;
    };
    using Values = std::vector<Value>;

    inline constexpr unsigned MAX_INTERACTIONS = 24;
}  // namespace hyprimate::shader
