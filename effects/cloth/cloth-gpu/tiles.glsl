void kernel(ivec3 id, inout vec4 bounds, inout uvec4 meta) {
    ivec2 origin = id.xy * 3;
    vec3 lo = vec3(1.e9), hi = -lo;
    vec3 center = hc_read_vel(ivec3(28, 28, 0)).xyz;
    float min_x = 1. / 56., min_y = 1. / 56., drift_x = 0., drift_y = 0., peak = 0.;
    for (int y = 0; y < 3; y++) {
        int gy = origin.y + y;
        for (int x = 0; x < 3; x++) {
            int gx = origin.x + x;
            ivec3 at = ivec3(gx, gy, 0);
            vec3 v = hc_read_pos(at).xyz;
            lo = min(lo, v);
            hi = max(hi, v);
            vec3 dv = hc_read_vel(at).xyz - center;
            peak = max(peak, dot(dv, dv));
            if (gx > 0) {
                vec2 e = v.xy - hc_read_pos(ivec3(gx - 1, gy, 0)).xy;
                min_x = min(min_x, e.x);
                drift_y = max(drift_y, abs(e.y));
            }
            if (gy > 0) {
                vec2 e = v.xy - hc_read_pos(ivec3(gx, gy - 1, 0)).xy;
                min_y = min(min_y, -e.y);
                drift_x = max(drift_x, abs(e.x));
            }
        }
    }
    bounds = vec4(lo.xy, hi.xy);
    uint fast = peak > 9. ? 0x80000000u : 0u;
    meta = uvec4(floatBitsToUint(lo.z),
        floatBitsToUint(hi.z),
        fast | (packHalf2x16(clamp(vec2(min_x, min_y), 0., 1.)) & 0x7fff7fffu),
        packHalf2x16(clamp(vec2(drift_x, drift_y), 0., 1.)) & 0x7fff7fffu);
}
