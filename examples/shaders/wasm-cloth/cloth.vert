layout(location = 0) in vec3 encoded_vertex;
layout(std140) uniform ClothMaterial {
    vec4 cloth_geometry; // width, height, opacity, lit
    vec4 cloth_lighting; // padding, shading, shine, reserved
};
out vec2 hypr_uv;
out vec2 cloth_uv;
out float shade_coord;
out float cloth_alpha;
void main() {
    int packed_id = int(encoded_vertex.z);
    int vertex_id = packed_id & 4095;
    int shade_q = packed_id >> 12;
    vec2 uv = vec2(float(vertex_id % 57), float(vertex_id / 57)) / 56.0;
    vec2 pixel = vec2(cloth_geometry.x * (0.5 + encoded_vertex.x),
                      cloth_geometry.y * (0.5 + encoded_vertex.y)) + vec2(cloth_lighting.x);
    vec2 clip = vec2(2.0 * pixel.x / hypr_target_size.x - 1.0,
                     2.0 * pixel.y / hypr_target_size.y - 1.0);
    gl_Position = vec4(clip, 0.0, 1.0);
    hypr_uv = uv;
    cloth_uv = uv;
    shade_coord = float(shade_q) / 1023.5 - 1.0;
    cloth_alpha = cloth_geometry.z;
}
