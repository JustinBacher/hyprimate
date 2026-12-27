// Private update pass: writes the feed (fuel, vapour, smoke, glow) of the
// opening or closing surface. Zero while moving.
// Position comes from the window-normalised hypr_uv scaled to the 1152x768
// study space, offset by gas_map.xy with cell size gas_map.z.

layout(location=0) out vec4 color;

vec4 print_at(vec2 p) {
    if (p.x < 0.0 || p.y < 0.0 || p.x >= win.x || p.y >= win.y) return vec4(0.0);
    float r = clamp(win.z, 0.0, 0.5 * min(win.x, win.y));
    vec2 c = clamp(p, vec2(r), win.xy - vec2(r));
    if (length(p - c) > r) return vec4(0.0);
    return hypr_sample_source(p / win.xy);
}

void main() {
    vec2 p = gas_map.xy + hypr_uv * vec2(1152.0, 768.0) * gas_map.z;
    if (clock.w < 0.5) {
        color = opening_surface(p, print_at(p)).feed;
    } else if (clock.w < 1.5) {
        color = closing_surface(p).feed;
    } else {
        color = vec4(0.0);
    }
}
