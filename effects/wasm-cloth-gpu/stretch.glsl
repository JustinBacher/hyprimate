vec4 edge(vec4 a, vec4 b, int bits) {
    vec3 d = b.xyz - a.xyz;
    float len = length(d);
    float dt = 1. / 960.;
    float den = len * (a.w + b.w + 4.e-6 / (dt * dt));
    if (den >= 1.e-12) a.xyz += d * (len - intBitsToFloat(bits)) / den * a.w;
    return a;
}
vec4 first(int i, ivec2 link) {
    vec4 p = hc_read_pos(i);
    if (link.x >= 0) p = edge(p, hc_read_pos(link.x), link.y);
    return p;
}
void kernel(ivec3 id, inout vec4 nextP) {
    int level = 14 + hypr_iteration % 4;
    int i = hc_index(id);
    ivec4 c = hc_read_table(i + 3249 * level);
    nextP = first(i, c.xy);
    if (c.z >= 0) {
        ivec2 nb = hc_read_table(c.z + 3249 * level).xy;
        nextP = edge(nextP, first(c.z, nb), c.w);
    }
    if (level == 17 && i >= 57) {
        vec4 anchor = hc_read_pos(int(hc_read_coeff(i).w));
        vec3 d = nextP.xyz - anchor.xyz;
        float limit = intBitsToFloat(hc_read_table(i + 18 * 3249)).w;
        if (dot(d, d) > limit * limit) nextP.xyz = anchor.xyz + d * limit / length(d);
    }
}
