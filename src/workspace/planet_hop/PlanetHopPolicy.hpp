#pragma once

#include <algorithm>
#include <cmath>

#include "workspace/WorkspaceJourney.hpp"

namespace hyprimate::workspace::planet_hop {
    enum class Layout { Focused, Monitor, All, SolarSystem };

    namespace detail {
        inline double finite(double value, double fallback) {
            return std::isfinite(value) ? value : fallback;
        }
        inline double unit(double value) {
            return std::clamp(finite(value, 0), 0.0, 1.0);
        }
        inline double smooth(double value) {
            return value * value * value * ((value * ((value * 6) - 15)) + 10);
        }
        inline double travel_progress(double position, bool solar) {
            // Solar turns after bending and travels while turning, before final approach.
            const double end = solar ? .80 : .90;
            const double start = solar ? .20 : .10;
            const double span = solar ? .60 : .80;
            return position >= end ? 1 : smooth(unit((position - start) / span));
        }
        inline double endpoint_envelope(double position) {
            return 16 * position * position * (1 - position) * (1 - position);
        }
    }  // namespace detail

    inline bool scene_member(const JourneyEndpoint &candidate,
        const JourneyEndpoint &from,
        const JourneyEndpoint &destination,
        Layout layout) {
        if (candidate.identity == from.identity || candidate.identity == destination.identity) {
            return true;
        }
        if (layout == Layout::Focused ||
            (candidate.special && !from.special && !destination.special)) {
            return false;
        }
        return layout != Layout::Monitor || candidate.owner == from.owner ||
               candidate.owner == destination.owner;
    }

    inline double remaining_travel(double progress, bool destination, bool solar) {
        // Measure toward either endpoint directly; 1 minus a rounded cumulative
        // value would lose small but nonzero motion near the landing endpoint.
        const double position = detail::unit(destination ? 1.0 - progress : progress);
        const double envelope = detail::endpoint_envelope(position);
        // Half the budget measures cruise; the other half measures departure
        // and arrival, where camera translation alone can be stationary.
        return (.5 * detail::travel_progress(position, solar)) +
               (.25 * (position <= .5 ? envelope : 2 - envelope));
    }
}  // namespace hyprimate::workspace::planet_hop
