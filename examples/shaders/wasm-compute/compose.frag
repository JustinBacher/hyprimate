uniform highp sampler2D result;
in float generated_value;
layout(location = 0) out vec4 color;

void main() {
    float value = hc_read_result(0);
    vec4 source = hypr_sample_source(hypr_window_uv());
    color = vec4(value * 0.25, source.g, generated_value * 2.0, 1.0);
}
