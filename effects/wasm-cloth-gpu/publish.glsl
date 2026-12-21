// Keep the two newest samples: playback interpolates between them. A two-tick update
// publishes twice, so both endpoints are always solved ticks. Planes: position newest, older,
// then velocity newest, older.
void kernel(ivec3 id, inout vec4 value) {
    int at = hc_index(id), i = at % 3249, plane = at / 3249;
    if (plane == 0)
        value = hc_read_pos(i);
    else if (plane == 2) {
        value = hc_read_vel(i);
        value.xy += (hypr_iteration == 0 ? flow0 : flow1).xy;
        if (i < 57) value.xy += 120. * (hypr_iteration == 0 ? motion0 : motion1).xy;
    } else
        value = hc_read_history(at - 3249);
}
