in vec2 source_uv;
layout(location = 0) out vec4 color;

void main() {
    color = hypr_sample_source(source_uv);
}
