layout(location = 0) in vec2 cloth_position;
layout(location = 1) in vec3 cloth_normal;
layout(std140) uniform ClothMaterial { vec4 cloth_material; };
out vec2 hypr_uv;
out float shade_coord;
out float cloth_alpha;
void main() {
    int vertex_id = gl_VertexID % 3249;
    hypr_uv = vec2(float(vertex_id % 57), float(vertex_id / 57)) / 56.0;
    vec2 size = hypr_size;
    float d = sqrt(size.x * size.y);
    vec3 n = cloth_normal * vec3(size.y * d, size.x * d, size.x * size.y);
    float length_n = length(n);
    shade_coord = 0.0;
    if (length_n >= 1e-12 && cloth_material.y > 0.0) {
        vec3 light = normalize(vec3(-0.35, -0.55, 0.76));
        float occlusion = clamp(length(cloth_normal) - 1.0, 0.0, 0.32);
        vec3 normal = n / length_n;
        float tilt = dot(normal, light) - light.z;
        float rim = 1.0 - abs(normal.z);
        float diffuse = (tilt > 0.0 ? 0.36 : 0.43) * tilt;
        float value = (diffuse + 0.065 * rim * rim - occlusion) * cloth_material.y / 0.7;
        shade_coord = value <= 0.0 ? max(-1.0, value / 0.60)
                                  : min(1.0, value / 0.105) * cloth_material.z;
    }
    // Interpolate the same normalized ramp coordinate as the native sheet.
    shade_coord = (128.5 + shade_coord * 127.0) / 256.0;
    cloth_alpha = cloth_material.x;
    // Match the native sheet's pixel-space rounding before clip conversion.
    vec2 pixel = size * (vec2(0.5) + cloth_position);
    vec2 clip = 2.0 * ((pixel - size * hypr_domain.xy) / (size * hypr_domain.zw)) - 1.0;
    gl_Position = vec4(clip, 0.0, 1.0);
}
