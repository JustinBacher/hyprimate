#pragma once

#include "WindowCloseEffects.hpp"
#include "WindowDrawEffects.hpp"
#include "WindowEffectCommon.hpp"
#include "WindowMappedEffects.hpp"

namespace hyprimate::animation {
    class IWindowEffectBackend : public IWindowEffectCommon,
                                 public IWindowMappedEffects,
                                 public IWindowCloseEffects,
                                 public IWindowDrawEffects {};

    template <class Style, class Port>
    using WindowEffectBackendModel = WindowDrawEffectModel<Style,
        Port,
        WindowCloseEffectModel<Style,
            Port,
            WindowMappedEffectModel<Style,
                Port,
                CommonWindowEffectModel<Style, Port, IWindowEffectBackend>>>>;
}  // namespace hyprimate::animation
