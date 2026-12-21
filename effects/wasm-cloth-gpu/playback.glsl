void kernel(ivec3 id, inout vec4 world, inout vec4 velocity) {
    int i = hc_index(id);
    vec3 rest = intBitsToFloat(hc_read_table(i + 18 * 3249).xyz);
    vec3 p = mix(hc_read_history(i + 3249).xyz, hc_read_history(i).xyz, blend_tick);
    p = mix(p, rest, flat_mix);
    world = vec4(p.x, -p.y - .5, p.z, 0.);
    velocity = mix(hc_read_history(i + 3 * 3249), hc_read_history(i + 2 * 3249), blend_tick) *
               (1. - flat_mix);
}
