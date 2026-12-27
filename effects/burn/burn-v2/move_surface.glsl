// Moving window: the print with torn, dry edges while it is dragged.
// Ported from the demo's edgeStrip, lipAt, tearDepth and windowLayer (moving branch).
// The compositor already draws the moving window's own shadow.
// Output is premultiplied.

layout(std140) uniform Bites { vec4 bite[64]; };

vec4 print_at(vec2 p);

// Bite pair k: bite[2k] = (side, place, half, depth), bite[2k+1] = (age, r, d, reach),
// where bite[2 * side + 1].w is the deepest tear in px on that side, zero when it has none.
// side 0 L, 1 R, 2 T, 3 B; place is the offset along the edge in px.

float move_boundary(float q, float seed) {
    return 0.84 + 0.14 * n(q + 0.21, seed, 0.5) + 0.125 * n(q, seed, 0.216) +
           0.058 * n(q, seed, 0.094);
}

// Depth of one bite at offset q along its own length (demo tearDepth).
float move_tear_depth(float q, float place, float z) {
    float bias = sin(3.71 * z);
    float nick = 0.43 * ramp(0.34, 0.94, n(place, z + 11.0, 4.5));
    return (0.89 + move_boundary(q, z) - 0.30 * q * q - 0.24 * bias * q - nick) *
           ramp(1.12, 0.47, abs(q) + 0.22 * bias * q + 0.115 * n(place, z, 5.0) +
                                0.064 * n(place, z, 1.9));
}

float move_pull(int side) {
    if (side == 0) return edge_pull.x;
    if (side == 1) return edge_pull.y;
    if (side == 2) return edge_pull.z;
    return edge_pull.w;
}

// Strip at one place along an edge (demo edgeStrip). Evaluated once per fragment
// per nearby edge. Returns x = loss px, y = pull, z = cut.
vec3 move_strip(int side, float place, float time) {
    float pull = ramp(34.0, 633.0, move_pull(side));
    float height = 0.0;
    float cut = 0.0;
    for (int k = 0; k < rounds(32); k++) {
        vec4 head = bite[2 * k];
        if (head.x < -0.5) break;  // Pairs are packed; the rest are empty.
        if (int(head.x + 0.5) != side) continue;
        vec4 tail = bite[2 * k + 1];
        float age = tail.x;
        if (age < -0.023 || age > 0.193) continue;
        float q = (place - head.y) / head.z;
        if (abs(q) > 1.4) continue;
        float w = ramp(-0.018, 0.022, age) * ramp(0.19, 0.049, age);
        float dep = head.w * move_tear_depth(q, place, tail.y) * w;
        if (dep > height) {
            height = dep;
            cut = tail.z;
        }
    }
    float f = float(side * 513) + place;
    float grain = n(f, 37.0 * time, 22.0) + 0.55 * n(f, 46.0 * time, 9.0) +
                  0.24 * n(f, 44.0 * time, 3.0);
    float loss = max(0.0, (7.7 + 10.0 * grain) * pull + 0.95 * height);
    return vec3(loss, pull, cut);
}

// Signed distance to the torn sheet edge at p; 300 where untorn (demo coverage).
float move_depth(vec2 p, float time, out float cut) {
    float d = 300.0;
    cut = 0.0;
    for (int side = 0; side < rounds(4); side++) {
        float gap = side == 0 ? p.x : side == 1 ? win.x - 1.0 - p.x
                  : side == 2 ? p.y : win.y - 1.0 - p.y;
        float reach = bite[2 * side + 1].w;
        if (reach <= 0.0 && move_pull(side) < 34.0) continue;
        // Clear paper: the deepest possible loss still leaves this far from the edge.
        if (gap >= min(120.0, 73.0 + reach)) continue;
        vec3 strip = move_strip(side, side < 2 ? p.y : p.x, time);
        if (strip.x < 0.11) continue;
        float fiber = n(p.x, p.y, 4.0) * 2.12 + 1.31 * n(p.x, p.y, 1.7) +
                      n(p.x + 9.0 * time, p.y, 11.0) * 3.09;
        float depth = gap - strip.x + fiber * ramp(0.5, 8.0, strip.x) +
                      42.0 * ramp(3.4, 0.0, strip.x);
        if (depth < d) {
            d = depth;
            cut = strip.z;
        }
    }
    return d;
}

vec4 moving_surface(vec2 p) {
    float time = clock.y;
    vec4 ref = print_at(p);
    float cut;
    float d = move_depth(p, time, cut);
    // Clear of every tear the print comes back exactly; nothing below reaches past 40 px.
    if (d > 40.0) {
        return ref;
    }
    if (d < -65.0 || ref.a <= 0.0) return vec4(0.0);

    float alpha = ref.a * ramp(-0.97, 1.24, d);
    vec3 ink0 = ref.rgb / ref.a;

    float bend = 0.63 * grain(p, 34.0, 41.0) + 0.42 * grain(p, 11.0, 41.0) + 0.23 * grain(p, 4.0, 41.0);
    float fold = bend + 0.33 * cut;
    vec4 grit = open_paper_material(p + vec2(109.0, 147.0));

    float cinder = grit.x;
    float rough = grit.y;
    float fine = grit.w;
    float curl = sat(0.4 + 0.59 * fold + 0.22 * n(p.x, p.y, 18.0));
    float flipW = 11.0 * curl;
    float lift = ramp(34.0, 2.0, d) * curl;
    vec4 peel = print_at(p + vec2(fold * lift * 7.1, 11.0 * lift));
    vec3 peel0 = peel.a > 0.0 ? peel.rgb / peel.a : vec3(0.0);
    vec3 ink = mix(ink0, peel0, peel.a);

    float edge = d + 1.2 * rough + 1.25 * fold;
    float back = ramp(flipW + 0.5, flipW - 0.45, edge) * ramp(1.5, 4.5, edge);
    float age = ramp(22.0, 3.0, edge + 2.35 * fold + rough);
    vec3 sepia = ink * vec3(1.18, 0.71, 0.39) + vec3(0.255, 0.102, 0.016) * (0.65 + rough);
    vec3 charred = vec3(0.07, 0.045, 0.036) * (1.0 + 0.6 * rough + 0.3 * fine - 0.5 * cinder) +
                   ink * 0.12;
    vec3 fibers = vec3(0.43, 0.28, 0.15) * (0.91 + 0.37 * rough + 0.2 * fine - 0.4 * cinder);
    float soot = ramp(9.5, 1.0, edge + 1.63 * rough);
    vec3 lip = mix(mix(ink, sepia, 0.6 * age), fibers, 0.72 * back);
    lip = clamp(mix(lip, charred, soot), 0.0, 1.0);

    // Premultiplied sheet.
    return vec4(lip * alpha, alpha);
}
