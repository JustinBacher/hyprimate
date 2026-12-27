// Update pass: writes t_source (fuel, vapour, smoke, glow) for the trail.
// The wallpaper is not available in Update passes; constant grey stands in (colour only).
layout(location=0) out vec4 color;

vec3 wall_at(vec2 q) {
    return vec3(0.5);
}

void main() {
    vec2 q = visual_logical_screen.xy + hypr_uv * visual_logical_screen.zw;
    Surface surf = trail_surface(q, vec3(0.5));
    color = surf.feed;
}
