uniform sampler2D composedLayer;
in vec2 layer_uv;
layout(location = 0) out vec4 color;
void main() {
    color = texture(composedLayer, layer_uv);
}
