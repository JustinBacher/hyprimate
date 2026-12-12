layout(location = 0) in vec2 position;
layout(location = 1) in float state;
out highp vec2 hypr_uv;
out highp float hypr_state;
void main() {
    hypr_uv = position * 0.5 + 0.5;
    hypr_state = state;
    gl_Position = vec4(position, 0.0, 1.0);
}
