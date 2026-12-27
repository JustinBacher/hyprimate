// Shared by every Burn shader; the build places it ahead of each stage's own source.
// Positions are logical pixels with y growing downward.
float sat(float v) {
    return clamp(v, 0.0, 1.0);
}
float sq(float v) {
    return v * v;
}
// Smooth ramp from a to b. Unlike smoothstep, a may be greater than b.
float ramp(float a, float b, float v) {
    float k = sat((v - a) / (b - a));
    return k * k * (3.0 - 2.0 * k);
}
float luma(vec3 c) {
    return dot(c, vec3(0.31, 0.59, 0.10));
}
// Light of burning things in the configured colour; fire_color.a is the tint strength.
vec3 fire_tint(vec3 warm) {
    float peak = max(fire_color.r, max(fire_color.g, fire_color.b));
    float highlight = max(0.0, warm.g - 0.28 * warm.r);
    vec3 tinted = fire_color.rgb * warm.r + (vec3(peak) - fire_color.rgb) * highlight;
    return mix(warm, tinted, fire_color.a);
}
// Burnt in the configured colour, keeping its light and dark grain; char_color.a is the tint strength.
vec3 char_tint(vec3 burnt) {
    vec3 tinted = min(char_color.rgb * (0.55 + 1.9 * luma(burnt)), vec3(1.0));
    return mix(burnt, tinted, char_color.a);
}
// A loop count the compiler cannot see through. Unrolling these bodies takes drivers seconds.
int rounds(int count) {
    return hypr_iterations > 0 ? count : 0;
}
uint hashed(uint n) {
    n ^= n >> 16;
    n *= 0x7feb352du;
    n ^= n >> 15;
    n *= 0x846ca68bu;
    n ^= n >> 16;
    return n;
}
// Uniform in [-1, 1). Only for random draws; noise reads the same values from noise_table.
float lattice_hash(int i, int j) {
    return float(hashed(uint(i) * 0x9e3779b1u + 0xebd1ea9du * uint(j))) * (2.0 / 4294967296.0) -
           1.0;
}
// Each texel holds the hashed lattice at (i, j), (i+1, j), (i, j+1), (i+1, j+1), all modulo 256.
// Hashing per call made drivers spend seconds compiling the surface shaders.
uniform highp sampler2D noise_table;
float lattice(int i, int j) {
    return texelFetch(noise_table, ivec2(i, j) & 255, 0).x;
}
float noise(float x, float y) {
    vec2 base = floor(vec2(x, y));
    vec2 f = vec2(x, y) - base;
    f = f * f * (3.0 - 2.0 * f);
    highp vec4 v = texelFetch(noise_table, ivec2(base) & 255, 0);
    return mix(mix(v.x, v.y, f.x), mix(v.z, v.w, f.x), f.y);
}
float n(float x, float y, float scale) {
    return noise(x / scale, y / scale);
}
// Gaussian-like counterpart of the study's grain(): same feature size, unit deviation.
float grain(vec2 p, float scale, float salt) {
    return 1.9 * n(p.x + 131.0 * salt, p.y - 71.0 * salt, scale);
}
