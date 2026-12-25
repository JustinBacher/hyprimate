// Closing half of the Burn window. Concatenated after common.glsl and open_surface.glsl,
// so Surface, w_map, open_map, open_paper_material, sat, ramp, lattice, n, grain and luma
// are already declared. Study grid: g = p * (680, 384) / win.xy, the grid of window.cuh
// and consume.py. Map times compare against clock.x; animated noise uses clock.y.

vec4 print_at(vec2 p);

const vec2 close_study = vec2(680.0, 384.0);
// Neutral stock that stands in for the wallpaper print.
const vec3 close_stock = vec3(0.52, 0.46, 0.38);

// a: start, stop, depth, amp.  b: clean, thickness, cracks (noise 28), big (noise 101).
struct close_Sheet {
    vec4 a;
    vec4 b;
};

vec2 close_to_study(vec2 p) {
    return p * close_study / win.xy;
}

vec2 close_to_px(vec2 g) {
    return g * win.xy / close_study;
}

// Loss time at study point g: open_map takes window pixels.
float close_loss(vec2 g) {
    return open_map(close_to_px(g)).x;
}

// consume.py soot map at g, from the loss time and the grain fields.
close_Sheet close_sheet(vec2 g) {
    float loss = close_loss(g);
    float progress = clamp(0.54 + 0.29 * grain(g, 45.0, 1.0) + 0.15 * grain(g, 14.0, 2.0)
        + 0.11 * grain(g, 5.0, 3.0) + 0.039 * grain(g, 2.0, 4.0), 0.0, 1.0);
    float cover = clamp(0.47 + 0.42 * grain(g, 62.0, 5.0) + 0.29 * grain(g, 18.0, 6.0)
        + 0.13 * grain(g, 7.0, 7.0), 0.0, 1.0);
    float D = min(min(g.x, close_study.x - 1.0 - g.x), min(g.y, close_study.y - 1.0 - g.y));
    float start = loss - 0.018;
    float stop = loss + 0.065 + 0.294 * progress + 0.079 * cover;
    float dull = stop + 0.091 + 0.269 * cover + 0.081 * grain(g, 12.0, 8.0) + 0.027 * grain(g, 3.0, 9.0);
    float thickness = 0.65 * grain(g, 104.0, 12.0) + 0.42 * grain(g, 49.0, 13.0)
        + 0.343 * grain(g, 24.0, 14.0) + 0.285 * grain(g, 12.0, 15.0)
        + 0.22 * grain(g, 5.0, 16.0) + 0.145 * grain(g, 2.0, 17.0);
    float depth = min(2.0 + D * 0.86, 7.0 + 38.0 * cover);
    float amp = 0.48 * cover * clamp(0.24 + 0.53 * grain(g, 65.0, 10.0) + 0.22 * grain(g, 13.0, 11.0), 0.0, 1.0);
    close_Sheet s;
    s.a = vec4(start, stop, depth, amp);
    s.b = vec4(max(dull, stop + 0.085), thickness, grain(g, 28.0, 18.0), grain(g, 101.0, 19.0));
    return s;
}

// paper.cuh lift().
float close_lift(close_Sheet p, float t) {
    float age = t - p.a.x;
    float left = p.a.y - t;
    if (age < 0.0 || left < 0.0 || p.a.z < 0.0) {
        return 0.0;
    }
    float h = (0.65 + 0.32 * p.b.w + 0.20 * p.b.z) * ramp(0.0, 0.08, age);
    return (2.0 + 10.0 * sat(h))
        * max(ramp(0.35, -0.09, left), ramp(19.0, -3.0, p.a.z) * ramp(0.0, 0.6, age))
        * ramp(0.0, 0.02, left);
}

float close_lift_at(vec2 g, float t) {
    return close_lift(close_sheet(g), t);
}

// paper.cuh tearField(), ported exactly. x seam distance, y tear id, zw inside offsets.
vec4 close_tear_field(vec2 q) {
    float x = q.x;
    float y = q.y;
    float X = (x + 18.0 * n(x, y - 70.0, 80.0) + 7.0 * n(x + 30.0, y, 27.0) + 2.4 * n(x - 23.0, y, 9.0)
        + 1.17 * n(x, y, 3.7) + 0.73 * lattice(int(x), int(y))) / 116.0;
    float Y = (y + 17.0 * n(x - 231.0, y, 75.0) + 6.0 * n(x, y + 117.0, 26.0) + 2.2 * n(x, y, 8.0)
        + 1.2 * n(x, y + 217.0, 4.0) + 0.82 * lattice(int(y), int(x))) / 104.0;
    int ci = int(floor(X));
    int cj = int(floor(Y));
    float a = 80.0;
    float b = 80.0;
    float f = 0.0;
    float tx = 0.0;
    float ty = 0.0;
    for (int a0 = 0; a0 < rounds(5); a0++) {
        for (int b0 = 0; b0 < rounds(5); b0++) {
            int u = ci - 2 + a0;
            int k = cj - 2 + b0;
            float dx = X - float(u) - 0.5 - 0.52 * lattice(k, u);
            float dy = Y - float(k) - 0.5 - 0.52 * lattice(u, k + 943);
            float h = dx * dx + dy * dy + 0.085 * lattice(u - 47, k);
            if (h < a) {
                b = a;
                a = h;
                f = lattice(u + 17, k - 613);
                tx = dx;
                ty = dy;
            } else {
                b = min(b, h);
            }
        }
    }
    return vec4(46.0 * (b - a), f, tx, ty);
}

// Coverage field: x signed distance d, y live, z fold (bend), w alpha times edge ramp.
vec4 close_field(vec2 p) {
    if (p.x < 0.0 || p.y < 0.0 || p.x >= win.x || p.y >= win.y) {
        return vec4(-300.0, 0.0, 0.0, 0.0);
    }
    vec2 g = close_to_study(p);
    vec4 st = open_map(p); // loss, hot, bend
    float alpha = print_at(p).a;
    float t = clock.x;
    float d = (st.x - t) * 279.0;
    d += 0.53 * n(g.x * 0.59, g.y, 1.33) * ramp(14.0, 1.0, abs(d));
    float live = (0.35 + 0.63 * st.y) * ramp(51.0, 8.0, abs(d));
    return vec4(d, live, st.z, alpha * ramp(-0.97, 1.24, d));
}

// Shadow tap: surviving print coverage where loss > clock.x.
float close_tap(vec2 p) {
    if (p.x < 0.0 || p.y < 0.0 || p.x >= win.x || p.y >= win.y) {
        return 0.0;
    }
    float loss = texelFetch(w_map, ivec2(p * close_study / win.xy), 0).x;
    return float(loss > clock.x);
}

// 24-tap spiral shadow with the demo radius profile.
float close_shadow(vec2 p) {
    vec2 k = win.xy / close_study;
    float acc = 0.16 * close_tap(p + vec2(0.0, -9.0) * k);
    for (int j = 0; j < rounds(24); j++) {
        float jf = float(j) * 56.0 / 24.0;
        float w = jf * 2.39996;
        float rad = 2.0 + 0.506 * jf + 0.0061 * jf * jf;
        acc += (0.84 / 24.0) * close_tap(p + vec2(sin(w) * rad, -14.0 + cos(w) * rad) * k);
    }
    return acc;
}

// paper() with close = 1. Returns premultiplied backing (alpha = presence); writes
// the paper source to src and the paper glow to glow.
vec4 close_paper(vec2 p, vec2 g, out vec4 src, out float glow) {
    src = vec4(0.0);
    glow = 0.0;
    float t = clock.x;
    float ta = clock.y;
    close_Sheet s = close_sheet(g);
    float age = t - s.a.x;
    float left = s.a.y - t;
    float dist = s.a.z;
    float late = s.b.x - t;
    if (age < 0.0 || dist < 0.0 || late < -0.035) {
        return vec4(0.0);
    }
    float since = max(age, 0.0);

    vec4 tex = open_paper_material(p); // crack, pulp, soot, fine
    float crack = tex.x;
    float pulp = tex.y;
    float soot = tex.z;
    float fine = tex.w;
    float x = g.x;
    float y = g.y;
    float lint = n(x + y * 0.33, 2.44 * y, 3.53) + 0.57 * fine;
    float grit = 0.40 * lint + 0.59 * pulp + 0.22 * n(x, y, 5.0) + 0.094 * fine;
    float flecks = ramp(0.42, 0.93, grit + 0.26 * soot);
    float scorch = 0.58 * n(x + 113.0, y, 31.0) + 0.44 * n(x, y - 31.0, 14.0) + 0.36 * soot;
    float flint = ramp(0.43, 0.74, scorch + 0.41 * grit);
    float presence = ramp(0.0, 0.039, age) * ramp(-0.012, 0.028, late + 0.019 * grit);
    presence *= ramp(0.0, 1.25, dist);
    float heat = ramp(0.0, 0.103, age);
    float shadow = 0.0;
    vec2 off[3] = vec2[3](vec2(-1.0, -2.0), vec2(-3.0, -5.0), vec2(-4.0, -9.0));
    float wt[3] = float[3](0.38, 0.17, 0.055);
    for (int i = 0; i < 3; i++) {
        vec2 o = off[i];
        shadow += wt[i] * close_lift_at(g + o, t);
    }
    shadow = sat(shadow);

    vec4 cut = close_tear_field(g);
    float dev = ramp(0.0, 0.43, age + 0.19 * (0.45 + cut.y));
    float tear = dev * ramp(-0.75, 0.42, n(x + 87.0, y, 53.0) + 0.38 * s.b.w + 0.38 * cut.y);
    float seam = cut.x - ((4.75 + 2.25 * cut.y) * tear + 0.32 * heat) + 0.69 * grit;

    float backing = ramp(0.016, 0.076, late + 0.052 * scorch + 0.035 * grit);
    vec3 coal = vec3(0.077, 0.068, 0.063) * (0.91 + 0.49 * grit + 0.33 * soot - 0.39 * crack);
    vec3 ash = vec3(0.485, 0.458, 0.424) * (0.83 + 0.28 * grit + 0.11 * fine - 0.42 * crack);
    float cool = ramp(0.01, -0.47, left);
    float grey = ramp(0.09, 0.86, scorch + 0.38 * grit + 0.11 * soot + 0.33 * cool);
    vec3 residue = mix(coal, ash, sat(0.066 + 0.62 * grey + 0.17 * flecks) * (1.0 - 0.78 * crack));
    vec3 orig = close_stock;
    vec3 ground = mix(orig * (1.0 - 0.46 * shadow), char_tint(residue) * (1.0 - 0.70 * shadow), backing);

    float z = close_lift(s, t);
    float dx = 0.0;
    float dy = 0.0;
    vec2 axis[2] = vec2[2](vec2(1.0, 0.0), vec2(0.0, 1.0));
    for (int i = 0; i < 2; i++) {
        vec2 o = axis[i] * 2.0;
        float lift = close_lift_at(g + o, t) - close_lift_at(g - o, t);
        if (i == 0) dx = lift; else dy = lift;
    }
    float outer = dist * 1.12;
    float rip = min(outer, seam + 30.0 * (1.0 - ramp(0.01, 0.47, tear)));
    float edge = min(left * 94.0, rip);
    float bend = sat(0.40 + 0.29 * cut.y - 0.55 * cut.w + 0.39 * cut.z + 0.51 * n(x, y, 72.0)
        + 0.16 * s.b.y + 0.15 * scorch);
    float width = (0.56 + 15.4 * bend * bend) * ramp(0.01, 0.39, age + 0.051);
    float curl = ramp(width + 0.83, width - 0.57, edge + 0.52 * grit) * ramp(0.25, 0.73, bend) * heat;
    float rolled = sat(edge / max(0.5, width));
    float lit = 0.89 - 0.14 * cut.w + 0.11 * cut.z + 0.09 * grit + 0.052 * dx + 0.039 * dy;

    // The print under the paper is the neutral stock.
    vec3 printc = close_stock;
    float tone = luma(printc);
    float toast = edge + 3.26 * grit + 5.36 * scorch + 0.16 * width;
    float dry = ramp(39.0, 12.0, toast) * heat;
    float crisp = ramp(20.0, 8.0, toast) * heat;
    float pale = ramp(0.18, 0.91, scorch + 0.42 * grit);
    vec3 bleached = vec3(0.534, 0.451, 0.347) * (0.476 + 1.40 * tone + 0.19 * cut.y + 0.14 * grit);
    vec3 brown = vec3(0.416, 0.246, 0.123) * (0.51 + 0.87 * tone + 0.17 * grit + 0.12 * soot);
    vec3 seasoned = mix(printc, bleached, ramp(0.001, 0.12, age) * 0.94);
    vec3 toasted = mix(seasoned, brown, dry);
    vec3 carbon = vec3(0.111, 0.089, 0.074) * (0.94 + 0.45 * grit + 0.22 * scorch - 0.38 * crack);
    vec3 page = mix(toasted, carbon, crisp);
    float blister = ramp(0.64, 0.05, left) * heat;
    float ashed = sat((0.18 + 0.68 * blister) * pale + 0.42 * flint * blister + 0.22 * flecks);
    page = mix(page, ash, ashed * heat);
    float split = crack * (0.08 + 0.46 * crisp + 0.19 * blister);
    page = page * (sat(lit) * (1.0 - split) * (1.0 - 0.51 * ramp(width + 8.0, width, edge) * heat * bend));
    float diffuse = 0.69 + 0.19 * cut.z - 0.19 * cut.w + 0.25 * grit + 0.09 * scorch - 0.28 * crack;
    vec3 underside = mix(vec3(0.319, 0.22, 0.129), vec3(0.765, 0.684, 0.549), sat(bend * 0.85 + scorch * 0.55))
        * diffuse;
    float black = ramp(0.72, 0.15, rolled + 0.16 * grit + 0.11 * soot) + 0.24 * crack;
    page = mix(page, mix(underside, carbon, sat(black)), curl);

    // Seam tearing and ember light.
    float tears = ramp(0.29, 0.036, left + 0.042 * soot) * heat * crack;
    float paper_alpha = ramp(-0.012, 0.012, left - 0.019 * tears) * ramp(-0.62, 0.62, seam);
    float flame = s.a.w * (1.0 - 0.76 * ramp(1.15, 1.73, age));
    float flicker = n(x + 31.0 * ta, y - 65.0 * ta, 12.0) * 0.26 + n(x, y + 21.0 * ta, 4.0) * 0.19;
    float rim = left + 0.021 * pulp - 0.034 * tears;
    float focus = ramp(0.071, 0.0, abs(rim));
    float spread = ramp(0.32, 0.037, abs(rim));
    float hot = sat(0.57 + 0.34 * soot + 0.63 * flame + flicker + 0.18 * fine);
    float coalLight = heat * hot * (0.98 * focus + 0.51 * spread * crack + 0.21 * spread);
    float lateLight = ramp(-0.72, -0.12, left) * ramp(0.08, -0.095, left)
        * sat(0.6 + flicker + 0.31 * fine + 0.5 * soot) * crack;
    float seamHeat = ramp(1.89, 0.08, abs(seam)) * tear * ramp(0.0, 0.26, left)
        * sat(0.24 + 0.92 * soot + 0.4 * flame + flicker + 0.28 * grit);
    float temp = coalLight + 0.95 * lateLight + seamHeat;

    vec3 burned = mix(ground, char_tint(page), paper_alpha);
    vec3 ember = fire_tint(vec3(1.0, 0.098, 0.008) * ramp(0.0, 0.86, temp)
        + vec3(0.34, 0.68, 0.145) * ramp(0.5, 1.64, temp));
    // char_opacity fades the burnt sheet; its embers keep glowing.
    vec3 ink = burned * (1.0 - 0.75 * sat(temp)) * char_opacity + ember;

    // Opaque where paper is present, crumbling to alpha 0 at clean.
    vec4 out_pm = vec4(ink * presence, char_opacity * presence);

    float burning = ramp(0.215, 0.015, left) * ramp(-0.093, 0.014, left) * ramp(0.037, 0.12, since);
    float fuel = burning * flame;
    float vapour = heat * sat(0.43 + hot) * ramp(0.13, 0.0, abs(left)) * (0.17 + 0.83 * flame);
    float smoke = heat * ramp(0.44, 0.02, abs(left + 0.07)) * sat(0.38 + soot) * sat(0.22 + flame);
    src = vec4(fuel, vapour, smoke, 0.0);
    glow = presence * temp;
    return out_pm;
}

// Closing branch of windowLayer. Print over backing over shadow, premultiplied.
// feed: fuel, vapour, smoke from the window and paper; w = max of both glows.
Surface closing_surface(vec2 p) {
    Surface o;
    o.color = vec4(0.0);
    o.feed = vec4(0.0);
    if (p.x < 0.0 || p.y < 0.0 || p.x >= win.x || p.y >= win.y) {
        return o;
    }
    vec4 intact = print_at(p);
    // Nothing has reached this paper yet, and it hides whatever lies below.
    if ((open_map(p).x - clock.x) * 279.0 > 76.0 && intact.a > 0.995) {
        o.color = intact;
        return o;
    }
    vec2 g = close_to_study(p);
    float t = clock.x;

    vec4 psrc;
    float bglow;
    vec4 bk = close_paper(p, g, psrc, bglow);
    float sh = close_shadow(p) * ramp(7.0, 7.25, clock.x);
    vec4 env = vec4(bk.rgb * (1.0 - 0.375 * sh), bk.a) + vec4(0.0, 0.0, 0.0, 0.375 * sh) * (1.0 - bk.a);

    vec4 e = close_field(p);
    float d = e.x;
    float live = e.y;
    float fold = e.z;
    float alpha = e.w;
    if (d < -65.0) {
        o.color = env;
        o.feed = vec4(psrc.xyz, bglow);
        return o;
    }

    vec4 ref = print_at(p);
    vec3 refc = ref.a > 0.0 ? ref.rgb / ref.a : vec3(0.0);
    vec3 face = refc;
    float heatw = 0.0;
    vec3 wsrc = vec3(0.0);

    if (d <= 74.0) {
        vec4 grit = open_paper_material(p + vec2(109.0, 147.0));
        float cinder = grit.x;
        float rough = grit.y;
        float soot = grit.z;
        float fine = grit.w;
        vec4 st = open_map(p); // loss, hot, bend
        float hot = st.y;
        float ty = clock.y;

        float flick = 0.22 * n(g.x + 59.0 * ty, g.y + 79.0 * ty, 18.0)
            + 0.13 * n(g.x, g.y + 90.0 * ty, 6.0) + 0.059 * fine;
        float glow = sat(live + 0.31 + flick + 0.18 * fold + 0.17 * rough);
        float edge = d + 1.2 * rough + 1.25 * fold;
        float heat = glow * (ramp(5.15, -0.34, abs(edge)) + 0.36 * ramp(12.0, 1.0, abs(edge))
            + 0.46 * cinder * ramp(18.0, 4.0, d));
        float curl = sat(0.4 + 0.59 * fold + 0.22 * n(g.x, g.y, 18.0));
        float flipW = 17.0 * curl;
        float back = ramp(flipW + 0.5, flipW - 0.45, edge) * ramp(1.5, 4.5, edge);
        float bend = ramp(34.0, 2.0, d) * curl;

        vec4 peel = print_at(p + vec2(fold * bend * 7.1, 11.0 * bend) * (win.xy / close_study));
        vec3 peelc = peel.a > 0.0 ? peel.rgb / peel.a : vec3(0.0);
        vec3 ink = mix(refc, peelc, peel.a);
        float age = ramp(36.0, 3.0, edge + 2.35 * fold + rough);
        vec3 sepia = ink * vec3(1.18, 0.71, 0.39) + vec3(0.255, 0.102, 0.016) * (0.65 + rough);
        vec3 charred = vec3(0.07, 0.045, 0.036) * (1.0 + 0.6 * rough + 0.3 * fine - 0.5 * cinder) + ink * 0.12;
        vec3 stock = mix(ink, sepia, age);
        stock = mix(stock, charred, ramp(14.8, 4.6, edge + 1.42 * rough));
        float sheen = (0.49 + 0.53 * sin(2.73 * sat(edge / max(1.0, flipW))) + 0.26 * rough + 0.07 * fine)
            * (1.0 - 0.3 * cinder);
        stock = stock * (1.0 - 0.62 * ramp(flipW + 6.0, flipW, d));
        stock = mix(stock, vec3(0.73, 0.563, 0.37) * sheen, back);

        float burn = ramp(-3.0, -0.5, d) * ramp(18.0, 1.0, d) * heat;
        vec3 radiance = vec3(1.18, 0.135, 0.005) * ramp(0.0, 1.03, burn)
            + vec3(0.53, 0.72, 0.23) * ramp(0.58, 1.53, burn);
        face = stock * (1.0 - 0.84 * sat(burn)) + radiance;
        heatw = sat(heat);

        float mask = live * ref.a * (0.83 + flick) * ramp(-24.0, -4.0, d) * ramp(18.0, 2.0, d);
        float fuel = mask * 0.91 * ramp(0.17, 0.77, hot + flick + 0.21 * live);
        wsrc = vec3(fuel, sat(mask) * 0.55, sat(mask) * 0.59);
    }

    o.color = vec4(face * alpha, alpha) + env * (1.0 - alpha);
    o.feed = vec4(wsrc + psrc.xyz, max(heatw * alpha, bglow));
    return o;
}
