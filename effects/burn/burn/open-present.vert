layout(location=0) in vec3 position;
layout(location=1) in vec2 uv;
out vec2 hypr_uv;

void main() {
    vec2 target = (uv - hypr_domain.xy) / hypr_domain.zw;
    hypr_uv = target;
    gl_Position = vec4(target * 2.0 - 1.0, 0.0, 1.0);
}
