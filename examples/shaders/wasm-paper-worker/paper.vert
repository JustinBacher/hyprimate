layout(location = 0) in vec3 position;
out vec2 source_uv;
out vec2 hypr_uv;

void main() {
    int column = gl_VertexID % 25;
    int row = gl_VertexID / 25;
    source_uv = vec2(float(column), float(row)) / 24.0;
    // Keep one scratch texel per physical source pixel and reserve
    // 32 pixels on each side for the fixed-size Flutter deformation.
    vec2 target = (position.xy * hypr_scale + vec2(32.0)) / hypr_target_size;
    hypr_uv = target;
    // PaperInteraction z points toward the viewer; map it to nearer clip depth.
    gl_Position = vec4(target * 2.0 - 1.0, -position.z * 0.1, 1.0);
}
