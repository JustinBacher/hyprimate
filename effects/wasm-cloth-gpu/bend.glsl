float sq(vec3 a) {
    return dot(a, a);
}
void kernel(ivec3 id, inout vec4 nextP) {
    int level = hypr_iteration % 14;
    int i = hc_index(id);
    ivec4 c = hc_read_table(i + 3249 * level);
    nextP = hc_read_pos(i);
    if (c.x < 0) return;
    float DT = 1. / 960.;
    float theta = intBitsToFloat(c.y);
    c.y = c.x >> 16;
    c.x &= 65535;
    vec4 a = hc_read_pos(c.x), b = hc_read_pos(c.y), l = hc_read_pos(c.z), r = hc_read_pos(c.w);
    vec3 e = b.xyz - a.xyz, lt = l.xyz - b.xyz, rt = r.xyz - b.xyz;
    vec3 ln = cross(l.xyz - a.xyz, lt), rn = cross(rt, r.xyz - a.xyz);
    float la = sq(ln), ra = sq(rn), len = length(e);
    if (len < 1.e-6 || la * ra < 1.e-24) return;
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
    nextP.xyz += g * (scale * nextP.w);
}
