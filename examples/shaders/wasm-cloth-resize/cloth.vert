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
        float diff = dot(n / length_n, light) - light.z;
        float response = diff >= 0.0 ? diff / (1.0 - light.z) : diff / (1.0 + light.z);
        float shade = clamp(response * 1.8 * cloth_material.y, -1.0, 1.0);
        shade_coord = shade > 0.0 ? shade * cloth_material.z : shade;
    }
    cloth_alpha = cloth_material.x;
    vec2 clip = 2.0 * ((cloth_position + 0.5 - hypr_domain.xy) / hypr_domain.zw) - 1.0;
    gl_Position = vec4(clip, 0.0, 1.0);
}
