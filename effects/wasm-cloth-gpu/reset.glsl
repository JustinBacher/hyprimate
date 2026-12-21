// The atlas holds 14 hinge colors, 4 paired edge colors, rest and mass/pin data.
void kernel(ivec3 id, inout vec4 pos, inout vec4 vel, inout vec4 coeff) {
    int i = hc_index(id);
    vec2 uv = vec2(id.xy) / 56.;
    vec2 massPin = intBitsToFloat(hc_read_table(i + 19 * 3249).xy);
    pos = vec4(intBitsToFloat(hc_read_table(i + 18 * 3249).xyz), massPin.x);
    vel = vec4(0.);
    float bias = cos(6.3 * uv.y - phase_seed);
    float seed = sin(25.13274123 * uv.x + phase_seed) * (.15 + 1.15 * uv.y) +
                 .37 * sin(10.7 * uv.y + phase_seed) + .42 * bias * (2. * uv.x - 1.);
    coeff = vec4(seed,
        .6 * bias - .85 * seed,
        (4. + 30. * (1. - uv.y) * (1. - uv.y)) * massPin.x / 480.,
        massPin.y);
}
