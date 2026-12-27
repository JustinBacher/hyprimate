// Printed scrap fragment. Kinds 0..3: paperFlight (wind.cuh) line by line. The framebuffer
// cannot be read, so the bounce term uses a constant under (w = .25, x - z = 0), and the cast
// shadow is black with alpha `cast` beneath the scrap. Kind 4: the shading half of shed
// (shreds.cuh). Output is premultiplied.
layout(location=0) out vec4 color;

flat in vec4 flightA; // x, y, extent, u
flat in vec4 flightB; // frac, cosine, sine, face
flat in vec4 flightC; // curve, skew, loose, fold
flat in vec4 flightD; // r, h, bank, launch
flat in vec4 chipU;   // u, v, rx, ry
flat in vec4 chipM;   // kind, z, a, unused
flat in vec4 chipN;   // b, d, anchor, life
flat in vec4 shedE;   // roll, unwind, age, frac (shed only)
in vec2 pixel;

float s(float a, float b, float t) {
    return ramp(a, b, t);
}
vec3 c(float r, float g, float b) {
    return vec3(r, g, b);
}
vec4 v(vec3 col) {
    return vec4(col, 1.0);
}
vec4 v(vec3 col, float a) {
    return vec4(col, a);
}
float len(float x, float y) {
    return length(vec2(x, y));
}
float boundary(float q, float seed) {
    return 0.84 + 0.14 * n(q + 0.21, seed, 0.5) + 0.125 * n(q, seed, 0.216) +
           0.058 * n(q, seed, 0.094);
}
float tearDepth(float q, float place, float z) {
    float bias = sin(3.71 * z);
    float drift = 0.22 * bias * q + 0.115 * n(place, z, 5.0) + 0.064 * n(place, z, 1.9);
    float nick = 0.43 * s(0.34, 0.94, n(place, z + 11.0, 4.5));
    return (0.89 + boundary(q, z) - 0.30 * q * q - 0.24 * bias * q - nick) *
           s(1.12, 0.47, abs(q) + drift);
}
// Window print sample, premultiplied; zero outside the window.
vec4 printSample(float sx, float sy) {
    if (sx < 0.0 || sy < 0.0 || sx >= win.x || sy >= win.y) {
        return vec4(0.0);
    }
    return hypr_sample_source(vec2(sx, sy) / win.xy);
}
vec3 unpremul(vec4 t) {
    return t.a > 0.0 ? t.rgb / t.a : vec3(0.0);
}

vec4 paperFlight(vec2 pos) {
    float mx = flightA.x;
    float my = flightA.y;
    float extent = flightA.z;
    float age = flightA.w;
    float frac = flightB.x;
    float cosine = flightB.y;
    float sine = flightB.z;
    float face = flightB.w;
    float curve = flightC.x;
    float skew = flightC.y;
    float loose = flightC.z;
    float fold = flightC.w;
    float rr = flightD.x;
    float hh = flightD.y;
    float bank = flightD.z;
    float launch = flightD.w;
    float pU = chipU.x;
    float pV = chipU.y;
    float ry = chipU.w;
    float rx = chipU.z;
    int kind = int(chipM.x + 0.5);
    float z = chipM.y;
    float b = chipN.x;
    float d = chipN.y;
    float anchor = chipN.z;

    float X = pos.x - mx, Y = pos.y - my;
    // The cast shadow is black with alpha `cast`: the background beneath the scrap.
    if (abs(X) > extent || abs(Y) > extent) {
        return vec4(0.0);
    }
    float uu = (X * cosine + Y * sine) / rr;
    float w = (-X * sine + Y * cosine) / hh;
    float bent = curve * (1.28 * uu * uu - 0.31) + skew * uu;
    float tilt = face + (0.46 * uu * curve + 0.14 * skew);
    float facing = min(1.0, 0.096 + 0.904 * abs(face) * (0.98 + 0.38 * uu * curve));
    float q = (w - bent) / facing;
    // Shadow falls away from the contact as the flake lifts clear of the sheet.
    float height = s(0.0, 0.34, age);
    float ox = 1.0 + 7.0 * height, oy = 2.0 + 14.0 * height;
    float su = uu - (ox * cosine + oy * sine) / rr;
    float sw = w + (ox * sine - oy * cosine) / hh - curve * (1.28 * su * su - 0.31) - skew * su;
    float depth = 1.0 - sq(su) - sq(sw / (0.3 + 0.72 * facing));
    float castA = s(-0.42 - height, 0.34, depth) * launch * (0.51 - 0.42 * height) *
                  s(0.45, 0.17, age);
    vec4 background = vec4(0.0, 0.0, 0.0, castA);

    if (abs(uu) > 1.38 || abs(q) > 1.45) {
        return background;
    }
    float fu = face < 0.0 ? -q : q;
    bool vertical = kind >= 2;
    float inward = (kind % 2 == 1) ? -uu : uu;
    float place = (vertical ? pU : pV) + fu * ry;
    float fray = n(uu + z, fu, 0.066) + 0.53 * n(fu, uu + z, 0.027);
    float depthIn = tearDepth(fu, place, z) - (0.90 + inward);
    float feather = 0.18 * fu * b + 0.16 * n(fu, z, 0.34) + 0.073 * n(fu, z, 0.13);
    float cut = 0.22 * s(0.26, 0.85, n(fu, z - 7.0, 0.43)) + 0.31 * fu * fu;
    float depthOut = 0.9 + inward + 0.044 * n(fu, z, 0.25) + loose * (feather - cut);
    float edge = min(min(depthIn, depthOut) * rr, (1.12 - abs(fu)) * hh) + 0.73 * fray;
    if (edge < -0.9) {
        return background;
    }
    float gr = n(uu + z, fu, 0.43) + 0.51 * n(fu, uu + z, 0.156) + 0.36 * fray;
    // Only after the long airborne phase do the brittle edges crumble.
    float crumble = s(0.65, 0.995, frac);
    edge -= crumble * hh * (1.19 + 0.56 * gr + 0.27 * fray);
    if (edge < -0.9) {
        return background;
    }
    float sx = pU + (vertical ? -fu * ry : uu * rx);
    float sy = pV + (vertical ? uu * rx : fu * ry);
    vec4 tex = printSample(sx, sy);
    vec3 tcol = unpremul(tex);
    float alpha = s(-0.84, 0.68, edge) * s(0.997, 0.885, frac) * tex.a * launch;
    if (alpha < 0.001) {
        return background;
    }
    // The front keeps the exact piece of window print while the underside picks up
    // skylight. A moving crease casts a narrow shadow across the curled face.
    float rear = s(0.22, -0.35, tilt);
    float fiber = n(uu + z, fu, 0.122) + 0.4 * fray;
    float crease = exp(-sq((fu - 0.56 * uu + 0.15 * gr + d * 0.39) * 3.42));
    float light = 0.91 + 0.16 * gr + 0.1 * fiber + 0.18 * fray - 0.31 * crease +
                  0.31 * curve * uu + 0.17 * bank * fu;
    float weather = s(0.092, 0.48, frac + 0.052 * gr);
    float patina = s(-0.92, 0.83, d + 0.42 * bank + 0.3 * gr);
    vec3 unburnt = mix(c(0.54, 0.416, 0.293), c(0.865, 0.777, 0.625), patina);
    vec3 mineral = mix(c(0.31, 0.25, 0.201), c(0.707, 0.684, 0.644), patina);
    vec3 stock = mix(unburnt, mineral, weather) * light;
    vec3 printC = tcol * (1.0 + 0.09 * fold * gr) + c(0.047, 0.028, 0.012) * fold;
    float charcoal = s(0.38, 0.87, frac + 0.22 * gr);
    vec3 ash = mix(c(0.19, 0.155, 0.129), c(0.62, 0.593, 0.551),
                   s(-0.62, 0.77, gr + 0.23 * fray)) * light;
    vec3 col = mix(printC, ash, weather * 0.87);
    col = mix(col, stock, rear * fold);
    col = mix(col, ash, 0.69 * charcoal);
    float dstc = edge + 0.75 * gr + 0.37 * fray;
    vec3 soot = c(0.08, 0.058, 0.046) * (0.97 + 0.48 * gr + 0.23 * fray);
    float weathered = s(4.35 + weather * 1.8, 1.17, dstc);
    col = mix(col, soot, fold * 0.86 * s(0.28, 0.76, 0.91 * gr + 0.18 * fray - 0.38 * uu) *
                         s(6.0, 0.1, dstc));
    col = mix(col, c(0.42, 0.24, 0.127) * light, weathered * (1.0 - 0.67 * weather));
    col = mix(col, soot, s(2.42 + 1.27 * weather, 0.48, dstc));
    float rim = s(1.96, 0.37, edge) * s(-0.52, 0.3, gr - 0.55 * fu + 0.34 * uu - 0.3 * bank);
    float turnT = s(0.62, 0.02, abs(tilt));
    col = mix(col, stock * 1.13, sat(0.84 * rim + turnT * 0.34) * loose);
    // Bounce light from the constant under term: w = .25, x - z = 0.
    float bounce = sat(0.67 * 0.25 + 0.5 * max(0.0, 0.0));
    col = col + fire_tint(c(0.61, 0.246, 0.058)) * (bounce * (0.74 + 0.26 * bank) * (0.37 + 0.63 * weathered));
    return mix(background, v(col), alpha);
}

vec4 shedPaint(vec2 pos) {
    float cx = flightA.x;
    float cy = flightA.y;
    float face = flightB.w;
    float cs = flightB.y;
    float sn = flightB.z;
    float f = flightB.x;
    float rr = flightD.x;
    float hh = flightD.y;
    float roll = shedE.x;
    float unwind = shedE.y;
    float pU = chipU.x;
    float pV = chipU.y;
    float rx = chipU.z;
    float ry = chipU.w;
    float z = chipM.y;
    float a = chipM.z;
    float b = chipN.x;
    float c0 = chipN.y;

    float X = pos.x - cx, Y = pos.y - cy;
    float uu = (X * cs + Y * sn) / rr;
    if (abs(uu) > 1.55) {
        return vec4(0.0);
    }
    float curve = (0.93 * uu * uu - 0.27) * unwind * (sin(roll * 0.85 + z) + 0.37 * c0);
    float vv = (-X * sn + Y * cs) / hh;
    float qq = (vv - curve) / (0.11 + 0.89 * abs(face));
    if (abs(qq) > 1.65) {
        return vec4(0.0);
    }
    float fu = face > 0.0 ? qq : -qq;
    float jit = n(uu + z, qq, 0.23) * 0.114 + n(uu - 341.0, qq + z, 0.09) * 0.077;
    float ew = boundary(fu, z);
    float eh = 0.87 + 0.134 * n(uu * 1.5, z + 81.0, 0.57) + 0.071 * n(uu, z, 0.18);
    float eu = abs(uu + 0.21 * a * fu);
    float ev = abs(fu + 0.29 * c0 * uu + 0.11 * sin(uu * 6.0 + z));
    eh *= 0.91 + 0.34 * b * uu - 0.06 * uu * uu;
    float dist = min((ew - eu) * rr, (eh - ev) * hh) - max(0.0, eu + ev - 1.23) * 0.58 * hh +
                 jit * hh;
    float erosion = s(0.091, 0.94, f);
    float under = n(uu * 1.23, fu + z, 0.66) + 0.432 * n(fu + z, uu, 0.24) +
                  0.24 * n(uu, fu + z, 0.11);
    float edge = dist - (1.06 + 0.77 * under) * erosion * hh;
    if (edge < -0.73) {
        return vec4(0.0);
    }
    float fade = s(0.97, 0.81, f) * s(0.0, 0.038, f);
    float sx = pU + uu * rx;
    float sy = pV + fu * ry;
    vec4 pix = printSample(sx, sy);
    vec3 pixC = unpremul(pix);
    float alpha = s(-0.7, 0.81, edge) * fade * pix.a;
    if (alpha < 0.001) {
        return vec4(0.0);
    }
    float fine = n(uu + z, fu, 0.048);
    float fiber = n(uu, fu + z, 0.143) + 0.45 * fine;
    float lit = 0.84 + 0.18 * face + 0.17 * uu * sin(roll) + 0.11 * fiber;
    vec3 ink = pixC * lit + c(0.063, 0.039, 0.015) * unwind;
    float rear = s(-0.14, 0.48, 0.26 - face + 0.78 * uu * unwind + 0.14 * under);
    vec3 backing = c(0.69, 0.576, 0.441) * (0.77 + 0.19 * under + 0.13 * fiber + 0.22 * uu + 0.14 * fu);
    ink = mix(ink, backing, rear);
    float coal = s(0.14, 0.69, f);
    float fray = 1.28 * under + 0.63 * fiber;
    float charWidth = 1.11 + 3.9 * coal;
    vec3 dust = c(0.087, 0.066, 0.054) * (1.0 + 0.51 * fiber + 0.38 * under + 0.14 * fine);
    vec3 ash = c(0.38, 0.339, 0.284) * sat(0.62 + 0.34 * fiber + 0.32 * under + 0.16 * fine);
    float black = s(charWidth + 0.86, 0.37, edge + fray * 0.72);
    ink = mix(ink, c(0.41, 0.217, 0.096) * (0.81 + 0.24 * fiber),
              s(charWidth + 2.8, charWidth, edge + fray));
    ink = mix(ink, dust, sat(black + 0.64 * coal));
    ink = mix(ink, ash, coal * s(-0.24, 0.72, fray + 0.19 * fine));
    // The small cross-section laid bare by a tear turns towards the viewer.
    float frill = s(2.84, 0.31, edge) * s(-0.32, 0.45, fiber - 0.54 * fu + 0.29 * under - 0.14 * a);
    vec3 exposed = c(0.68, 0.546, 0.4) * (0.87 + 0.14 * fine + 0.17 * under);
    ink = mix(ink, exposed, frill * (1.0 - coal) * 0.99);
    // Only reflected light from nearby fire: img.w = .25 for the constant under term.
    float bounce = sat(0.25 * 0.43) * (0.52 + 0.26 * face + 0.18 * uu);
    ink = ink + fire_tint(c(0.32, 0.143, 0.041)) * bounce;
    return v(ink * alpha, alpha);
}

void main() {
    int kind = int(chipM.x + 0.5);
    if (kind == 4) {
        color = shedPaint(pixel);
    } else {
        color = paperFlight(pixel);
    }
}
