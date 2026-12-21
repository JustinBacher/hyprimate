// ClothHandoff TransitionSample: six tightly packed floats per vertex.
void kernel(ivec3 id, inout vec2 pair) {
    int vy = id.y / 3;
    int col_div3 = id.x / 3;
    int vx = (id.y - 3 * vy) * 19 + col_div3;
    int slot = id.x - 3 * col_div3;
    vec3 p = hc_read_world(ivec3(vx, vy, 0)).xyz;
    vec3 v = mix(hc_read_history(ivec3(vx, vy + 171, 0)).xyz,
                 hc_read_history(ivec3(vx, vy + 114, 0)).xyz,
                 blend_tick) *
             (1. - flat_mix);
    pair = slot == 0 ? vec2(p.x, -p.y - .5) : (slot == 1 ? vec2(p.z, v.x) : v.yz);
}
