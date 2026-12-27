// Window half output stage. Selects the surface for the current stage (clock.w:
// 0 opening, 1 closing, 2 moving). Output is premultiplied.

layout(location=0) out vec4 color;

// Declared by close_surface.glsl / move_surface.glsl; defined here.
vec4 print_at(vec2 p);

// Premultiplied print of the window at p. Zero outside the window and outside
// the rounded corners of radius win.z.
vec4 print_at(vec2 p) {
    if (p.x < 0.0 || p.y < 0.0 || p.x >= win.x || p.y >= win.y) return vec4(0.0);
    float r = clamp(win.z, 0.0, 0.5 * min(win.x, win.y));
    vec2 c = clamp(p, vec2(r), win.xy - vec2(r));
    if (length(p - c) > r) return vec4(0.0);
    return hypr_sample_source(p / win.xy);
}

void main() {
    vec2 p = hypr_window_uv() * win.xy;
    if (clock.w < 0.5) {
        color = opening_surface(p, print_at(p)).color;
    } else if (clock.w < 1.5) {
        color = closing_surface(p).color;
    } else {
        color = moving_surface(p);
    }
}
