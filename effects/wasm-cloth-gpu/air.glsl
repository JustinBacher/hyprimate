float pinAt(int i) {
    int col = i / 4;
    if (col == 0) return (hypr_iteration == 0 ? pins00 : pins15)[i % 4];
    if (col == 1) return (hypr_iteration == 0 ? pins01 : pins16)[i % 4];
    if (col == 2) return (hypr_iteration == 0 ? pins02 : pins17)[i % 4];
    if (col == 3) return (hypr_iteration == 0 ? pins03 : pins18)[i % 4];
    if (col == 4) return (hypr_iteration == 0 ? pins04 : pins19)[i % 4];
    if (col == 5) return (hypr_iteration == 0 ? pins05 : pins20)[i % 4];
    if (col == 6) return (hypr_iteration == 0 ? pins06 : pins21)[i % 4];
    if (col == 7) return (hypr_iteration == 0 ? pins07 : pins22)[i % 4];
    if (col == 8) return (hypr_iteration == 0 ? pins08 : pins23)[i % 4];
    if (col == 9) return (hypr_iteration == 0 ? pins09 : pins24)[i % 4];
    if (col == 10) return (hypr_iteration == 0 ? pins10 : pins25)[i % 4];
    if (col == 11) return (hypr_iteration == 0 ? pins11 : pins26)[i % 4];
    if (col == 12) return (hypr_iteration == 0 ? pins12 : pins27)[i % 4];
    if (col == 13) return (hypr_iteration == 0 ? pins13 : pins28)[i % 4];
    return hypr_iteration == 0 ? pins14.x : pins29.x;
}
vec4 movement() {
    return hypr_iteration == 0 ? motion0 : motion1;
}

vec4 predict(vec4 p, vec3 v) {
    float dt = 1. / 480.;
    if (p.w > 0.) {
        v.y += movement().z * dt;
        v *= 1. - movement().w * dt;
    }
    p.xyz += v * dt;
    return p;
}
void kernel(ivec3 id, inout vec4 nextV, inout vec4 ahead) {
    int i = hc_index(id);
    vec4 a = hc_read_pos(i);
    vec3 shift = vec3(movement().xy, 0.);
    nextV = vec4(0.);
    if (i < 57) {
        nextV.xyz = (vec3(pinAt(i), 0., 0.) + shift - a.xyz) * 120.;
        ahead = predict(a, nextV.xyz);
        return;
    }
    vec4 flow = hypr_iteration == 0 ? flow0 : flow1;
    int x = i % 57;
    vec3 u = hc_read_pos(i + int(x < 56)).xyz - hc_read_pos(i - int(x > 0)).xyz;
    vec3 v = hc_read_pos(min(i + 57, 3192 + x)).xyz - hc_read_pos(i - 57).xyz;
    vec4 coeff = hc_read_coeff(i);
    vec3 n = cross(v, u);
    n.xy += flow.z * n.z * coeff.xy;
    vec3 speed = hc_read_vel(i).xyz;
    if (dot(n, n) >= 1.e-18) {
        n = normalize(n);
        float inc = dot(speed + vec3(flow.xy, 0.), n);
        float d = a.w * .25 * (3. + 7. * min(abs(inc), 3.)) / 120.;
        speed -= n * (inc * d / (1. + d));
    }
    speed -= vec3(flow.xy, 0.) * (movement().w / 120.) * smoothstep(0., .5, strength);
    nextV.xyz =
        speed + (intBitsToFloat(hc_read_table(i + 18 * 3249)).xyz + shift - a.xyz) * (coeff.z + .25 * flow.w * a.w);
    ahead = predict(a, nextV.xyz);
}
