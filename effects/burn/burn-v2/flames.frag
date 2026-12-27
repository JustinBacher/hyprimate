// Burn flames: illuminate (fire.cuh) at VIEW_POS as a premultiplied overlay on what is drawn.
// Blending gives mix(base, smoke, A) * (1 - B) + r * power, with A = sat(haze*.74), B = .8*sat(.93*power).
// base.w (surface glow) is source.w. Pixel offsets become taps through field_at (FIELD_CELL).
uniform highp sampler2D gas;
uniform highp sampler2D source;
layout(location=0) out vec4 color;

// Bilinear tap at a domain position (px). Zero outside the domain.
vec4 field_at(sampler2D f, vec2 pos) {
    vec2 uv = (pos - FIELD_ORIGIN) / (FIELD_CELL * vec2(textureSize(gas, 0)));
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) return vec4(0.0);
    return textureLod(f, uv, 0.0);
}

void main() {
    // No fire on this window, for example while it is only dragged, or where a window covers
    // the trail, which a see-through window would show.
    if (FIELD_FADE <= 0.0 || HIDDEN(VIEW_POS)) {
        color = vec4(0.0);
        return;
    }
    float x = VIEW_POS.x;
    float y = VIEW_POS.y;
    float t = FIELD_TIME;

    vec4 h = field_at(gas, VIEW_POS);
    vec4 src = field_at(source, VIEW_POS);
    float base_w = src.w;
    if (h.x + h.y + h.z + h.w + src.x < 0.0003) {
        color = vec4(0.0);
        return;
    }

    float w = n(x, (y + t * 604.0) * 0.56, 19.0);
    float q = n(x + 52.0 * t, (y + t * 592.0) * 0.6, 9.6);
    float b = n(x + t * 37.0, (y + t * 664.0) * 0.72, 3.7);
    float dist = 2.2 * w + 1.37 * q + 0.63 * b + 0.27 * n(x, y + t * 568.0, 2.18);
    float j = n(y + t * 636.0, x, 26.0) * 1.8 + q + b * 0.6;
    vec4 a = field_at(gas, vec2(x + dist, y + j));
    vec4 g = field_at(gas, vec2(x - 1.37 * dist, y - 3.27 * j));
    float cold = n(x + 67.0 * t, (y + t * 215.0) * 0.71, 16.0);

    // Smoke haze.
    float haze = sat((h.z * 2.25 + h.w * 1.22) * (0.93 + 0.48 * cold));
    float light = sat(0.31 + cold * 0.22 + 0.46 * base_w + 0.19 * a.x);
    vec3 smoke = mix(vec3(0.134, 0.127, 0.132), vec3(0.69, 0.654, 0.6), light);
    float A = sat(haze * 0.74);

    // Flame.
    float hot = a.x * (1.0 + 0.27 * w + 0.14 * q + 0.069 * b);
    float fil = g.y * (1.0 - 0.22 * w + 0.23 * q - 0.105 * b + 0.14 * n(x - 81.0 * t, y + 673.0 * t, 21.0));
    float waved = abs(a.x - g.x) + 0.48 * abs(a.y - g.y);
    float side = (0.72 + sat(waved * 3.7)) * (ramp(0.22, 0.49, hot) * ramp(0.81, 0.49, hot));
    float ribbon = (0.21 + 0.73 * sat(waved * 4.5)) * ramp(0.23, 0.66, fil);
    float temp = hot * 0.76 + 0.41 * fil;
    float t0 = ramp(0.04, 1.43, temp);
    float power = 1.075 * t0 + 0.236 * side + 0.34 * ribbon + 0.099 * ramp(0.03, 0.6, fil);
    float core = ramp(0.74, 1.54, temp);
    vec3 r = vec3(1.44, 0.365, 0.033) + vec3(0.22, 0.47, 0.07) * ramp(0.16, 0.94, temp) +
             vec3(0.17, 0.24, 0.51) * core;
    // User tint: the demo colour where fire_color.w is 0, otherwise mixed toward fire_color.rgb.
    r = mix(r, fire_color.rgb, fire_color.w);

    float B = 0.8 * sat(0.93 * power);
    vec3 rgb = smoke * A * (1.0 - B) + r * power;
    float alpha = 1.0 - (1.0 - A) * (1.0 - B);
    color = vec4(rgb, alpha) * FIELD_FADE * REACH(VIEW_POS);
}
