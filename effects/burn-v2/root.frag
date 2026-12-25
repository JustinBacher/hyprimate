// Burn root: aperture.cuh's `rooted` kernel as one raster pass over the gas.
// Only bright phases persist above a live root; smoke and haze pass through.
// The window box is 0..win.xy. Opening only: when clock.w is not 0 the gas is returned unchanged.
uniform highp sampler2D gas;
uniform highp sampler2D source;
layout(location=0) out vec4 color;

// Bilinear fuel at a domain position (px). Zero outside the domain.
vec4 field_at(sampler2D f, vec2 pos) {
    vec2 uv = (pos - FIELD_ORIGIN) / (FIELD_CELL * vec2(textureSize(gas, 0)));
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) return vec4(0.0);
    return textureLod(f, uv, 0.0);
}

void main() {
    vec2 frag = gl_FragCoord.xy;
    vec4 g = texelFetch(gas, ivec2(frag), 0);
    if (clock.w != 0.0 || g.x + g.y < 0.00005) {
        color = g;
        return;
    }
    vec2 pos = FIELD_ORIGIN + frag * FIELD_CELL;
    float x = pos.x;
    float y = pos.y;

    float room = max(1.0, fire_size);
    float sideways = max(-x, x - win.x);
    float below = y - win.y;
    float clip = ramp(24.0 * room, 3.0, sideways) * ramp(8.0, 1.0, below) * ramp(-159.0 * room, -68.0 * room, y);

    // Fuel of the 16 roots 9 px apart (more for tall flames) below this cell; each is widened by 5 + 2k px sideways.
    float near = 0.0;
    for (int k = 0; k < rounds(16); k++) {
        vec2 row = pos + vec2(0.0, 9.0 * room * float(k));
        vec4 r = field_at(source, row);
        float h = 5.0 + 2.0 * float(k);
        float fuel = max(r.x + r.y,
            max(dot(field_at(source, row - vec2(h, 0.0)).xy, vec2(1.0)),
                dot(field_at(source, row + vec2(h, 0.0)).xy, vec2(1.0))));
        near = max(near, fuel * (1.0 - 0.057 * float(k)));
    }
    float locked = clip * ramp(0.005, 0.118, near);
    color = vec4(g.x * locked, g.y * locked, g.z, g.w);
}
