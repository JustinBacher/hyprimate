// Where windows cover the trail. A see-through window must not show fire below it.
// sweep_to0..3 hold the current boxes, trail_clock.z their count, and trail_inset how far
// in px the torn edge of each may still open while it moves.
// A negative trail_inset marks a window that is still burning open.
bool under_window(vec2 q, bool torn) {
    for (int i = 0; i < 4; i++) {
        if (float(i) + 0.5 > trail_clock.z) break;
        vec4 b = i == 0 ? sweep_to0 : i == 1 ? sweep_to1 : i == 2 ? sweep_to2 : sweep_to3;
        float inset = torn ? max(trail_inset[i], 0.0) : 0.0;
        // Distance inside the box with its corners rounded, since the trail shows there.
        vec2 h = 0.5 * b.zw;
        float r = min(12.0, min(h.x, h.y));
        vec2 c = abs(q - b.xy - h) - h + r;
        float inside = r - length(max(c, 0.0)) - min(max(c.x, c.y), 0.0);
        if (inside > inset) return true;
    }
    return false;
}
// How much of the trail's fire is left at q: 1 up to fire_distance from the nearest window,
// then fading. Flames may rise that many px above it. Zero fire_distance sets no limit.
float trail_reach(vec2 q, float rise) {
    if (fire_distance <= 0.0) return 1.0;
    float nearest = -1.0;
    for (int i = 0; i < 4; i++) {
        if (float(i) + 0.5 > trail_clock.z) break;
        if (trail_inset[i] < 0.0) continue;
        vec4 b = i == 0 ? sweep_to0 : i == 1 ? sweep_to1 : i == 2 ? sweep_to2 : sweep_to3;
        vec2 gap = max(max(b.xy - q, q - b.xy - b.zw), vec2(0.0));
        if (q.y < b.y) gap.y = max(gap.y - rise, 0.0);
        float d = length(gap);
        nearest = nearest < 0.0 ? d : min(nearest, d);
    }
    return nearest < 0.0 ? 1.0 : ramp(1.25 * fire_distance + 40.0, fire_distance, nearest);
}
