vec3 at(ivec2 p) {
    return hc_read_world(ivec3(p, 0)).xyz;
}
void face(ivec2 p, ivec2 a, ivec2 b, ivec2 c, inout vec3 n) {
    if (all(equal(p, a)) || all(equal(p, b)) || all(equal(p, c))) {
        vec3 u = at(a);
        n += cross(at(b) - u, at(c) - u);
    }
}
float horizon(vec3 p, vec3 n, ivec2 q) {
    vec3 d = at(q) - p;
    return dot(n, d) / sqrt(dot(d, d) + 1.e-10);
}
void kernel(ivec3 id, inout vec4 screenP, inout vec4 frontN, inout vec4 backN) {
    ivec2 q = id.xy;
    vec3 n = vec3(0.);
    vec3 p = at(q);
    for (int y = -1; y <= 0; y++)
        for (int x = -1; x <= 0; x++) {
            ivec2 a = q + ivec2(x, y);
            if (a.x < 0 || a.y < 0 || a.x >= 56 || a.y >= 56) continue;
            ivec2 b = a + ivec2(0, 1), c = a + ivec2(1, 0);
            face(q, a, b, c, n);
            face(q, c, b, a + ivec2(1, 1), n);
        }
    if (dot(n, n) > 0.) n = normalize(n);
    vec2 shadow = vec2(0.);
    for (int i = 0; i < 4; i++) {
        ivec2 d = i == 0   ? ivec2(1, 0)
                  : i == 1 ? ivec2(-1, 0)
                  : i == 2 ? ivec2(0, 1)
                           : ivec2(0, -1);
        float a = horizon(p, n, clamp(q + 2 * d, ivec2(0), ivec2(56)));
        float b = horizon(p, n, clamp(q + 6 * d, ivec2(0), ivec2(56)));
        float v = .6 * a + .4 * b;
        shadow += max(vec2(v, -v), vec2(0.));
    }
    shadow = min(vec2(.32), shadow * .26);
    screenP = vec4(p.xy * 3. / max(.75, 3. - p.z), p.z, 0.);
    frontN = vec4(n * (1. + shadow.x), 0.);
    backN = vec4(-n * (1. + shadow.y), 0.);
}
