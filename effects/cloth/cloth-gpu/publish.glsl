// Keep the two newest samples: playback interpolates between them. A two-tick update
// publishes twice, so both endpoints are always solved ticks. Planes: position newest, older,
// then velocity newest, older.
void kernel(ivec3 id, inout vec4 value) {
    if (id.y < 57) {
        value = hc_read_pos(id);
    } else if (id.y >= 114 && id.y < 171) {
        int y = id.y - 114;
        value = hc_read_vel(ivec3(id.x, y, 0));
        value.xy += (hypr_iteration == 0 ? flow0 : flow1).xy;
        if (y == 0) value.xy += 120. * (hypr_iteration == 0 ? motion0 : motion1).xy;
    } else {
        value = hc_read_history(ivec3(id.x, id.y - 57, 0));
    }
}
