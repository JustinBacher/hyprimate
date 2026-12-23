// Burn arrival field. Writes w_map (ping-pong); w_map is the read side.
// clock.w == 0: opening  -> x when, y strength, z fold, w folds.
// clock.w == 1: closing  -> x loss, y hot, z bend, w raw arrival (SENT when unreached).
// clock.w == 2: zero.
//
// Shader RNG (identical in BurnMaps.hpp):
//   base = int(seed4.x * 65536.0);  draw(k) = lattice_hash(base + k, 977) * .5 + .5  in [0, 1)
//   Each texel recomputes the draws it needs; the values are the same everywhere.
//
// Opening draw table (92 draws, study ranges written as fractions of the window):
//   k0, k1       origin: x0 = win.x * (173 + 334 u0) / 680,  y0 = win.y * (112 + 160 u1) / 384
//   pressure j = 0..7, base 2 + 5j:
//     +0 dx  : PX = win.x * (45 + 590 u) / 680,   dx = PX - x0
//     +1 dy  : PY = win.y * (36 + 312 u) / 384,   dy = PY - y0
//     +2 dm  : delay multiplier .69 + .39 u
//     +3 sx  : x weight .79 + .31 u
//     +4 sy  : y weight 1 + .4 u
//   fold j = 0..9, base 42 + 5j:
//     +0 angle  2*pi*u
//     +1 pm     perp multiplier .7 + .57 u
//     +2 len    225 + 241 u
//     +3 amp    .66 + .64 u
//     +4 depth  18 + 33 u
//
// Closing draw table (53 draws):
//   k0..k3       side order keys (plan, C++ only)
//   k4, k5, k6   delay increments .115+.071u, .13+.061u, .13+.07u (plan, C++ only)
//   k7..k10      edge_start L,R,T,B = .19 + .62 u (plan, C++ only; arrives as uniform)
//   k11, k12     focus fractions .20 + .60 u (x), .32 + .36 u (y)
//   k13..k16     side speed L,R,T,B: 270 + 220 u
//   k17 + 3e     extra ignition e, offset .079+.301u, position fraction .041+.918u, speed 188+237u.
//                Sides: L e=0,1; R e=2,3; T e=4..7; B e=8..11.
//
// Feature sizes are logical px (demo study px at 680x384). Grain salts are distinct per use;
// a salt value is listed next to each call.
#define ARRIVAL_SENT 1000.0

uniform highp sampler2D w_map;
layout(location=0) out highp vec4 color;

int arrival_base() {
    return int(seed4.x * 65536.0);
}

float draw(int base, int k) {
    return lattice_hash(base + k, 977) * 0.5 + 0.5;
}

float border_distance(vec2 p) {
    return min(min(p.x, win.x - p.x), min(p.y, win.y - p.y));
}

vec4 opening_texel(vec2 p, int base) {
    float x0 = win.x * (173.0 + 334.0 * draw(base, 0)) / 680.0;
    float y0 = win.y * (112.0 + 160.0 * draw(base, 1)) / 384.0;
    float x = p.x - x0;
    float y = p.y - y0;
    // A raised fold ruptures at pressure points. Jagged fronts meet inside the projected panel.
    float ax = x + 13.0 * grain(p, 86.0, 1.0) + 5.0 * grain(p, 35.0, 2.0) + 2.2 * grain(p, 14.0, 3.0);
    float ay = y + 11.0 * grain(p, 76.0, 4.0) + 5.0 * grain(p, 31.0, 5.0) + 2.5 * grain(p, 12.0, 6.0);
    float radial = length(vec2(ax * 0.84, ay * 1.24));
    float cost = radial;
    for (int j = 0; j < rounds(8); j++) {
        int k = 2 + 5 * j;
        float dx = win.x * (45.0 + 590.0 * draw(base, k)) / 680.0 - x0;
        float dy = win.y * (36.0 + 312.0 * draw(base, k + 1)) / 384.0 - y0;
        float delay = length(vec2(0.84 * dx, 1.24 * dy)) * (0.69 + 0.39 * draw(base, k + 2));
        float sx = 0.79 + 0.31 * draw(base, k + 3);
        float sy = 1.0 + 0.4 * draw(base, k + 4);
        cost = min(cost, length(vec2((ax - dx) * sx, (ay - dy) * sy)) + delay);
    }
    float folds = 0.0;
    float sway = 4.0 * grain(p, 66.0, 7.0);
    for (int j = 0; j < rounds(10); j++) {
        int k = 42 + 5 * j;
        float angle = 6.2831853 * draw(base, k);
        float s = sin(angle);
        float c = cos(angle);
        float pm = 0.7 + 0.57 * draw(base, k + 1);
        float len = 225.0 + 241.0 * draw(base, k + 2);
        float amp = 0.66 + 0.64 * draw(base, k + 3);
        float depth = 18.0 + 33.0 * draw(base, k + 4);
        float perp = (ax * s - ay * c + sway) * pm;
        float along = ax * c + ay * s;
        float breadth = 3.0 + max(along, 0.0) * 0.066;
        float d = perp / breadth;
        float crease = d * exp(-0.6 * d * d) * sat(along / 45.0) * sat((len - along) / 92.0);
        folds += crease * amp;
        cost -= abs(crease) * depth;
    }
    cost += sat(radial / 70.0 + 0.32) * (grain(p, 44.0, 8.0) * 9.0 + grain(p, 16.0, 9.0) * 5.0 +
        grain(p, 7.0, 10.0) * 2.82 + grain(p, 3.0, 11.0) * 1.47 + grain(p, 1.0, 12.0) * 0.49);
    // Cost minimum is a global value passed in as map_norm.x; rmax is the 99.98 percentile.
    cost = max(cost - map_norm.x, 0.0);
    float rmax = max(map_norm.y, 1e-6);
    float when = -2.30 + 0.134 * (1.0 - exp(-cost / 37.0)) + 1.672 * pow(min(1.0, cost / rmax), 0.95);
    float strength = sat(0.288 + 0.31 * grain(p, 51.0, 13.0) + 0.25 * grain(p, 23.0, 14.0) +
        0.094 * grain(p, 8.0, 15.0) + 0.37 * sat(1.0 - radial / 65.0));
    float fold = 0.51 * grain(p, 51.0, 16.0) + 0.32 * grain(p, 20.0, 17.0) +
        0.16 * grain(p, 7.0, 18.0) + 0.066 * grain(p, 2.0, 19.0) + folds * 0.41;
    return vec4(when, strength, fold, folds);
}

float closing_cost(vec2 p, vec2 focus) {
    float thick = 0.65 * grain(p, 104.0, 1.0) + 0.42 * grain(p, 49.0, 2.0) +
        0.343 * grain(p, 24.0, 3.0) + 0.285 * grain(p, 12.0, 4.0) + 0.22 * grain(p, 5.0, 5.0) +
        0.145 * grain(p, 2.0, 6.0);
    vec2 d = (p - focus) / vec2(190.0, 128.0);
    float slow = exp(-dot(d, d));
    return exp(clamp(0.63 * thick, -1.19, 1.18)) * (0.62 + 0.84 * slow) *
        (0.91 + 0.14 * sat(border_distance(p) / 48.0));
}

// Ignition time from the four borders: edge_delay + |z - start| / speed, plus extra points.
float closing_seed(ivec2 t, vec2 p, int base) {
    float best = 1e6;
    for (int side = 0; side < rounds(4); side++) {
        bool on = side == 0 ? t.x == 0 : side == 1 ? t.x == 679 : side == 2 ? t.y == 0 : t.y == 383;
        if (!on) continue;
        float delay = edge_delay[side];
        float length_px = side < 2 ? win.y : win.x;
        float z = side < 2 ? p.y : p.x;
        float start = edge_start[side] * length_px;
        float speed = 270.0 + 220.0 * draw(base, 13 + side);
        float c = delay + abs(z - start) / speed;
        int count = side < 2 ? 2 : 4;
        int first = side == 0 ? 0 : side == 1 ? 2 : side == 2 ? 4 : 8;
        for (int j = 0; j < rounds(4); j++) {
            if (j >= count) continue;
            int k = 17 + 3 * (first + j);
            float offset = 0.079 + 0.301 * draw(base, k);
            float pos = (0.041 + 0.918 * draw(base, k + 1)) * length_px;
            float spd = 188.0 + 237.0 * draw(base, k + 2);
            c = min(c, delay + offset + abs(z - pos) / spd);
        }
        best = min(best, c);
    }
    return best;
}

vec4 closing_texel(ivec2 t, vec2 p, int base) {
    vec2 focus = vec2((0.20 + 0.60 * draw(base, 11)) * win.x, (0.32 + 0.36 * draw(base, 12)) * win.y);
    vec2 cell = win.xy / vec2(680.0, 384.0);
    // First iteration of a new event: ignore the previous event's state entirely.
    bool reset = map_norm.z > 0.5 && hypr_iteration == 0;
    vec4 prev = texelFetch(w_map, t, 0);
    float own = reset ? ARRIVAL_SENT : prev.w;
    float raw = min(own, closing_seed(t, p, base));
    float nearest = ARRIVAL_SENT;
    for (int oy = -1; oy < rounds(2); oy++) {
        for (int ox = -1; ox < rounds(2); ox++) {
            if (ox == 0 && oy == 0) continue;
            ivec2 nb = t + ivec2(ox, oy);
            if (nb.x < 0 || nb.y < 0 || nb.x >= 680 || nb.y >= 384) continue;
            float rn = reset ? ARRIVAL_SENT : texelFetch(w_map, nb, 0).w;
            nearest = min(nearest, rn);
        }
    }
    // 0.171 is the lowest travel cost, so settled and unreachable cells skip the noise.
    if (nearest + 2.0 * 0.171 * min(cell.x, cell.y) / 360.0 < raw) {
        float self_cost = closing_cost(p, focus);
        for (int oy = -1; oy < rounds(2); oy++) {
            for (int ox = -1; ox < rounds(2); ox++) {
                if (ox == 0 && oy == 0) continue;
                ivec2 nb = t + ivec2(ox, oy);
                if (nb.x < 0 || nb.y < 0 || nb.x >= 680 || nb.y >= 384) continue;
                float rn = reset ? ARRIVAL_SENT : texelFetch(w_map, nb, 0).w;
                if (rn >= 500.0) continue;
                raw = min(raw, rn + 2.0 * self_cost * length(vec2(float(ox) * cell.x, float(oy) * cell.y)) / 360.0);
            }
        }
    }
    if (hypr_iteration != hypr_iterations - 1) return vec4(prev.xyz, raw);
    float arrival = 60.0;
    float loss;
    if (raw >= 500.0) {
        loss = 67.0;
    } else {
        arrival = raw * map_norm.y;
        float torn = min(0.014, arrival * 0.12) *
            (grain(p, 5.0, 7.0) * 0.61 + grain(p, 2.0, 8.0) * 0.41 + grain(p, 1.0, 9.0) * 0.23);
        loss = 7.055 + arrival + torn;
    }
    float hot = sat(0.33 + 0.26 * grain(p, 63.0, 10.0) + 0.26 * grain(p, 29.0, 11.0) +
        0.157 * grain(p, 12.0, 12.0) + 0.06 * grain(p, 4.0, 13.0));
    hot = max(hot, sat(1.0 - border_distance(p) / 35.0) * sat(1.0 - arrival / 1.3) * 0.5);
    float bend = grain(p, 34.0, 14.0) * 0.63 + grain(p, 11.0, 15.0) * 0.42 +
        grain(p, 4.0, 16.0) * 0.23 + grain(p, 1.6, 17.0) * 0.104;
    return vec4(loss, hot, bend, raw);
}

void main() {
    ivec2 t = ivec2(gl_FragCoord.xy);
    vec2 p = (vec2(t) + 0.5) * (win.xy / vec2(680.0, 384.0));
    int base = arrival_base();
    if (clock.w < 0.5) {
        // The opening map is static: evaluate it during the first moments, then carry it along.
        bool fresh = clock.x < -2.35 && hypr_iteration == 0;
        color = fresh ? opening_texel(p, base) : texelFetch(w_map, t, 0);
    } else if (clock.w < 1.5) {
        color = closing_texel(t, p, base);
    } else {
        color = vec4(0.0);
    }
}
