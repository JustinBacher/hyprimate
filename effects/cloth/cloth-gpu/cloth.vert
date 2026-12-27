out vec2 hypr_uv;
out float shade_coord;
out float cloth_alpha;
void main() {
    // Smallest triangle index first; depth ties resolve to the last covering triangle.
    int t = gl_VertexID / 3;
    int cell = t / 2;
    int cx = cell % 56, cy = cell / 56;
    ivec2 c0, c1, c2;
    if ((t & 1) == 0) {
        c0 = ivec2(cx, cy);
        c1 = ivec2(cx, cy + 1);
        c2 = ivec2(cx + 1, cy);
    } else {
        c0 = ivec2(cx + 1, cy);
        c1 = ivec2(cx, cy + 1);
        c2 = ivec2(cx + 1, cy + 1);
    }
    vec4 sa = hc_read_screenP(ivec3(c0, 0));
    vec4 sb = hc_read_screenP(ivec3(c1, 0));
    vec4 sc = hc_read_screenP(ivec3(c2, 0));
    bool reverseFace = (sb.x - sa.x) * (sc.y - sa.y) - (sb.y - sa.y) * (sc.x - sa.x) < 0.;
    int corner = gl_VertexID % 3;
    ivec2 vc = corner == 0 ? c0 : (corner == 1 ? c1 : c2);
    vec4 sv = corner == 0 ? sa : (corner == 1 ? sb : sc);
    vec4 nm = hc_read_normalN(ivec3(vc, 0));
    vec2 cloth_position = sv.xy;
    vec3 cloth_normal = reverseFace ? -nm.xyz * (1.0 + nm.w) : nm.xyz * (1.0 + sv.w);
    float zOrder = (sa.z + sb.z + sc.z) / 3.;

    hypr_uv = vec2(vc) / 56.0;
    vec2 size = hypr_size;
    float d = sqrt(size.x * size.y);
    vec3 n = cloth_normal * vec3(size.y * d, size.x * d, size.x * size.y);
    float length_n = length(n);
    shade_coord = 0.0;
    if (length_n >= 1e-12 && shading > 0.0) {
        vec3 light = normalize(vec3(-0.35, -0.55, 0.76));
        float occlusion = clamp(length(cloth_normal) - 1.0, 0.0, 0.32);
        vec3 normal = n / length_n;
        float tilt = dot(normal, light) - light.z;
        float rim = 1.0 - abs(normal.z);
        float diffuse = (tilt > 0.0 ? 0.36 : 0.43) * tilt;
        float value = (diffuse + 0.065 * rim * rim - occlusion) * shading / 0.7;
        shade_coord = value <= 0.0 ? max(-1.0, value / 0.60) : min(1.0, value / 0.105) * shine;
    }
    // Interpolate the same normalized ramp coordinate as the native sheet.
    shade_coord = (128.5 + shade_coord * 127.0) / 256.0;
    cloth_alpha = 1.0;
    // Match the native sheet's pixel-space rounding before clip conversion.
    vec2 pixel = size * (vec2(0.5) + cloth_position);
    vec2 clip = 2.0 * ((pixel - size * hypr_domain.xy) / (size * hypr_domain.zw)) - 1.0;
    gl_Position = vec4(clip, -zOrder, 1.0);
}
