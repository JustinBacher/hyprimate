#include <cstdio>
#include <limits>
#include <type_traits>

#include "compositors/hyprland/window/CornerRadiiCompat.hpp"
#include "shared/CornerRadii.hpp"

using hyprimate::CornerRadii;
using hyprimate::hyprland::corner_radii;
using hyprimate::hyprland::native_corner_radii;

namespace {
    // The old API uses both float presentation radii and integer render radii.
    // The new API has no conversion back to a scalar.
    struct NativeCorners {
        // NOLINTNEXTLINE(readability-identifier-naming)
        // These fields intentionally mirror Hyprland's external corner-radii API names.
        float topLeft, topRight, bottomRight, bottomLeft;
    };
    static_assert(!std::is_convertible_v<CornerRadii, float>);
    static_assert(corner_radii(7.F) == CornerRadii(7, 7, 7, 7));
    static_assert(corner_radii(0) == CornerRadii{});
    static_assert(corner_radii(NativeCorners{0, 12, 24, 36}) == CornerRadii(0, 12, 24, 36));
    static_assert(native_corner_radii<int>(corner_radii(7)) == 7);
    static_assert(native_corner_radii<float>(corner_radii(7.5F)) == 7.5F);
    constexpr auto native = native_corner_radii<NativeCorners>(CornerRadii(0, 12, 24, 36));
    static_assert(native.topLeft == 0 && native.topRight == 12 && native.bottomRight == 24 &&
                  native.bottomLeft == 36);

    int failures = 0;
#define CHECK(expression)                                                         \
    do {                                                                          \
        if (!(expression)) {                                                      \
            std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expression); \
            ++failures;                                                           \
        }                                                                         \
    } while (false)
}  // namespace

int main() {
    const auto radii = corner_radii(NativeCorners{0, 1, 12, 24});
    CHECK(radii * 1.5 == CornerRadii(0, 1.5F, 18, 36));
    CHECK((radii * 1.5) / 1.5 == radii);
    // Insetting a blur/surface mask must not round a configured square corner.
    CHECK(radii.inset(2) == CornerRadii(0, 0, 10, 22));
    CHECK(corner_radii(native_corner_radii<NativeCorners>(radii.inset(2))) == radii.inset(2));
    CHECK(radii.valid());
    CHECK(!radii.uniform());
    CHECK(radii.is_rounded());
    CHECK(!CornerRadii{}.is_rounded());
    CHECK(CornerRadii(8).uniform());
    CHECK(corner_radii(native_corner_radii<int>(corner_radii(8).inset(1))) == CornerRadii(7));
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    CHECK(!CornerRadii(-1, 0, 0, 0).valid());
    CHECK(!CornerRadii(0, nan, 0, 0).valid());
    CHECK(!CornerRadii(0, 0, inf, 0).valid());
    CHECK(!CornerRadii(0, 0, 0, -1).valid());
    return failures ? 1 : 0;
}
