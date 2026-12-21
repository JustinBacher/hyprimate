void kernel(ivec3 id, inout vec4 bounds) {
    ivec2 origin = id.xy * 3;
    vec2 lo = vec2(1.e9), hi = -lo;
    for (int y = 0; y < 3; y++)
        for (int x = 0; x < 3; x++) {
            ivec2 at = origin + ivec2(x, y);
            if (at.x >= 19 || at.y >= 19) continue;
            vec4 v = hc_read_tiles(ivec3(at, 0));
            lo = min(lo, v.xy);
            hi = max(hi, v.zw);
        }
    bounds = vec4(lo, hi);
}
