layout(location = 0) in vec4 position_uv;
uniform sampler2D composedLayer;
out vec2 hypr_uv;
out vec2 layer_uv;
void main() {
    vec2 target = (position_uv.xy - hypr_domain.xy) / hypr_domain.zw;
    hypr_uv = target;
    layer_uv = position_uv.zw * layer_data.xy / vec2(textureSize(composedLayer, 0));
    gl_Position = vec4(target * 2.0 - 1.0, 0.0, 1.0);
}
