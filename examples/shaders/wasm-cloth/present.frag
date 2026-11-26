layout(std140) uniform ClothMaterial {
    vec4 cloth_geometry;
    vec4 cloth_lighting;
};

uniform sampler2D windowLayer;
uniform sampler2D shadeLayer;
layout(location = 0) out vec4 color;
void main() {
    vec2 p = hypr_window_uv() * vec2(cloth_geometry.xy) + vec2(cloth_lighting.x);
    ivec2 ip = ivec2(floor(p));
    ivec2 extent = textureSize(windowLayer, 0);
    if (any(lessThan(ip, ivec2(0))) || any(greaterThanEqual(ip, extent))) { color = vec4(0.0); return; }
    vec4 window_color = texelFetch(windowLayer, ip, 0);
    vec4 shade = texelFetch(shadeLayer, ip, 0);
    color = vec4(shade.rgb * window_color.a + window_color.rgb * (1.0 - shade.a),
                 shade.a * window_color.a + window_color.a * (1.0 - shade.a));
}
