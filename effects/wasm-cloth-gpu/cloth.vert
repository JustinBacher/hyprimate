out vec2 hypr_uv;
out float shade_coord;
out float cloth_alpha;
void main() {
    // Smallest triangle index first; depth ties resolve to the last covering triangle.
    int t = gl_VertexID / 3;
    int cell = t / 2;
    int origin = cell % 56 + (cell / 56) * 57;
    ivec3 corners = origin + ((t % 2) == 0 ? ivec3(0, 57, 1) : ivec3(1, 57, 58));
    vec3 a = hc_read_screenP(corners.x).xyz, b = hc_read_screenP(corners.y).xyz,
         c = hc_read_screenP(corners.z).xyz;
    bool reverseFace = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x) < 0.;
    int vertex_id = corners[gl_VertexID % 3];
    vec2 cloth_position = hc_read_screenP(vertex_id).xy;
    vec3 cloth_normal = reverseFace ? hc_read_backN(vertex_id).xyz : hc_read_frontN(vertex_id).xyz;
    float zOrder = (a.z + b.z + c.z) / 3.;

    hypr_uv = vec2(float(vertex_id % 57), float(vertex_id / 57)) / 56.0;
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
