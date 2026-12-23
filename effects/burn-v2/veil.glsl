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
