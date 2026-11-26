uniform sampler2D layer;
layout(location = 0) out vec4 color;
void main() {
    color = texture(layer, hypr_uv);
}
