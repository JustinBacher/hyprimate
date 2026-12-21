void kernel(ivec3 id, inout vec4 bounds) {
    ivec2 origin = id.xy * 3;
    vec2 lo = vec2(1.e9), hi = -lo;
    for (int y = 0; y < 3; y++)
        for (int x = 0; x < 3; x++) {
            vec2 v = hc_read_pos(ivec3(origin + ivec2(x, y), 0)).xy;
            lo = min(lo, v);
            hi = max(hi, v);
        }
    bounds = vec4(lo, hi);
}
