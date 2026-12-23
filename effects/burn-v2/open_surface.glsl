// Opening surface: the print burns away from the arrival front.
// Port of aperture.cuh perforate/recess, paper.cuh material and vor.
// Concatenated after common.glsl; defines struct Surface for every window stage.
uniform highp sampler2D w_map;

struct Surface {
    vec4 color;
    vec4 feed;
};

float open_box(vec2 q, vec2 size, float r) {
    vec2 a = abs(q - size * 0.5) - size * 0.5 + r;
    return length(max(a, 0.0)) + min(0.0, max(a.x, a.y)) - r;
}

// Bilinear w_map fetch by hand; the texture itself is nearest-sampled.
vec4 open_map(vec2 p) {
    ivec2 size = textureSize(w_map, 0);
    vec2 fsize = vec2(size);
    vec2 t = clamp(p / win.xy * fsize - 0.5, vec2(0.0), fsize - 1.001);
    ivec2 i0 = ivec2(floor(t));
    ivec2 i1 = min(i0 + 1, size - 1);
    vec2 f = t - vec2(i0);
    vec4 c00 = texelFetch(w_map, i0, 0);
    vec4 c10 = texelFetch(w_map, ivec2(i1.x, i0.y), 0);
    vec4 c01 = texelFetch(w_map, ivec2(i0.x, i1.y), 0);
    vec4 c11 = texelFetch(w_map, i1, 0);
    return mix(mix(c00, c10, f.x), mix(c01, c11, f.x), f.y);
}

// Voronoi edge distance, as vor() in paper.cuh.
float open_vor(vec2 q) {
    ivec2 ii = ivec2(floor(q));
    float a = 9.0;
    float b = 9.0;
    for (int du = -1; du < rounds(2); du++) {
        for (int dw = -1; dw < rounds(2); dw++) {
            ivec2 c = ii + ivec2(du, dw);
            float h = sq(q.x - float(c.x) - 0.5 - 0.47 * lattice(c.x, c.y))
                    + sq(q.y - float(c.y) - 0.5 - 0.47 * lattice(c.y, c.x + 27));
            b = min(b, max(h, a));
            a = min(a, h);
        }
    }
    return sqrt(b) - sqrt(a);
}

// Paper material (crack, pulp, coarse, fine) from paper.cuh material(), per texel.
vec4 open_paper_material(vec2 q) {
    float x = floor(q.x);
    float y = floor(q.y);
    float fine = lattice(int(x), int(y));
    float a = n(x, y, 2.8);
    float b = n(x + 308.0, y, 9.5);
    float d = n(x - 161.0, y, 18.0);
    float e = n(x, y, 44.0);
    float X = x + 13.0 * n(x, y + 244.0, 33.0) + 4.0 * b + a * 1.2 + 0.52 * fine;
    float Y = y + 13.0 * n(x + 461.0, y, 27.0) + 4.0 * n(x - 91.0, y, 7.0) + 1.1 * n(x + 17.0, y, 2.4);
    float k = open_vor(vec2(X * 0.046, Y * 0.062));
    float l = open_vor(vec2(X * 0.14, Y * 0.13));
    float crack = max(ramp(0.073, 0.003, k), 0.81 * ramp(0.13, 0.0, l) * sat(0.4 + d + b));
    float pulp = 0.28 * fine + 0.22 * a + 0.23 * b + 0.18 * d + 0.17 * e;
    float coarse = 0.53 * d + 0.4 * b + 0.31 * a + 0.16 * fine + 0.5 * e;
    return vec4(crack, pulp, coarse, fine);
}

// recess(): 28-tap spiral over the when map, nearest texel per tap.
float open_recess(vec2 p, float t) {
    ivec2 size = textureSize(w_map, 0);
    float acc = 0.0;
    for (int k = 0; k < rounds(28); k++) {
        float fk = float(k);
        float r = sqrt(fk + 0.28) * 2.63;
        float phi = fk * 2.39996;
        vec2 q = p + vec2(-7.0 + r * sin(phi), -14.0 + r * cos(phi));
        if (q.x >= 0.0 && q.x < win.x && q.y >= 0.0 && q.y < win.y) {
            ivec2 ti = clamp(ivec2(q / win.xy * vec2(size)), ivec2(0), size - 1);
            acc += ramp(-0.009, 0.009, texelFetch(w_map, ti, 0).x - t);
        }
    }
    return acc / 28.0;
}

// Player's own soft shadow.
float open_player_cover(vec2 q) {
    return clamp(0.5 - open_box(q, win.xy, win.z), 0.0, 1.0);
}

float open_soft_shadow(vec2 p) {
    float sd = open_box(p, win.xy, win.z);
    if (sd > 60.0) {
        return 0.0;
    }
    if (sd < -60.0) {
        return 1.0;
    }
    float acc = 0.16 * open_player_cover(p + vec2(0.0, -9.0));
    for (int j = 0; j < rounds(24); j++) {
        float jf = float(j) * 56.0 / 24.0;
        float w = jf * 2.39996;
        float rad = 2.0 + 0.506 * jf + 0.0061 * jf * jf;
        acc += (0.84 / 24.0) * open_player_cover(p + vec2(sin(w) * rad, -14.0 + cos(w) * rad));
    }
    return acc;
}

Surface opening_surface(vec2 p, vec4 ink) {
    Surface out_s;
    out_s.color = vec4(0.0);
    out_s.feed = vec4(0.0);
    if (p.x < -110.0 || p.y < -110.0 || p.x >= win.x + 110.0 || p.y >= win.y + 110.0) {
        return out_s;
    }

    float t = clock.x;
    float ra = ink.a;
    vec4 a = open_map(p);
    float until = a.x - t;
    float border = -open_box(p + 0.5, win.xy, win.z);
    // Gone before the real window, which has its own shadow, takes over.
    float emerge = ramp(0.041, -0.145, until) * ramp(-1.81, -0.63, t) * ramp(-0.02, -0.45, t);
    if (open_box(p, win.xy, win.z) > 0.0) {
        emerge = ramp(-1.81, -0.63, t) * ramp(-0.02, -0.45, t);
    }

    // Untouched wallpaper is alpha 0; its shadow is black with matching alpha.
    vec4 desk = vec4(0.0);
    if (ra < 1.0) {
        desk = vec4(0.0, 0.0, 0.0, 0.375 * emerge * open_soft_shadow(p));
    }
    out_s.color = desk;

    if (border < -0.8 || until > 0.36 || ra < 0.002) {
        return out_s;
    }
    if (until < -0.395) {
        out_s.color = ink + desk * (1.0 - ra);
        return out_s;
    }

    // Reveal-front gradient: central differences 5 px apart, unit normal and speed.
    float gxa = open_map(p + vec2(2.5, 0.0)).x;
    float gxb = open_map(p - vec2(2.5, 0.0)).x;
    float gya = open_map(p + vec2(0.0, 2.5)).x;
    float gyb = open_map(p - vec2(0.0, 2.5)).x;
    vec2 grad = vec2(gxa - gxb, gya - gyb) / 5.0;
    float m = max(length(grad), 1e-6);
    vec2 dir = grad / m;
    float speed = mix(232.0, clamp(1.0 / m, 122.0, 360.0), 0.46);
    float dx = dir.x;
    float dy = dir.y;

    vec4 pm = open_paper_material(p + vec2(317.0, 274.0));
    float crack = pm.x;
    float pulp = pm.y;
    float coarse = pm.z;
    float fine = pm.w;

    float gr = n(p.x + p.y * 0.32, p.y * 1.9, 3.0) + 0.54 * fine;
    float rag = 0.58 * gr + 0.49 * pulp;
    float radial = until * speed + rag;
    float tail = ramp(-0.39, -0.145, until + 0.036 * a.z);
    float rim = tail * (4.5 + 3.7 * a.z + 2.2 * coarse + 1.7 * rag);
    float d = max(radial, -border + rim - (1.0 - tail) * 9.0);
    float local = ramp(-2.54, -2.29, t) * tail;
    float curl = sat((0.46 + 0.61 * a.z + 0.28 * n(p.x - 324.0, p.y, 36.0)) * tuning.z / 0.8);
    float width = (2.0 + 29.0 * curl * curl) * (1.0 + 0.17 * n(p.x, p.y, 12.0));
    float brittle = crack * ramp(18.0, 2.0, d) * ramp(0.22, 0.74, pulp + 0.45 * coarse + 0.12 * fine);
    float edge = d - 3.1 * brittle;
    float paperMask = ramp(-0.8, 0.73, edge);
    float lift = ramp(width + 10.0, 2.0, d) * curl;

    float shadow = ramp(0.0, -4.0, d) * ramp(-61.0, -17.0, d);
    if (shadow > 0.0) {
        shadow *= open_recess(p, t);
    }
    float layerShadow = ramp(-28.0, 0.0, d) * ramp(2.0, 0.0, d);
    // Depth is a displaced cast shadow onto the ink.
    vec3 below = ink.rgb * (1.0 - local * (0.65 * shadow + 0.33 * layerShadow));
    float flip = ramp(width + 1.2, width - 0.6, d) * ramp(0.8, 4.6, d) * ramp(0.2, 0.64, curl);

    float toast = d + 4.2 * coarse + 2.6 * pulp + 0.59 * gr;
    float drying = ramp(34.0, 13.0, toast) * ramp(0.25, 0.12, until);
    // Neutral stock stands in for the wallpaper-derived paper colour.
    vec3 paper = vec3(0.52, 0.46, 0.38);
    vec3 raw = vec3(0.64, 0.432, 0.236) * (0.74 + 0.46 * luma(paper) + 0.18 * pulp + 0.084 * gr);
    vec3 dark = vec3(0.112, 0.088, 0.071) * (0.97 + 0.41 * pulp + 0.29 * gr - 0.51 * crack);
    vec3 burnt = mix(raw, vec3(0.29, 0.142, 0.054) * (1.0 + 0.28 * gr + 0.32 * coarse), ramp(24.0, 12.0, toast));
    burnt = mix(burnt, dark, ramp(17.0, 8.0, toast));
    vec4 surface4 = mix(vec4(0.0), vec4(burnt, 1.0), drying);

    float underside = sat(0.71 - 0.16 * dy - 0.16 * dx + 0.18 * gr + 0.07 * pulp - 0.23 * crack);
    vec3 fold = vec3(0.72, 0.583, 0.416) * underside;
    fold = mix(fold, dark, ramp(width * 0.8 + 2.3, 1.9, d + 1.7 * pulp + gr));
    float kLift = 1.0 - 0.55 * lift * ramp(width + 12.0, width, d); surface4 = vec4(surface4.rgb * kLift, 1.0 - (1.0 - surface4.a) * kLift);
    surface4 = mix(surface4, vec4(fold, 1.0), flip);
    float grey = ramp(13.0, 3.0, d) * ramp(-0.025, 0.51, coarse + 0.42 * gr + 0.38 * pulp) * (1.0 - 0.68 * crack);
    surface4 = mix(surface4, vec4(vec3(0.47, 0.423, 0.374) * (0.81 + 0.23 * gr), 1.0), grey * 0.83);

    float tf = clock.y;
    float flick = 0.2 * n(p.x, p.y + tf * 70.0, 9.0) + 0.23 * n(p.x - 31.0 * tf, p.y + tf * 89.0, 29.0);
    float ember = local * (0.40 + 0.69 * a.y + flick + 0.33 * pulp + 0.15 * gr);
    float heat = sat(ember) * (1.36 * ramp(4.6, 0.3, abs(edge - 1.2))
                             + 0.47 * crack * ramp(21.0, 3.0, d)
                             + 0.18 * ramp(13.0, 3.0, d));
    vec3 light = fire_tint(vec3(1.22, 0.178, 0.012) * heat + vec3(0.51, 0.52, 0.097) * (heat * heat));
    vec4 top4 = mix(vec4(0.0), surface4, local); float kHeat = 1.0 - 0.71 * sat(heat); top4 = vec4(top4.rgb * kHeat, 1.0 - (1.0 - top4.a) * kHeat); top4.rgb += light; vec4 layered = mix(vec4(below, ra), top4 * ra, paperMask); out_s.color = layered + desk * (1.0 - ra);

    float glow = heat * ra * paperMask * 1.21;
    float core = ramp(0.055, 0.005, until) * ramp(-0.065, -0.015, until);
    float lip = ramp(14.0, 3.0, border) * ramp(0.007, -0.066, until) * ramp(-0.257, -0.091, until + 0.027 * a.z);
    float catchFire = max(core, lip) * local * ra * (0.43 + 0.54 * ramp(-2.26, -1.83, t));
    float hot = ramp(0.24, 0.84, a.y + flick + 0.085 * pulp);
    out_s.feed = vec4(
        catchFire * hot * 0.89,
        catchFire * (0.17 + 0.42 * hot),
        local * ramp(0.136, 0.018, abs(until)) * (0.13 + 0.49 * a.y),
        glow);
    return out_s;
}
