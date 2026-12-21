void kernel(ivec3 id, inout vec4 value) {
    int i = hc_index(id);
    value = i < 2 * 3249 ? hc_read_pos(i % 3249) : vec4(0.);
}
