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

bool nearBox2(vec2 p, vec4 xy, float gap) {
    return all(lessThanEqual(max(xy.xy - p, p - xy.zw), vec2(gap)));
}

void kernel(ivec3 id, inout vec4 nextP, inout vec4 nextV, inout vec4 ahead) {
    int last = (hypr_iteration % 4) == 3 ? 1 : 0;
    vec4 a = hc_read_pos(id);
    nextP = a;
    nextV = hc_read_vel(id);
    if (id.y > 0) {
        float gap = .9 / 56.;
        vec3 old = hc_read_oldpos(id).xyz;
        ivec2 own_cluster = id.xy / 9;
        uvec4 own_meta = hc_read_clusters_meta(ivec3(own_cluster, 0));
        vec2 own_min = unpackHalf2x16(own_meta.z & 0x7fffffffu);
        vec2 own_drift = unpackHalf2x16(own_meta.w);
        bool own_spread = 2. * min(own_min.x - own_drift.x, own_min.y - own_drift.y) > gap + 1.e-3;
        vec3 delta = vec3(0.);
        int i = id.x + 57 * id.y;
        for (int cy = 0; cy < 7; cy++) {
            for (int cx = 0; cx < 7; cx++) {
                if (own_spread && cx == own_cluster.x && cy == own_cluster.y) continue;
                ivec3 cid = ivec3(cx, cy, 0);
                if (!nearBox2(a.xy, hc_read_clusters(cid), gap)) continue;
                uvec4 cm = hc_read_clusters_meta(cid);
                if (max(uintBitsToFloat(cm.x) - a.z, a.z - uintBitsToFloat(cm.y)) > gap) continue;
                float maximum = (((own_meta.z | cm.z) & 0x80000000u) != 0u ? .10 : .08) / 56.;
                ivec2 base = ivec2(cx, cy) * 3;
                for (int ty = 0; ty < 3; ty++) {
                    int ay = base.y + ty;
                    if (ay >= 19) continue;
                    for (int tx = 0; tx < 3; tx++) {
                        int ax = base.x + tx;
                        if (ax >= 19) continue;
                        ivec3 tid = ivec3(ax, ay, 0);
                        if (!nearBox2(a.xy, hc_read_tiles(tid), gap)) continue;
                        uvec4 tm = hc_read_tiles_meta(tid);
                        if (max(uintBitsToFloat(tm.x) - a.z, a.z - uintBitsToFloat(tm.y)) > gap)
                            continue;
                        ivec2 tbase = ivec2(ax, ay) * 3;
                        for (int ky = 0; ky < 3; ky++) {
                            for (int kx = 0; kx < 3; kx++) {
                                ivec2 loc = tbase + ivec2(kx, ky);
                                if (all(lessThanEqual(abs(loc - id.xy), ivec2(1)))) continue;
                                vec4 b = hc_read_pos(ivec3(loc, 0));
                                vec3 d = a.xyz - b.xyz;
                                float d2 = dot(d, d);
                                if (d2 < gap * gap) {
                                    float len = sqrt(d2);
                                    vec3 n = d / max(1.e-7, len);
                                    if (len < 1.e-7) {
                                        int j = loc.x + 57 * loc.y;
                                        n = old - hc_read_oldpos(ivec3(loc, 0)).xyz;
                                        n = length(n) > 1.e-7 ? normalize(n)
                                                              : vec3(0., 0., i < j ? 1. : -1.);
                                    }
                                    delta += n * (min(gap - len, maximum) / (a.w + b.w + .2)) * a.w;
                                }
                            }
                        }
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
        if (id.y == 0) nextV.xy -= movement().xy * 120.;
    }
    ahead = predict(nextP, nextV.xyz);
}
