in vec2 cloth_uv;
in float cloth_alpha;
layout(location = 0) out vec4 color;
void main() {
    color = hypr_sample_source(cloth_uv) * cloth_alpha;
}
