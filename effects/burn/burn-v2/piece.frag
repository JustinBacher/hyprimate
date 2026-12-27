// Sparks (kind 0) add light with alpha 0, so blending onto the window is additive.
// Motes and flakes are premultiplied solids whose alpha is their coverage.
// The ink under a flake is its stock colour, not a wallpaper sample.
layout(location=0) out vec4 color;

in vec2 v_local;
in vec2 v_place;
flat in vec4 v_a;
flat in vec4 v_b;
flat in vec4 v_c;
flat in vec4 v_d;
flat in vec3 v_stock;

void main() {
    if (HIDDEN(v_place)) discard;
    float reach = REACH(v_place);
    if (reach <= 0.0) discard;
    float X = v_local.x;
    float Y = v_local.y;
    int kind = int(v_d.w + 0.5);

    if (kind == 0) {
        float sl = v_a.x, yscale = v_a.y, intensity = v_a.z, r = v_a.w;
        float l = length(vec2(X + sl * Y, Y * yscale));
        float flare = ramp(1.49, 0.13, l / r) * intensity;
        vec3 light = fire_tint(vec3(1.53, 0.39, 0.049) * flare +
                     vec3(0.42, 0.62, 0.23) * flare * flare +
                     vec3(0.28, 0.056, 0.002) * (exp(-0.51 * length(v_local)) * intensity));
        color = vec4(light * reach, 0.0);
        return;
    }

    float cs = v_a.x, sn = v_a.y, R = v_a.z, h = v_a.w;
    float u = (X * cs + Y * sn) / R;
    float vv = (-X * sn + Y * cs) / R;
    float fold = (0.64 * u * u - 0.18) * v_b.x;
    float q = (vv - fold) / h;
    float z = v_b.z, d = v_b.w;
    float face = v_c.x, w = v_c.y, ashy = v_c.z, edgeF = v_c.w;
    float heatF = v_d.x, coverageF = v_d.y, strength = v_d.z;

    float uu = u * 1.68 + z, qq = q * 1.33 - z;
    float pulp = n(uu, qq, 0.91) * 0.245 + n(uu, qq, 0.31) * 0.115 +
                 n(uu, qq, 0.15) * 0.078 + n(uu, qq, 0.066) * 0.042;
    float ridge = max(abs(u + 0.16 * q * d), abs(q + 0.31 * w * u));
    float edge = 0.91 - mix(length(vec2(u, q)), ridge, 0.48 + 0.38 * w) + pulp - 0.53 * edgeF;
    if (kind == 1) {
        edge = 1.0 - length(vec2(u * 0.91, q * 0.67)) + pulp;
    }
    if (edge * R < -0.8) discard;

    float coverage = ramp(-0.57, 0.65, edge * R) * coverageF;
    vec3 ink = mix(v_stock, vec3(0.54, 0.426, 0.313) * (0.36 + 1.37 * luma(v_stock)), 0.79);
    float brittle = noise(z + u * 11.0, 3.0 * q) + 0.55 * noise(q * 13.0, u * 19.0);
    float shine = sat(0.49 + 0.36 * q - 0.44 * u * v_b.y + pulp + 0.19 * brittle);
    float pale = ramp(-0.71, 0.73, d + 1.1 * pulp - 0.59 * face + 0.2 * ashy);
    vec3 dark = vec3(0.057, 0.051, 0.047) * (1.0 + 0.5 * brittle);
    vec3 back = mix(dark, vec3(0.67, 0.602, 0.51), pale * (0.38 + 0.58 * shine));
    vec3 frag = mix(ink * (0.46 + 0.91 * shine) + vec3(0.128, 0.067, 0.01), back,
                    ramp(0.91, 0.10, face));
    frag = mix(frag, back, ramp(0.1, 1.0, ashy));
    float charred = ramp(0.51, 0.072, edge + 0.13 * brittle);
    frag = mix(frag, dark, charred * 0.90);
    float heat = ramp(0.23, 0.0, edge) * heatF * sat(0.50 + 1.53 * pulp + 0.59 * brittle + 0.29 * w);
    frag += fire_tint(vec3(1.4, 0.26, 0.014) * heat + vec3(0.28, 0.48, 0.12) * heat * heat);

    if (kind == 1) {
        frag = mix(dark, vec3(0.79, 0.766, 0.74),
                   sat((0.24 + w * 0.3 + 0.5 * shine) * (0.76 + 0.23 * face)));
        coverage *= 0.92 * strength;
    }

    color = vec4(frag * coverage, coverage) * reach;
}
