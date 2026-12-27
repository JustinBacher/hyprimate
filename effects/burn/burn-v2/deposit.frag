// Update pass: writes t_sheet (contact, exit, inside distance, stretch) for this tick's sweeps.
uniform highp sampler2D t_sheet;

layout(location=0) out highp vec4 color;

vec4 sweepFrom(int k) {
    return k == 0 ? sweep_from0 : (k == 1 ? sweep_from1 : (k == 2 ? sweep_from2 : sweep_from3));
}

vec4 sweepTo(int k) {
    return k == 0 ? sweep_to0 : (k == 1 ? sweep_to1 : (k == 2 ? sweep_to2 : sweep_to3));
}

void main() {
    vec2 q = visual_logical_screen.xy + hypr_uv * visual_logical_screen.zw;
    vec4 old = texelFetch(t_sheet, ivec2(gl_FragCoord.xy), 0);

    // trail_clock = (now, dt, sweep count, 1 when these sweeps start a drag).
    float now = trail_clock.x;
    float dt = trail_clock.y;
    int count = int(trail_clock.z + 0.5);

    // Old state; forgotten once burnt out, as BurnTrail::life() has it. A fresh texture has no inside distance.
    float c = 0.0;
    float e = -100.0;
    float d = 0.0;
    float s = 1.0;
    if (old.z > 0.0 && old.y <= now && now - old.y <= max(1.5, char_lifetime) + 1.5 * max(1.0, old.w)) {
        c = old.x;
        e = old.y;
        d = old.z;
        s = old.w;
    }

    for (int i = 0; i < 4; i++) {
        if (i >= count) break;
        if (trail_inset[i] < 0.0) continue;  // Still burning open: it hides the trail but presses on nothing.
        vec4 from = sweepFrom(i);
        vec4 to = sweepTo(i);
        for (int k = 0; k < 8; k++) {
            float f = (float(k) + 0.5) / 8.0;
            vec4 bx = mix(from, to, f);
            float time = now - dt * (1.0 - f);
            bool inside = q.x >= bx.x && q.x < bx.x + bx.z && q.y >= bx.y && q.y < bx.y + bx.w;
            if (inside) {
                // Re-entry after more than .25 s starts a new contact and restarts the distance.
                if (e < -99.0 || e < time - 0.25) {
                    c = time - (trail_clock.w > 0.5 ? 0.62 : 0.0);  // Paper under a resting window is already dry.
                    d = 0.0;
                }
                e = time;
                s = trail_stretch[i];
                float edgeDist = min(min(q.x - bx.x, bx.x + bx.z - q.x), min(q.y - bx.y, bx.y + bx.w - q.y));
                d = max(d, max(edgeDist, 0.001));
            }
        }
    }

    // A window springing past its goal bares a sliver that was never deep below it. No fire there.
    if (e < now - 0.5 * dt && d < 14.0 + 3.0 * n(q.x, q.y, 9.0)) e = -100.0;
    if (e < -99.0) {
        color = vec4(0.0, -100.0, 0.0, 0.0);
    } else {
        color = vec4(c, e, d, s);
    }
}
