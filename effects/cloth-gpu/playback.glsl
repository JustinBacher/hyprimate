void kernel(ivec3 id, inout vec4 world) {
    vec3 rest = intBitsToFloat(hc_read_table(id).xyz);
    vec3 p = mix(hc_read_history(ivec3(id.x, id.y + 57, 0)).xyz, hc_read_history(id).xyz, blend_tick);
    p = mix(p, rest, flat_mix);
    world = vec4(p.x, -p.y - .5, p.z, 0.);
}
