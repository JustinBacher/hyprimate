void kernel(ivec3 id, inout float maxSq) {
    vec3 center = hc_read_vel(1624).xyz;
    maxSq = 0.;
    for (int x = 0; x < 57; x++) {
        vec3 d = hc_read_vel(57 * id.x + x).xyz - center;
        maxSq = max(maxSq, dot(d, d));
    }
}
