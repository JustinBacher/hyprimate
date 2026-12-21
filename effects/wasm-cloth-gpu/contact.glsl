vec4 movement() {
    return (hypr_iteration / 4) == 0 ? motion0 : motion1;
}

vec4 predict(vec4 p, vec3 v) {
    float dt = 1. / 480.;
    if (p.w > 0.) {
        v.y += movement().z * dt;
        v *= 1. - movement().w * dt;
    }
    p.xyz += v * dt;
    return p;
}
bool nearBox(vec2 xy, vec4 b, float gap) {
    return all(lessThanEqual(max(b.xy - xy, xy - b.zw), vec2(gap)));
}
void kernel(ivec3 id, inout vec4 nextP, inout vec4 nextV, inout vec4 ahead) {
    int last = hypr_iteration % 4 == 3 ? 1 : 0;
    int i = hc_index(id);
    vec4 a = hc_read_pos(i);
    nextP = a;
    nextV = hc_read_vel(i);
    if (i >= 57) {
        float gap = .9 / 56., maximum = hc_read_cap(0);
        vec3 delta = vec3(0.);
        vec3 old = hc_read_oldpos(i).xyz;
        for (int tile = 0; tile < 49; tile++) {
            if (!nearBox(a.xy, hc_read_clusters(tile), gap)) continue;
            ivec2 base = ivec2(tile % 7, tile / 7) * 3;
            for (int t = 0; t < 9; t++) {
                ivec2 at = base + ivec2(t % 3, t / 3);
                if (at.x >= 19 || at.y >= 19) continue;
                if (!nearBox(a.xy, hc_read_tiles(ivec3(at, 0)), gap)) continue;
                for (int k = 0; k < 9; k++) {
                    ivec2 loc = at * 3 + ivec2(k % 3, k / 3);
                    if (all(lessThanEqual(abs(loc - id.xy), ivec2(1)))) continue;
                    int j = loc.x + 57 * loc.y;
                    vec4 b = hc_read_pos(j);
                    vec3 d = a.xyz - b.xyz;
                    float d2 = dot(d, d);
                    if (d2 < gap * gap) {
                        float len = sqrt(d2);
                        vec3 n = d / max(1.e-7, len);
                        if (len < 1.e-7) {
                            n = old - hc_read_oldpos(j).xyz;
                            n = length(n) > 1.e-7 ? normalize(n) : vec3(0., 0., i < j ? 1. : -1.);
                        }
                        delta += n * (min(gap - len, maximum) / (a.w + b.w + .2)) * a.w;
                    }
                }
            }
        }
        nextP.xyz += delta;
        vec3 v = (nextP.xyz - old) / (1. / 480.);
        if (last == 1 && dot(v, v) > 400.) v *= sqrt(400. / dot(v, v));
        nextV.xyz = v;
    }
    if (last == 1) {
        nextP.xy -= movement().xy;
        if (i < 57) nextV.xy -= movement().xy * 120.;
    }
    ahead = predict(nextP, nextV.xyz);
}