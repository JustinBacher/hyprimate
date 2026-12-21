// ClothHandoff TransitionSample: six tightly packed floats per vertex.
void kernel(ivec3 id, inout vec2 pair) {
    int at = hc_index(id), i = at / 3;
    vec3 p = hc_read_world(i).xyz, v = hc_read_velocity(i).xyz;
    pair = at % 3 == 0 ? vec2(p.x, -p.y - .5) : (at % 3 == 1 ? vec2(p.z, v.x) : v.yz);
}
