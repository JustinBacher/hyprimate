// Burn bloom: take6.cu's `blur` as two raster iterations.
// Iteration 0: brightness per position (surface glow*.67 + power*(1+t0)*1.16, illuminate's
// formulas), then horizontal 17-tap Gaussians at strides 1, 4 and 10 demo px into xyz.
// Iteration 1: vertical 17-tap Gaussians on bloom, channel x at stride 1, y at 4, z at 10.
// Demo px offsets are domain px; field_at converts them through FIELD_CELL.
uniform highp sampler2D gas;
uniform highp sampler2D source;
uniform highp sampler2D bloom;
layout(location=0) out vec4 color;

// Bilinear tap at a domain position (px). Zero outside the domain.
vec4 field_at(sampler2D f, vec2 pos) {
    vec2 uv = (pos - FIELD_ORIGIN) / (FIELD_CELL * vec2(textureSize(gas, 0)));
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) return vec4(0.0);
    return textureLod(f, uv, 0.0);
}

// img.w of the demo at a domain position: illuminate's brightness.
float brightness(vec2 pos) {
    vec2 lo = FIELD_ORIGIN + 0.5 * FIELD_CELL;
    vec2 hi = FIELD_ORIGIN + (vec2(textureSize(gas, 0)) - 0.5) * FIELD_CELL;
    vec2 p = clamp(pos, lo, hi);
    float x = p.x;
    float y = p.y;
    float t = FIELD_TIME;
    vec4 h = field_at(gas, p);
    vec4 src = field_at(source, p);
    float base_w = src.w;
    float power = 0.0;
    float t0 = 0.0;
    if (h.x + h.y + h.z + h.w + src.x >= 0.0003) {
        float w = n(x, (y + t * 604.0) * 0.56, 19.0);
        float q = n(x + 52.0 * t, (y + t * 592.0) * 0.6, 9.6);
        float b = n(x + t * 37.0, (y + t * 664.0) * 0.72, 3.7);
        float dist = 2.2 * w + 1.37 * q + 0.63 * b + 0.27 * n(x, y + t * 568.0, 2.18);
        float j = n(y + t * 636.0, x, 26.0) * 1.8 + q + b * 0.6;
        vec4 a = field_at(gas, vec2(x + dist, y + j));
        vec4 g = field_at(gas, vec2(x - 1.37 * dist, y - 3.27 * j));
        float hot = a.x * (1.0 + 0.27 * w + 0.14 * q + 0.069 * b);
        float fil = g.y * (1.0 - 0.22 * w + 0.23 * q - 0.105 * b + 0.14 * n(x - 81.0 * t, y + 673.0 * t, 21.0));
        float waved = abs(a.x - g.x) + 0.48 * abs(a.y - g.y);
        float side = (0.72 + sat(waved * 3.7)) * (ramp(0.22, 0.49, hot) * ramp(0.81, 0.49, hot));
        float ribbon = (0.21 + 0.73 * sat(waved * 4.5)) * ramp(0.23, 0.66, fil);
        float temp = hot * 0.76 + 0.41 * fil;
        t0 = ramp(0.04, 1.43, temp);
        power = 1.075 * t0 + 0.236 * side + 0.34 * ribbon + 0.099 * ramp(0.03, 0.6, fil);
    }
    return base_w * 0.67 + power * (1.0 + t0) * 1.16;
}

void main() {
    vec2 frag = gl_FragCoord.xy;
    vec2 bsize = vec2(textureSize(bloom, 0));
    // Domain px per bloom texel (bloom is half the gas grid).
    vec2 cell = FIELD_CELL * vec2(textureSize(gas, 0)) / bsize;
    vec3 acc = vec3(0.0);

    if (hypr_iteration == 0) {
        vec2 centre = FIELD_ORIGIN + frag * cell;
        for (int j = -8; j < rounds(9); j++) {
            float wt = exp(-0.040 * float(j * j)) * 0.1148;
            acc.x += wt * brightness(centre + vec2(float(j) * 1.0, 0.0));
            acc.y += wt * brightness(centre + vec2(float(j) * 4.0, 0.0));
            acc.z += wt * brightness(centre + vec2(float(j) * 10.0, 0.0));
        }
    } else {
        vec2 uv = frag / bsize;
        for (int j = -8; j < rounds(9); j++) {
            float wt = exp(-0.040 * float(j * j)) * 0.1148;
            // Demo px strides -> bloom rows.
            acc.x += wt * textureLod(bloom, clamp(uv + vec2(0.0, float(j) * 1.0 / cell.y) / bsize.y, 0.0, 1.0), 0.0).x;
            acc.y += wt * textureLod(bloom, clamp(uv + vec2(0.0, float(j) * 4.0 / cell.y) / bsize.y, 0.0, 1.0), 0.0).y;
            acc.z += wt * textureLod(bloom, clamp(uv + vec2(0.0, float(j) * 10.0 / cell.y) / bsize.y, 0.0, 1.0), 0.0).z;
        }
    }
    color = vec4(acc, 0.0);
}
