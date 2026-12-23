// loc0 (birth, x, y, radius) ; loc1 (life, z, k, kind) ; loc2 (age, stock r, g, b).
// Motion is evaluated here from age alone, as in pieces.cuh. Fragment inputs carry only
// the precomputed shape terms each kind needs.
layout(location=0) in vec4 pieceBirth;
layout(location=1) in vec4 pieceMotion;
layout(location=2) in vec4 pieceAge;

flat out vec4 v_a;
flat out vec4 v_b;
flat out vec4 v_c;
flat out vec4 v_d;
flat out vec3 v_stock;
out vec2 v_local;
out vec2 hypr_uv;  // Expected by the runtime's fragment prelude.
out vec2 v_place;  // Where this fragment lands, in the units CLIP_POS takes.

void main() {
    hypr_uv = vec2(0.0);
    float birth = pieceBirth.x;
    float x = pieceBirth.y;
    float y = pieceBirth.z;
    float r = pieceBirth.w;
    float life = pieceMotion.x;
    float z = pieceMotion.y;
    float a = pieceMotion.z;
    float kind = pieceMotion.w;
    float age = pieceAge.x;
    int k = int(kind + 0.5);

    if (age < 0.0 || age >= life) {
        gl_Position = vec4(2.0, 2.0, 0.0, 1.0);
        v_local = vec2(0.0);
        v_place = vec2(0.0);
        v_a = v_b = v_c = v_d = vec4(0.0);
        v_stock = vec3(0.0);
        return;
    }

    float f = age / life;
    float b = sin(z * 26.14), d = cos(z * 17.52), w = cos(z * 8.97);
    float wind = 80.0 + 69.0 * sin(birth * 2.75 + y * 0.0081);
    float drag = 1.0 - exp(-7.0 * age);
    float wave = 12.23 * age + z;
    float up = k == 0 ? 536.0 + 239.0 * b : (k == 1 ? 230.0 + 139.0 * b : 164.0 + 135.0 * b);
    float falls = k < 2 ? 42.0 : 96.0 + 91.0 * d;
    float dx = (wind * 0.72 + a * (k == 0 ? 226.0 : 140.0)) * age +
               (k == 0 ? 1.6 : 8.0) * drag * (sin(wave) - sin(z));
    float dy = (-up + falls * age) * age +
               drag * (k < 2 ? 3.0 : 9.0) * (sin(wave * 0.71) - sin(z * 0.71));
    vec2 centre = vec2(x + dx, y + dy);
    float spin = 3.1 * a + age * (k < 2 ? 13.0 : 5.6) * w;
    float roll = age * (7.1 + 3.14 * d);
    float face = cos(roll);
    float strength = ramp(1.0, 0.52, f) * ramp(0.0, 0.035, f);
    float radius = k == 0 ? 12.0 : r * 1.52 + 4.0;

    vec2 corner = vec2(float(gl_VertexID & 1), float((gl_VertexID >> 1) & 1));
    vec2 local = (corner * 2.0 - 1.0) * radius;
    v_local = local;
    v_stock = pieceAge.yzw;

    if (k == 0) {
        float sl = (wind * 0.72 + a * 226.0) / up;
        float yscale = 1.0 / (1.33 + 0.0048 * up);
        float intensity = sat(0.67 + 0.33 * cos(age * 31.0 + z)) * (0.8 + 0.17 * w) * strength;
        v_a = vec4(sl, yscale, intensity, r);
        v_b = vec4(0.0);
        v_c = vec4(0.0);
        v_d = vec4(0.0, 0.0, 0.0, kind);
    } else {
        float R = r * (1.0 - 0.44 * ramp(0.02, 0.98, f));
        float h = (0.18 + 0.57 * abs(face)) * (0.91 + 0.24 * w);
        v_a = vec4(cos(spin), sin(spin), R, h);
        v_b = vec4(sin(roll + 0.65), sin(roll), z, d);
        v_c = vec4(face, w, ramp(0.07, 0.71, f), ramp(0.2, 1.0, f));
        v_d = vec4(ramp(0.89, 0.21, f), ramp(1.0, 0.8, f) * ramp(0.0, 0.031, f), strength, kind);
    }

    gl_Position = CLIP_POS(centre + local);
    v_place = centre + local;
}
