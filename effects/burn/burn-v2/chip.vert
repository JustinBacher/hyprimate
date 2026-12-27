// Printed scraps: one instanced quad per chip (64 bytes, four vec4 attributes).
// Kinds 0..3: the movement pass (wind.cuh liftOff). Kind 4: the closing shed motion
// (shreds.cuh shed with moving == false). All motion is evaluated here from age; the
// fragment stage receives the Flight terms and chip fields as flat varyings.
layout(location=0) in vec4 chipA; // age, x, y, kind
layout(location=1) in vec4 chipB; // u, v, rx, ry
layout(location=2) in vec4 chipC; // vx, vy, life, r
layout(location=3) in vec4 chipD; // a, b, d, anchor

flat out vec4 flightA; // x, y, extent, u (= max(0, age))
flat out vec4 flightB; // frac, cosine, sine, face
flat out vec4 flightC; // curve, skew, loose, fold
flat out vec4 flightD; // r, h, bank, launch
flat out vec4 chipU;   // u, v, rx, ry
flat out vec4 chipM;   // kind, z (= Scrap.r), a, unused
flat out vec4 chipN;   // b, d, anchor, life
flat out vec4 shedE;   // roll, unwind, age, frac (shed only)
out vec2 pixel;        // window px
out vec2 hypr_uv;  // Read by the runtime's source sampler.

float lag(float t, float k) {
    return (1.0 - exp(-k * t)) / k;
}

void main() {
    hypr_uv = vec2(0.0);
    float age = chipA.x;
    float px0 = chipA.y;
    float py0 = chipA.z;
    int kind = int(chipA.w + 0.5);
    vec2 uv0 = chipB.xy;
    vec2 rr = chipB.zw;
    vec2 vel = chipC.xy;
    float life = chipC.z;
    float z = chipC.w;
    float a = chipD.x;
    float b = chipD.y;
    float d = chipD.z;
    float anchor = chipD.w;
    bool shed = kind >= 4;

    float moveLife = 0.93 + 0.46 * sat((life - 0.39 - 0.19 * anchor) / 0.29) + 0.115 * anchor;
    bool alive = shed ? (age >= 0.0 && age < life) : (age >= -0.018 && age < moveLife);
    if (!alive) {
        flightA = vec4(0.0);
        flightB = vec4(0.0);
        flightC = vec4(0.0);
        flightD = vec4(0.0);
        chipU = vec4(0.0);
        chipM = vec4(0.0);
        chipN = vec4(0.0);
        shedE = vec4(0.0);
        pixel = vec2(0.0);
        gl_Position = vec4(2.0, 2.0, 0.0, 1.0);
        return;
    }

    vec2 corner = vec2(float(gl_VertexID % 2) * 2.0 - 1.0, float(gl_VertexID / 2) * 2.0 - 1.0);

    if (!shed) {
        int side = kind;
        bool vertical = side >= 2;
        bool bottom = side == 3;
        float sgn = (side % 2 == 1) ? 1.0 : -1.0;
        float u = max(0.0, age);
        float f = u / moveLife;
        float loose = ramp(-0.006, 0.155, age);
        float launch = ramp(-0.018, 0.022, age);
        // The attached lip travels with the print. Air drag arrests this inherited
        // velocity; a brief outward kick carries it past the retreating edge.
        float carry = lag(u, 16.0 + 3.9 * b);
        float freeTime = u - carry;
        float push = lag(freeTime, 5.6) * (177.0 + 133.0 * anchor + 64.0 * d);
        float turn = ramp(0.0, 0.25, u);
        float draft = max(0.0, u - (bottom ? 0.143 + 0.032 * a : 0.014));
        float rise = draft - lag(draft, 7.7 + 1.65 * d);
        // p.born * 3.31 is not available as an instance attribute; p.d * 7.0 stands in.
        float plume = sin(px0 * 0.011 + d * 7.0 + py0 * 0.005);
        float crossW = vertical ? (bottom ? -236.0 - 101.0 * anchor + 81.0 * d : 78.0 + 126.0 * d)
                                : sgn * (61.0 + 68.0 * anchor + 59.0 * d);
        float wind = crossW + 66.0 * plume;
        float lift = (bottom ? 344.0 : 357.0) + 107.0 * b + 71.0 * plume +
                     (vertical ? 0.0 : 66.0 * anchor);
        float theta = (6.02 + 1.7 * a) * u + z;
        float sway = (19.0 + 12.0 * b) * sin(theta) + 17.0 * sin(theta * 0.47 + 0.1 * z);
        float bob = (11.0 + 5.0 * a) * cos(theta * 1.23) + 6.0 * sin(16.0 * u + z);
        float dx = vel.x * carry + (vertical ? 0.0 : sgn * push) + wind * freeTime + turn * sway;
        float dy = vel.y * carry + (vertical ? sgn * push : 32.0 * a * freeTime) - lift * rise +
                   turn * bob;
        // The resting position pos + p.uv equals (px0, py0) at age 0.
        float cx = mix(px0, px0 + dx, ramp(0.0, 0.031, age));
        float cy = mix(py0, py0 + dy, ramp(0.0, 0.031, age));
        // Uneven angular acceleration, not a rigid propeller. A curling tip catches the
        // breeze first, then a broader turn alternates ink and paper faces.
        float spin = (vertical ? 1.570796327 : 0.0) + (3.93 * a - 1.6 * d) * freeTime +
                     (0.39 * sin(theta) + 0.23 * sin(1.75 * theta)) * loose;
        float roll = (b < 0.0 ? -1.0 : 1.0) * ((6.46 + 2.32 * d) * freeTime +
                     (0.93 + 0.45 * a) * loose + 0.55 * loose * sin(1.52 * theta));
        float curve = (0.54 * sin(roll + 0.42 * z) + 0.30 * d) * loose;
        float bank = sin(roll) * loose;
        float skew = 0.31 * loose * sin(theta * 1.19 + 0.7 * z);
        float scale = (1.0 + 0.046 * loose) * (1.0 - 0.21 * ramp(0.23, 0.74, f) -
                      0.48 * ramp(0.64, 1.0, f));
        float r = rr.x * scale;
        float h = rr.y * scale;
        float extent = 1.57 * length(vec2(r, h)) + 16.0;
        float fold = ramp(0.026, 0.242, u);

        flightA = vec4(cx, cy, extent, u);
        flightB = vec4(f, cos(spin), sin(spin), cos(roll));
        flightC = vec4(curve, skew, loose, fold);
        flightD = vec4(r, h, bank, launch);
        shedE = vec4(0.0);
        pixel = vec2(cx, cy) + corner * extent;
    } else {
        // Closing shed, motion half (shreds.cuh shed, moving == false).
        float f = age / life;
        float unwind = 1.0 - exp(-age * 7.9);
        float dx = (65.0 + 216.0 * a) * age + (uv0.x - 340.0) * 0.077 * unwind;
        float dy = age * (-198.0 + 122.0 * b) + (84.0 + 51.0 * a) * age * age;
        float roll = age * (7.91 + 2.8 * d) * (b > 0.0 ? 1.0 : -1.0);
        float spin = age * (4.73 * a - 1.19 * d) + 0.41 * sin(9.81 * age) * d;
        dx += (sin(age * 13.0 + z) - sin(z)) * 8.0 * unwind;
        dy += unwind * 10.0 * (cos(age * 10.0 + 0.21 * z) - cos(0.21 * z));
        float cx = px0 + dx;
        float cy = py0 + dy;
        float sc = 1.0 - 0.36 * ramp(0.18, 0.88, f);
        float r = rr.x * sc;
        float h = rr.y * sc;
        float radius = floor(length(vec2(r, h)) * 1.65 + 6.0);

        flightA = vec4(cx, cy, radius, age);
        flightB = vec4(f, cos(spin), sin(spin), cos(roll));
        flightC = vec4(0.0);
        flightD = vec4(r, h, 0.0, 0.0);
        shedE = vec4(roll, unwind, age, f);
        pixel = vec2(cx, cy) + corner * radius;
    }

    chipU = vec4(uv0, rr);
    chipM = vec4(float(kind), z, a, 0.0);
    chipN = vec4(b, d, anchor, life);
    gl_Position = CLIP_POS(pixel);
    hypr_uv = gl_Position.xy * 0.5 + 0.5;
}
