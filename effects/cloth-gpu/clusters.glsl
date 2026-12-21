void kernel(ivec3 id, inout vec4 bounds, inout uvec4 meta) {
    ivec2 origin = id.xy * 3;
    vec3 lo = vec3(1.e9), hi = -lo;
    vec2 sp_min = vec2(1.), sp_drift = vec2(0.);
    uint fast = 0u;
    for (int y = 0; y < 3; y++) {
        int ty = origin.y + y;
        if (ty >= 19) continue;
        for (int x = 0; x < 3; x++) {
            int tx = origin.x + x;
            if (tx >= 19) continue;
            ivec3 at = ivec3(tx, ty, 0);
            vec4 b = hc_read_tiles(at);
            uvec4 m = hc_read_tiles_meta(at);
            lo = min(lo, vec3(b.xy, uintBitsToFloat(m.x)));
            hi = max(hi, vec3(b.zw, uintBitsToFloat(m.y)));
            fast |= m.z & 0x80000000u;
            sp_min = min(sp_min, unpackHalf2x16(m.z & 0x7fffffffu));
            sp_drift = max(sp_drift, unpackHalf2x16(m.w));
        }
    }
    bounds = vec4(lo.xy, hi.xy);
    meta = uvec4(floatBitsToUint(lo.z),
        floatBitsToUint(hi.z),
        fast | (packHalf2x16(sp_min) & 0x7fff7fffu),
        packHalf2x16(sp_drift) & 0x7fff7fffu);
}
