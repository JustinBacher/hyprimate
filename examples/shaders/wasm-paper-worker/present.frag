uniform sampler2D sheetColor;
layout(location = 0) out vec4 color;

void main() {
    vec2 size = vec2(textureSize(sheetColor, 0));
    vec2 p = hypr_window_uv() * hypr_size * hypr_scale + vec2(32.0);
    if (any(lessThan(p, vec2(0.0))) || any(greaterThanEqual(p, size))) {
        color = vec4(0.0);
        return;
    }
    color = texture(sheetColor, p / size);
}
