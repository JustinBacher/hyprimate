// Jacobi relaxation: every bend hinge and stretch edge around a vertex is evaluated from the
// same previous positions, and the corrections are averaged. One pass covers the 14 hinge
// colors and 4 edge colors of the atlas, so a sub-step needs two passes, not 18 colors in turn.
const float DT = 1. / 480.;  // four sub-steps per 1/120 s tick
// Averaged corrections are scaled back up; stretch needs more to stay as taut as before.
const float BEND_OMEGA = 1.0, STRETCH_OMEGA = 2.0;
float sq(vec3 a) {
    return dot(a, a);
}
// The share of hinge `c` (one atlas entry of a bend color) that moves vertex i.
bool hinge(int i, ivec4 c, float w, out vec3 delta) {
    float theta = intBitsToFloat(c.y);
    c.y = c.x >> 16;
    c.x &= 65535;
    vec4 a = hc_read_pos(c.x), b = hc_read_pos(c.y), l = hc_read_pos(c.z), r = hc_read_pos(c.w);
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
        (dot(cross(rn, ln), e) < 0. ? -1. : 1.) * (co < 0. ? 3.14159265 - mag : mag) - theta;
    if (bend > 3.14159265)
        bend -= 6.2831853;
    else if (bend < -3.14159265)
        bend += 6.2831853;
    ln /= la;
    rn /= ra;
    vec3 gl = ln * len, gr = rn * len, ga = (ln * dot(lt, e) + rn * dot(rt, e)) / len,
         gb = -ga - gl - gr;
    float scale =
        -bend / (a.w * sq(ga) + b.w * sq(gb) + l.w * sq(gl) + r.w * sq(gr) + 1.2 / (DT * DT));
    vec3 g = i == c.x ? ga : (i == c.y ? gb : (i == c.z ? gl : gr));
    delta = g * (scale * w);
    return true;
}
vec3 edge(vec4 a, vec4 b, int bits) {
    vec3 d = b.xyz - a.xyz;
    float len = length(d);
    float den = len * (a.w + b.w + 4.e-6 / (DT * DT));
    return den >= 1.e-12 ? d * (len - intBitsToFloat(bits)) / den * a.w : vec3(0.);
}
void kernel(ivec3 id, inout vec4 nextP) {
    int i = hc_index(id);
    vec4 p = hc_read_pos(i);
    nextP = p;
    vec3 bend = vec3(0.), stretch = vec3(0.);
    float hinges = 0., edges = 0.;
    for (int level = 0; level < 14; level++) {
        ivec4 c = hc_read_table(i + 3249 * level);
        vec3 delta;
        if (c.x >= 0 && hinge(i, c, p.w, delta)) {
            bend += delta;
            hinges += 1.;
        }
    }
    for (int level = 14; level < 18; level++) {
        ivec4 c = hc_read_table(i + 3249 * level);
        if (c.x >= 0) {
            stretch += edge(p, hc_read_pos(c.x), c.y);
            edges += 1.;
        }
        if (c.z >= 0) {
            stretch += edge(p, hc_read_pos(c.z), c.w);
            edges += 1.;
        }
    }
    nextP.xyz += BEND_OMEGA * bend / max(hinges, 1.) + STRETCH_OMEGA * stretch / max(edges, 1.);
    if (i >= 57) {
        vec3 anchor = hc_read_pos(int(hc_read_coeff(i).w)).xyz;
        vec3 d = nextP.xyz - anchor;
        float limit = intBitsToFloat(hc_read_table(i + 18 * 3249)).w;
        if (dot(d, d) > limit * limit) nextP.xyz = anchor + d * limit / length(d);
    }
}
