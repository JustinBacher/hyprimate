// Analytical Jacobi relaxation on the regular 57x57 sheet: every stretch edge,
// dihedral bend hinge, and anchor leash is evaluated on every iteration without
// reading a per-color topology atlas.
const float DT = 1. / 480.;  // four sub-steps per 1/120 s tick
const float BEND_OMEGA = 1.0, STRETCH_OMEGA = 2.0;
const float STEP = 1. / 56.;
const float DIAG = 1.41421356237 / 56.;

float sq(vec3 a) {
    return dot(a, a);
}

vec4 P(ivec2 c) {
    return hc_read_pos(ivec3(c, 0));
}

bool hinge(vec4 a, vec4 b, vec4 l, vec4 r, int which, float w, out vec3 delta) {
    vec3 e = b.xyz - a.xyz, lt = l.xyz - b.xyz, rt = r.xyz - b.xyz;
    vec3 ln = cross(l.xyz - a.xyz, lt), rn = cross(rt, r.xyz - a.xyz);
    float la = sq(ln), ra = sq(rn), len = length(e);
    if (len < 1.e-6 || la * ra < 1.e-24) return false;
    float co = dot(ln, rn) / sqrt(la * ra), s = (1. - min(abs(co), 1.)) * .5;
    float mag =
        2. * sqrt(s) *
        (1. +
            s * (1. / 6. + s * (3. / 40. + s * (5. / 112. + s * (35. / 1152. + s * 63. / 2816.)))));
    float bend =
        (dot(cross(rn, ln), e) < 0. ? -1. : 1.) * (co < 0. ? 3.14159265 - mag : mag);
    ln /= la;
    rn /= ra;
    vec3 gl = ln * len, gr = rn * len, ga = (ln * dot(lt, e) + rn * dot(rt, e)) / len,
         gb = -ga - gl - gr;
    float scale =
        -bend / (a.w * sq(ga) + b.w * sq(gb) + l.w * sq(gl) + r.w * sq(gr) + 1.2 / (DT * DT));
    vec3 g = which == 0 ? ga : (which == 1 ? gb : (which == 2 ? gl : gr));
    delta = g * (scale * w);
    return true;
}

vec3 edge(vec4 a, vec4 b, float rest) {
    vec3 d = b.xyz - a.xyz;
    float len = length(d);
    float den = len * (a.w + b.w + 4.e-6 / (DT * DT));
    return den >= 1.e-12 ? d * (len - rest) / den * a.w : vec3(0.);
}

void kernel(ivec3 id, inout vec4 nextP) {
    vec4 p = hc_read_pos(id);
    nextP = p;
    if (id.y == 0) return;

    int x = id.x, y = id.y;
    vec4 pL = x > 0 ? P(ivec2(x - 1, y)) : vec4(0.);
    vec4 pR = x < 56 ? P(ivec2(x + 1, y)) : vec4(0.);
    vec4 pU = P(ivec2(x, y - 1));
    vec4 pD = y < 56 ? P(ivec2(x, y + 1)) : vec4(0.);
    vec4 pUL = x > 0 ? P(ivec2(x - 1, y - 1)) : vec4(0.);
    vec4 pUR = x < 56 ? P(ivec2(x + 1, y - 1)) : vec4(0.);
    vec4 pDL = (x > 0 && y < 56) ? P(ivec2(x - 1, y + 1)) : vec4(0.);
    vec4 pDR = (x < 56 && y < 56) ? P(ivec2(x + 1, y + 1)) : vec4(0.);

    vec3 stretch = edge(p, pU, STEP);
    float edges = 1.;
    if (x > 0) {
        stretch += edge(p, pL, STEP) + edge(p, pUL, DIAG);
        edges += 2.;
    }
    if (x < 56) {
        stretch += edge(p, pR, STEP) + edge(p, pUR, DIAG);
        edges += 2.;
    }
    if (y < 56) {
        stretch += edge(p, pD, STEP);
        edges += 1.;
        if (x > 0) {
            stretch += edge(p, pDL, DIAG);
            edges += 1.;
        }
        if (x < 56) {
            stretch += edge(p, pDR, DIAG);
            edges += 1.;
        }
    }

    vec3 bend = vec3(0.);
    float hinges = 0.;
    vec3 d;
    // Diagonal hinges: (c+1, r)-(c, r+1) with tips (c, r) and (c+1, r+1).
    if (x > 0 && y < 56 && hinge(p, pDL, pL, pD, 0, p.w, d)) { bend += d; hinges += 1.; }
    if (x < 56 && hinge(pUR, p, pU, pR, 1, p.w, d)) { bend += d; hinges += 1.; }
    if (x < 56 && y < 56 && hinge(pR, pD, p, pDR, 2, p.w, d)) { bend += d; hinges += 1.; }
    if (x > 0 && hinge(pU, pL, pUL, p, 3, p.w, d)) { bend += d; hinges += 1.; }
    // Horizontal interior hinges: (c, r)-(c+1, r) with tips (c+1, r-1) and (c, r+1).
    if (x < 56 && y < 56 && hinge(p, pR, pUR, pD, 0, p.w, d)) { bend += d; hinges += 1.; }
    if (x > 0 && y < 56 && hinge(pL, p, pU, pDL, 1, p.w, d)) { bend += d; hinges += 1.; }
    if (x > 0 && y < 55 && hinge(pDL, pD, p, P(ivec2(x - 1, y + 2)), 2, p.w, d)) {
        bend += d;
        hinges += 1.;
    }
    if (x < 56 && y > 1 && hinge(pU, pUR, P(ivec2(x + 1, y - 2)), p, 3, p.w, d)) {
        bend += d;
        hinges += 1.;
    }
    // Vertical interior hinges: (c, r)-(c, r+1) with tips (c+1, r) and (c-1, r+1).
    if (x > 0 && x < 56 && y < 56 && hinge(p, pD, pR, pDL, 0, p.w, d)) {
        bend += d;
        hinges += 1.;
    }
    if (x > 0 && x < 56 && hinge(pU, p, pUR, pL, 1, p.w, d)) { bend += d; hinges += 1.; }
    if (x > 1 && y < 56 && hinge(pL, pDL, p, P(ivec2(x - 2, y + 1)), 2, p.w, d)) {
        bend += d;
        hinges += 1.;
    }
    if (x < 55 && hinge(pUR, pR, P(ivec2(x + 2, y - 1)), p, 3, p.w, d)) {
        bend += d;
        hinges += 1.;
    }

    nextP.xyz += BEND_OMEGA * bend / max(hinges, 1.) + STRETCH_OMEGA * stretch / max(edges, 1.);

    vec3 anchor = hc_read_pos(ivec3(int(hc_read_coeff(id).w), 0, 0)).xyz;
    vec3 delta = nextP.xyz - anchor;
    float limit = intBitsToFloat(hc_read_table(id).w);
    if (dot(delta, delta) > limit * limit) nextP.xyz = anchor + delta * limit / length(delta);
}
