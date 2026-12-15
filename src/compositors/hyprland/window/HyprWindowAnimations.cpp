#include "HyprWindowAnimations.hpp"
#include "HyprWindowPort.hpp"
#include "compositors/hyprland/window/shader/ShaderStyle.hpp"
#include "window/WindowAnimationsImplementation.hpp"

// Single production instantiation. The matching extern template declaration
// is in StyleTypes.hpp; this TU avoids it so extern-template and explicit
// instantiation do not share one TU. Covers non-template members only.
namespace hyprimate::animation {
    template class CWindowAnimations<CHyprWindowPort, ProductionStyles>;
}