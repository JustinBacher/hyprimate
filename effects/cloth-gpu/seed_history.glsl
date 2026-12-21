void kernel(ivec3 id, inout vec4 value) {
    value = id.y < 114 ? hc_read_pos(ivec3(id.x, id.y < 57 ? id.y : id.y - 57, 0)) : vec4(0.);
}
