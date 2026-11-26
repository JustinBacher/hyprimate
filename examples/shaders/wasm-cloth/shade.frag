in float shade_coord;
layout(location = 0) out vec4 color;
// Match the native RGBA8 ramp, including the interpolation between its rounded texels.
vec4 ramp(float texel) {
    float shade = (texel - 128.0) / 127.0;
    float light = floor(max(shade, 0.0) * 114.75 + 0.5) / 255.0;
    float shadow = floor(max(-shade, 0.0) * 153.0 + 0.5) / 255.0;
    return vec4(vec3(light), light + shadow);
}

void main() {
    float texel = 128.0 + shade_coord * 127.0;
    float lower = floor(texel);
    color = mix(ramp(lower), ramp(lower + 1.0), fract(texel));
}
