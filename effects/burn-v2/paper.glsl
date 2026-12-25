// Trail paper: contacts.py inputs() (close=0) and paper.cuh paper() (close=0), per pixel.
// Included after common.glsl by trail_fuel.frag and trail_sheet.frag.

uniform highp sampler2D t_sheet;

struct Surface {
    vec4 color; // premultiplied ink, alpha = presence
    vec4 feed;  // fuel, vapour, smoke, glow
};

// Sheet mirrors paper.cuh: a = start, stop, extent, intensity; b = clean, den, cracks, big.
struct Sheet {
    vec4 a;
    vec4 b;
};

// Original wallpaper at desktop logical position q. Defined by each stage file.
vec3 wall_at(vec2 q);

// numpy grain(w,h,s,t): feature size s across and t down. Same lattice as common grain().
float grain_st(vec2 q, float s, float t, float salt) {
    return 1.9 * noise((q.x + 131.0 * salt) / s, (q.y - 71.0 * salt) / t);
}

// Voronoi edge distance, copied from open_surface.glsl vor().
float paper_vor(vec2 q) {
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

// Paper material (x = crack, y = pulp, z = soot, w = fine), copied from open_surface.glsl.
vec4 paper_material(vec2 q) {
    float x = floor(q.x);
    float y = floor(q.y);
    float fine = float(lattice(int(x), int(y)));
    float a = n(x, y, 2.8);
    float b = n(x + 308.0, y, 9.5);
    float d = n(x - 161.0, y, 18.0);
    float e = n(x, y, 44.0);
    float X = x + 13.0 * n(x, y + 244.0, 33.0) + 4.0 * b + a * 1.2 + 0.52 * fine;
    float Y = y + 13.0 * n(x + 461.0, y, 27.0) + 4.0 * n(x - 91.0, y, 7.0) + 1.1 * n(x + 17.0, y, 2.4);
    float k = paper_vor(vec2(X * 0.046, Y * 0.062));
    float l = paper_vor(vec2(X * 0.14, Y * 0.13));
    float crack = max(ramp(0.073, 0.003, k), 0.81 * ramp(0.13, 0.0, l) * sat(0.4 + d + b));
    float pulp = 0.28 * fine + 0.22 * a + 0.23 * b + 0.18 * d + 0.17 * e;
    float soot = 0.53 * d + 0.4 * b + 0.31 * a + 0.16 * fine + 0.5 * e;
    return vec4(crack, pulp, soot, fine);
}

// paper.cuh tearField(x, y): x = cell edge, y = salt, zw = offset inside the cell.
vec4 tearField(vec2 q) {
    float x = q.x;
    float y = q.y;
    float X = (x + 18.0 * n(x, y - 70.0, 80.0) + 7.0 * n(x + 30.0, y, 27.0) +
        2.4 * n(x - 23.0, y, 9.0) + 1.17 * n(x, y, 3.7) + 0.73 * float(lattice(int(x), int(y)))) / 116.0;
    float Y = (y + 17.0 * n(x - 231.0, y, 75.0) + 6.0 * n(x, y + 117.0, 26.0) +
        2.2 * n(x, y, 8.0) + 1.2 * n(x, y + 217.0, 4.0) + 0.82 * float(lattice(int(y), int(x)))) / 104.0;
    int i = int(floor(X));
    int j = int(floor(Y));
    float a = 80.0;
    float b = 80.0;
    float f = 0.0;
    float tx = 0.0;
    float ty = 0.0;
    for (int a0 = 0; a0 < rounds(5); a0++) {
        for (int b0 = 0; b0 < rounds(5); b0++) {
            int u = i - 2 + a0;
            int k = j - 2 + b0;
            float dx = X - float(u) - 0.5 - 0.52 * float(lattice(k, u));
            float dy = Y - float(k) - 0.5 - 0.52 * float(lattice(u, k + 943));
            float h = dx * dx + dy * dy + 0.085 * float(lattice(u - 47, k));
            if (h < a) {
                b = a;
                a = h;
                f = float(lattice(u + 17, k - 613));
                tx = dx;
                ty = dy;
            } else {
                b = min(b, h);
            }
        }
    }
    return vec4(46.0 * (b - a), f, tx, ty);
}

// Bilinear read of t_sheet over touched texels only. False = never touched: no noise is evaluated.
bool sheetState(vec2 q, out vec4 st) {
    bool below = under_window(q, false);
    ivec2 size = textureSize(t_sheet, 0);
    vec2 tc = (q - visual_logical_screen.xy) / visual_logical_screen.zw * vec2(size) - 0.5;
    ivec2 i0 = ivec2(floor(tc));
    vec2 f = tc - vec2(i0);
    vec4 acc = vec4(0.0);
    float wsum = 0.0;
    for (int dy = 0; dy < 2; dy++) {
        for (int dx = 0; dx < 2; dx++) {
            ivec2 texel = clamp(i0 + ivec2(dx, dy), ivec2(0), size - 1);
            vec4 s4 = texelFetch(t_sheet, texel, 0);
            // Cells are wider than a pixel: beside a window, skip those it still presses on.
            // The deposit's last step lies 1/16 tick back.
            if (!below && s4.y >= trail_clock.x - 0.07 * trail_clock.y) continue;
            float w = (dx == 0 ? 1.0 - f.x : f.x) * (dy == 0 ? 1.0 - f.y : f.y);
            if (s4.y > -99.0) {
                acc += s4 * w;
                wsum += w;
            }
        }
    }
    if (wsum < 0.0001) {
        st = vec4(0.0, -100.0, 0.0, 0.0);
        return false;
    }
    st = acc / wsum; // x = contact, y = exit, z = inside distance, w = stretch
    return true;
}

// contacts.py inputs() close=0, per pixel. st = (contact, exit, distance, _).
Sheet sheetFrom(vec4 st, vec2 q) {
    float contact = st.x;
    float exit = st.y;
    float d = st.z;
    float dwell = sat(exit - contact);
    float start = exit - 0.005;

    float rough = 4.0 * grain(q, 23.0, 1.0) + 2.0 * grain(q, 7.0, 2.0) + 0.9 * grain(q, 2.0, 3.0);
    float den = 0.81 * grain(q, 111.0, 4.0) + 0.53 * grain(q, 51.0, 5.0) + 0.29 * grain(q, 21.0, 6.0) + rough * 0.051;
    float border = rough * 0.79 + den * 5.5;
    float extent = min(max(0.81 * d, d + border - 6.0), max(9.0 + rough, (den + 1.46 + 0.58 * (dwell - 0.6)) * 35.0));
    extent = min(extent, d + 0.4);

    // warp() as in contacts.py: the 72x55 term is sampled at qw. f(136,102) is anisotropic.
    vec2 qw = q + vec2(9.0*grain(q, 67.0, 22.0) + 3.0*grain(q, 14.0, 23.0), 9.0*grain(q, 70.0, 24.0) + 3.0*grain(q, 14.0, 25.0));
    float cracks = 0.84 * grain_st(qw, 72.0, 55.0, 7.0) + 0.42 * grain(q, 34.0, 8.0) + 0.193 * grain(q, 12.0, 9.0) +
        0.076 * grain(q, 5.0, 10.0) + 0.04 * grain(q, 2.0, 11.0) + 0.012 * grain(q, 1.0, 12.0);
    float big = grain_st(q, 136.0, 102.0, 13.0);
    float sheet = cracks + 0.39 * big;
    float linger = sat(0.48 + 0.306 * sheet);
    float fuel = clamp((0.122 + 0.956 * linger + 0.164 * dwell + 0.114 * sheet) * (0.54 + 0.46 * sat(d / 17.0)), 0.135, 1.28);
    float stop = start + fuel;

    float ignition = sat(0.18 + 0.47 * grain(q, 68.0, 14.0) + 0.36 * grain(q, 26.0, 15.0) +
        0.15 * grain(q, 11.0, 16.0) + 0.11 * den);
    float intensity = ignition * sat(fuel * 2.0) * sat(extent * 0.095);

    float dust = 0.27 + 0.21 * grain(q, 62.0, 17.0) + 0.10 * grain(q, 25.0, 18.0) + 0.071 * grain(q, 9.0, 19.0) +
        0.043 * grain(q, 3.0, 20.0) + 0.021 * grain(q, 1.0, 21.0);
    float clean = start + min(1.49, max(fuel + 0.133, 0.866 + dust * 0.69 + 0.052 * big));

    Sheet p;
    p.a = vec4(start, stop, extent > 0.0 ? extent : -100.0, intensity);
    p.b = vec4(clean, den, cracks, big);
    return p;
}

// Time at q on the study's clock: the sheet burns st.w times slower than it did there.
float sheet_time(vec4 st) {
    float start = st.y - 0.005;
    return start + (trail_clock.x - start) / st.w;
}

// paper.cuh lift(p, time).
float lift(Sheet p, float time) {
    float age = time - p.a.x;
    float left = p.a.y - time;
    if (age < 0.0 || left < 0.0 || p.a.z < 0.0) return 0.0;
    float h = (0.65 + 0.32 * p.b.w + 0.20 * p.b.z) * ramp(0.0, 0.08, age);
    return (2.0 + 10.0 * sat(h)) * max(ramp(0.35, -0.09, left), ramp(19.0, -3.0, p.a.z) * ramp(0.0, 0.6, age)) *
        ramp(0.0, 0.02, left);
}

// lift() of the neighbour at q. Untouched neighbours and age<0 return 0 before any noise,
// which is exactly what lift() returns for them.
float lift_at(vec2 q) {
    vec4 st;
    if (!sheetState(q, st)) return 0.0;
    float time = sheet_time(st);
    if (time - (st.y - 0.005) < 0.0) return 0.0;
    return lift(sheetFrom(st, q), time);
}


// paper.cuh paper() with close = 0, at sheet time t.
Surface paper(vec2 q, vec3 orig, Sheet p, bool pressed, float t, float stretch) {
    Surface out_s;
    out_s.color = vec4(0.0);
    out_s.feed = vec4(0.0);

    float x = floor(q.x);
    float y = floor(q.y);
    float age = t - p.a.x;
    float left = p.a.y - t;
    float dist = p.a.z;
    // Only residue follows the new clock; the hot edge still cools on the study clock.
    float heatLeft = p.b.x - t;
    float late = char_lifetime > 0.0 ? char_lifetime + left * stretch : heatLeft;
    if ((age < 0.0 && !pressed) || dist < 0.0 || late < -0.035) return out_s;
    float since = max(age, 0.0);
    age = since + 0.097;

    vec4 tex = paper_material(vec2(x, y));
    float crack = tex.x;
    float pulp = tex.y;
    float soot = tex.z;
    float fine = tex.w;
    float lint = n(x + y * 0.33, 2.44 * y, 3.53) + 0.57 * fine;
    float grit = 0.40 * lint + 0.59 * pulp + 0.22 * n(x, y, 5.0) + 0.094 * fine;
    float flecks = ramp(0.42, 0.93, grit + 0.26 * soot);
    float scorch = 0.58 * n(x + 113.0, y, 31.0) + 0.44 * n(x, y - 31.0, 14.0) + 0.36 * soot;
    float flint = ramp(0.43, 0.74, scorch + 0.41 * grit);
    float margin = ramp(3.0, 10.0, dist - 6.6 * scorch - 1.96 * grit - 12.0 * p.b.y - 3.5 * p.b.z);
    float fade = char_lifetime > 0.0 ? ramp(0.0, min(0.15, char_lifetime), late) : ramp(-0.012, 0.028, late + 0.019 * grit);
    float presence = ramp(0.0, 0.039, age) * fade;
    presence *= mix(0.95 + 0.05 * margin, margin, ramp(0.021, 0.182, since));

    float heat = ramp(0.0, 0.103, age);
    float lifts[7];
    for (int i = 0; i < rounds(7); i++) {
        vec2 o = i == 0 ? vec2(-1.0, -2.0) : i == 1 ? vec2(-3.0, -5.0) : i == 2 ? vec2(-4.0, -9.0) : i == 3 ? vec2(2.0, 0.0) : i == 4 ? vec2(-2.0, 0.0) : i == 5 ? vec2(0.0, 2.0) : vec2(0.0, -2.0);
        lifts[i] = lift_at(q + o);
    }
    float shadow = sat(0.38 * lifts[0] + 0.17 * lifts[1] + 0.055 * lifts[2]);
    float dx = lifts[3] - lifts[4];
    float dy = lifts[5] - lifts[6];
    vec4 cut = tearField(vec2(x, y));
    float dev = ramp(0.0, 0.43, age + 0.19 * (0.45 + cut.y));
    float tear = dev * ramp(-0.75, 0.42, n(x + 87.0, y, 53.0) + 0.38 * p.b.w + 0.38 * cut.y);
    float seam = cut.x - ((4.75 + 2.25 * cut.y) * tear + 0.32 * heat) + 0.69 * grit;
    float backing = ramp(0.016, 0.076, late + 0.052 * scorch + 0.035 * grit);
    vec3 coal = vec3(0.077, 0.068, 0.063) * (0.91 + 0.49 * grit + 0.33 * soot - 0.39 * crack);
    vec3 ash = vec3(0.485, 0.458, 0.424) * (0.83 + 0.28 * grit + 0.11 * fine - 0.42 * crack);
    float cool = ramp(0.01, -0.47, left);
    float grey = ramp(0.09, 0.86, scorch + 0.38 * grit + 0.11 * soot + 0.33 * cool);
    vec3 residue = mix(coal, ash, sat(0.066 + 0.62 * grey + 0.17 * flecks) * (1.0 - 0.78 * crack));
    vec3 ground = mix(orig * (1.0 - 0.46 * shadow), char_tint(residue) * (1.0 - 0.70 * shadow), backing);

    float z = lift(p, t);

    float outer = dist * 1.12;
    float rip = min(outer, seam + 30.0 * (1.0 - ramp(0.01, 0.47, tear)));
    rip = min(rip, dist - 5.83 * scorch - 11.8 * p.b.y - 3.7 * p.b.z + 5.0);
    float edge = min(left * 94.0, rip);
    float bend = sat(0.40 + 0.29 * cut.y - 0.55 * cut.w + 0.39 * cut.z + 0.51 * n(x, y, 72.0) +
        0.16 * p.b.y + 0.15 * scorch);
    float width = (0.56 + 15.4 * bend * bend) * ramp(0.01, 0.39, age + 0.051);
    float curl = ramp(width + 0.83, width - 0.57, edge + 0.52 * grit) * ramp(0.25, 0.73, bend) * heat;
    float rolled = sat(edge / max(0.5, width));
    float lit = 0.89 - 0.14 * cut.w + 0.11 * cut.z + 0.09 * grit + 0.052 * dx + 0.039 * dy;
    // Offset print sample, as the demo's tap(wall, ...).
    vec3 print = wall_at(vec2(x + dx * 0.42 + cut.z * dev * 10.0, y + dy * 0.48 + z + cut.w * dev * 13.0));

    float tone = luma(print);
    float toast = edge + 3.26 * grit + 5.36 * scorch + 0.16 * width;
    float dry = ramp(39.0, 12.0, toast) * heat;
    float crisp = ramp(20.0, 8.0, toast) * heat;
    float pale = ramp(0.18, 0.91, scorch + 0.42 * grit);
    vec3 stock = vec3(0.534, 0.451, 0.347) * (0.476 + 1.40 * tone + 0.19 * cut.y + 0.14 * grit);
    vec3 brown = vec3(0.416, 0.246, 0.123) * (0.51 + 0.87 * tone + 0.17 * grit + 0.12 * soot);
    vec3 seasoned = mix(print, stock, ramp(0.001, 0.12, age) * 0.94);
    vec3 toasted = mix(seasoned, brown, dry);
    vec3 carbon = vec3(0.111, 0.089, 0.074) * (0.94 + 0.45 * grit + 0.22 * scorch - 0.38 * crack);
    vec3 page = mix(toasted, carbon, crisp);
    float blister = ramp(0.64, 0.05, left) * heat;
    float ashed = sat((0.18 + 0.68 * blister) * pale + 0.42 * flint * blister + 0.22 * flecks);
    page = mix(page, ash, ashed * heat);
    float split = crack * (0.08 + 0.46 * crisp + 0.19 * blister);
    page = page * (sat(lit) * (1.0 - split) * (1.0 - 0.51 * ramp(width + 8.0, width, edge) * heat * bend));
    float diffuse = 0.69 + 0.19 * cut.z - 0.19 * cut.w + 0.25 * grit + 0.09 * scorch - 0.28 * crack;
    vec3 underside = mix(vec3(0.319, 0.22, 0.129), vec3(0.765, 0.684, 0.549), sat(bend * 0.85 + scorch * 0.55)) * diffuse;
    float black = ramp(0.72, 0.15, rolled + 0.16 * grit + 0.11 * soot) + 0.24 * crack;
    page = mix(page, mix(underside, carbon, sat(black)), curl);
    float tears = ramp(0.29, 0.036, left + 0.042 * soot) * heat * crack;
    float paper_alpha = ramp(-0.012, 0.012, left - 0.019 * tears) * ramp(-0.62, 0.62, seam);

    float flame = p.a.w * (1.0 - 0.76 * ramp(1.15, 1.73, age));
    float flicker = n(x + 31.0 * trail_clock.x, y - 65.0 * trail_clock.x, 12.0) * 0.26 + n(x, y + 21.0 * trail_clock.x, 4.0) * 0.19;
    float rim = left + 0.021 * pulp - 0.034 * tears;
    float focus = ramp(0.071, 0.0, abs(rim));
    float spread = ramp(0.32, 0.037, abs(rim));
    float hot = sat(0.57 + 0.34 * soot + 0.63 * flame + flicker + 0.18 * fine);
    float coalLight = heat * hot * (0.98 * focus + 0.51 * spread * crack + 0.21 * spread);
    float lateLight = ramp(-0.72, -0.12, left) * ramp(0.08, -0.095, left) * sat(0.6 + flicker + 0.31 * fine + soot * 0.5) * crack;
    float seamHeat = ramp(1.89, 0.08, abs(seam)) * tear * ramp(0.0, 0.26, left) *
        sat(0.24 + 0.92 * soot + 0.4 * flame + flicker + 0.28 * grit);
    float temp = coalLight + lateLight * 0.95 + seamHeat;
    float activeHeat = char_lifetime > 0.0 ? ramp(-0.012, 0.028, heatLeft + 0.019 * grit) : 1.0;
    temp *= activeHeat;

    vec3 burned = mix(ground, char_tint(page), paper_alpha);
    vec3 ember = fire_tint(vec3(1.0, 0.098, 0.008) * ramp(0.0, 0.86, temp) + vec3(0.34, 0.68, 0.145) * ramp(0.5, 1.64, temp));
    // char_opacity fades the burnt sheet; its embers keep glowing.
    vec3 ink = burned * (1.0 - 0.75 * sat(temp)) * char_opacity + ember;

    float burning = ramp(0.215, 0.015, left) * ramp(-0.093, 0.014, left) * ramp(0.037, 0.12, since);
    float fuel = burning * flame;
    float vapour = heat * sat(0.43 + hot) * ramp(0.13, 0.0, abs(left)) * (0.17 + 0.83 * flame);
    float smoke = heat * ramp(0.44, 0.02, abs(left + 0.07)) * sat(0.38 + soot) * sat(0.22 + flame);

    // Premultiplied: untouched wallpaper keeps alpha 0 and shows through.
    out_s.color = vec4(ink * presence, char_opacity * presence);
    out_s.feed = vec4(vec3(fuel, vapour, smoke) * activeHeat, presence * temp);
    return out_s;
}

Surface trail_surface(vec2 q, vec3 wall) {
    // Only the torn edge of a moving window shows the paper below it.
    if (under_window(q, true)) return Surface(vec4(0.0), vec4(0.0));
    Surface none;
    none.color = vec4(0.0);
    none.feed = vec4(0.0);
    vec4 st;
    if (!sheetState(q, st)) return none;
    // Covered by the window this tick: pressed, not yet ignited.
    bool pressed = st.y >= trail_clock.x - 1.5 * trail_clock.y;
    Surface s = paper(q, wall, sheetFrom(st, q), pressed, sheet_time(st), st.w);
    if (pressed) s.feed = vec4(0.0);
    float reach = trail_reach(q, 0.0);
    s.color *= reach;
    s.feed *= reach;
    return s;
}
