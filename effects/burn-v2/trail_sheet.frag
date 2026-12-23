// Render pass: the trail's burnt paper over the wallpaper, premultiplied.
layout(location=0) out vec4 color;

vec3 wall_at(vec2 q) {
    vec2 uv = (q - visual_logical_screen.xy) / visual_logical_screen.zw;
    vec4 source = hypr_sample_wallpaper_original(uv);
    return source.a > 0.0001 ? source.rgb / source.a : vec3(0.42);
}

void main() {
    if (hypr_blur_mask) discard;
    vec2 q = VIEW_POS;
    Surface surf = trail_surface(q, wall_at(q));
    color = surf.color;
}
