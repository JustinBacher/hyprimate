layout(location = 0) out vec4 color;

const float PI = 3.14159265358979323846;

float hash21(vec2 p) {
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

float inside_dist(vec2 uv) {
    return min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y));
}

// The turn itself is always computed as a right-to-left page in a turn frame; these
// maps relate that frame to the screen for direction 0 (default) through 3.
// 0 right-to-left, 1 left-to-right, 2 top-to-bottom, 3 bottom-to-top.
vec2 to_turn(vec2 uv) {
    if (direction == 1) return vec2(1.0 - uv.x, 1.0 - uv.y);
    if (direction == 2) return vec2(1.0 - uv.y, uv.x);
    if (direction == 3) return vec2(uv.y, 1.0 - uv.x);
    return uv;
}

vec2 to_screen(vec2 uv) {
    if (direction == 1) return vec2(1.0 - uv.x, 1.0 - uv.y);
    if (direction == 2) return vec2(uv.y, 1.0 - uv.x);
    if (direction == 3) return vec2(1.0 - uv.y, uv.x);
    return uv;
}

// Linear part of to_turn, so screen-fixed light directions stay correct in the turn frame.
vec2 to_turn_vector(vec2 v) {
    if (direction == 1) return -v;
    if (direction == 2) return vec2(-v.y, v.x);
    if (direction == 3) return vec2(v.y, -v.x);
    return v;
}

vec2 turn_size() {
    return direction >= 2 ? hypr_size.yx : hypr_size;
}

vec2 turn_target_size() {
    return direction >= 2 ? hypr_target_size.yx : hypr_target_size;
}

vec3 sample_front(vec2 uv, bool backward) {
    vec2 q = clamp(to_screen(uv), vec2(0.0), vec2(1.0));
    if (backward) return textureLod(destinationImage, q, 0.0).rgb;
    return textureLod(sourceImage, q, 0.0).rgb;
}

vec3 sample_under(vec2 uv, bool backward) {
    vec2 q = clamp(to_screen(uv), vec2(0.0), vec2(1.0));
    if (backward) return textureLod(sourceImage, q, 0.0).rgb;
    return textureLod(destinationImage, q, 0.0).rgb;
}

vec3 paper_back_color(vec3 frontRgb, vec2 backUv, float shade, float spec) {
    float luma = dot(frontRgb, vec3(0.2126, 0.7152, 0.0722));
    float grain = (hash21(floor(backUv * vec2(260.0, 180.0))) - 0.5) * 0.036;
    vec3 stock = vec3(0.905, 0.890, 0.858) + grain;
    // Faint mirrored bleed-through keeps the turning leaf recognizable like thin book paper.
    vec3 base = mix(frontRgb * 0.84, stock * (0.34 + 0.66 * luma), 0.44);
    float lit = mix(1.0, shade, shadow);
    return base * lit + vec3(spec * shadow);
}

vec3 render_curl(float p) {
    bool backward = hypr_direction < 0.0;
    float t = backward ? (1.0 - p) : p;
    vec2 tSize = turn_size();
    float aspect = tSize.x / max(tSize.y, 1.0);
    vec2 workUv = to_turn(hypr_uv);
    vec2 qa = vec2(workUv.x * aspect, workUv.y);
    float sinEnv = sin(t * PI);
    float endFade = smoothstep(0.0, 0.04, t) * (1.0 - smoothstep(0.96, 1.0, t));

    // Subtle diagonal lift peaks mid-turn so the corner peels like turning a real book page.
    float alpha = tilt * 0.24 * sinEnv;
    vec2 n = vec2(cos(alpha), sin(alpha));
    float dMin = 0.0;
    float dMax = aspect * n.x + n.y;
    float d = dot(qa, n);

    float rMax = mix(0.055, 0.24, curl);
    float radius = max(0.004, rMax * (0.28 + 0.72 * sinEnv));
    float axis = mix(dMax + 0.002, dMin - radius - 0.002, t);
    float s = d - axis;

    float aa = max(1.3 / max(turn_target_size().y, 1.0), 0.0005);
    vec2 invScale = vec2(1.0 / aspect, 1.0);
    vec2 lightXY = to_turn_vector(vec2(-0.36, -0.44));
    vec3 lightDir = normalize(vec3(lightXY, 0.82));
    vec3 halfVec = normalize(lightDir + vec3(0.0, 0.0, 1.0));

    // Base exposed page beneath the lifted curl.
    vec3 outRgb = sample_under(workUv, backward);
    float underShadow = shadow * 0.56 * exp(-max(s, 0.0) / (radius * 1.38 + 0.018)) * endFade;
    outRgb *= 1.0 - underShadow;

    if (s <= 0.0) {
        // Flat unpeeled portion of the turning page.
        vec3 flatRgb = sample_front(workUv, backward);
        float crease = shadow * 0.20 * exp(s / (radius * 0.65 + 0.016)) * endFade;
        flatRgb *= 1.0 - crease;

        // Soft cast shadow from the trailing edge of the rolled-over flap.
        vec2 backLocal = (qa + n * (PI * radius - 2.0 * s)) * invScale;
        float backDist = inside_dist(backLocal);
        float flapShadowDist = max(-backDist, 0.0);
        float flapShadow = shadow * 0.34 * exp(-flapShadowDist / (radius * 0.55 + 0.022)) * endFade;
        flatRgb *= 1.0 - flapShadow;
        outRgb = flatRgb;

        // Flat back flap resting above the unpeeled page.
        float backCov = smoothstep(-aa, aa, backDist);
        if (backCov > 0.001) {
            vec3 backFront = sample_front(backLocal, backward);
            vec3 nTop = vec3(0.0, 0.0, 1.0);
            float ndlTop = max(dot(nTop, lightDir), 0.0);
            float specTop = pow(max(dot(nTop, halfVec), 0.0), 18.0) * 0.24;
            float rollShade = 0.56 + 0.50 * ndlTop;
            // Subtle shadow deepening far from the roll and thin highlight along the trailing paper edge.
            rollShade *= mix(0.88, 1.0, exp(s / (radius * 2.4 + 0.04)));
            float rim = (1.0 - smoothstep(0.0, aa * 2.4, backDist)) * 0.14;
            vec3 backRgb = paper_back_color(backFront, backLocal, rollShade, specTop + rim);
            outRgb = mix(outRgb, backRgb, backCov);
        }
    } else if (s <= radius) {
        float ratio = clamp(s / radius, 0.0, 1.0);
        float asinVal = asin(ratio);
        float edgeRightCov = 1.0 - smoothstep(radius - aa, radius + aa, s);

        // Lower cylinder half: front of the page curving upward off the desk.
        float thetaLow = asinVal;
        vec2 lowLocal = (qa + n * (radius * thetaLow - s)) * invScale;
        float lowCov = smoothstep(-aa, aa, inside_dist(lowLocal)) * edgeRightCov;
        if (lowCov > 0.001) {
            vec3 lowFront = sample_front(lowLocal, backward);
            vec3 nLow = normalize(vec3(sin(thetaLow) * n.x, sin(thetaLow) * n.y, cos(thetaLow)));
            float ndl = max(dot(nLow, lightDir), 0.0);
            float foldShade = mix(1.0, 0.56 + 0.48 * ndl, shadow);
            float lowSpec = pow(max(dot(nLow, halfVec), 0.0), 16.0) * 0.12 * shadow;
            vec3 lowRgb = lowFront * foldShade + vec3(lowSpec);
            outRgb = mix(outRgb, lowRgb, lowCov);
        }

        // Upper cylinder half: back of the page wrapping over the sunlit crest.
        float thetaUp = PI - asinVal;
        vec2 upLocal = (qa + n * (radius * thetaUp - s)) * invScale;
        float upCov = smoothstep(-aa, aa, inside_dist(upLocal)) * edgeRightCov;
        if (upCov > 0.001) {
            vec3 upFront = sample_front(upLocal, backward);
            vec3 nUp = normalize(vec3(sin(thetaUp) * n.x, sin(thetaUp) * n.y, -cos(thetaUp)));
            float ndl = max(dot(nUp, lightDir), 0.0);
            float spec = pow(max(dot(nUp, halfVec), 0.0), 18.0) * 0.24;
            float crestShade = 0.56 + 0.50 * ndl;
            vec3 upRgb = paper_back_color(upFront, upLocal, crestShade, spec);
            outRgb = mix(outRgb, upRgb, upCov);
        }
    }

    return outRgb;
}

vec3 render_flip(float p) {
    bool backward = hypr_direction < 0.0;
    vec2 workUv = to_turn(hypr_uv);
    vec2 tTarget = turn_target_size();
    float sideX = backward ? (1.0 - workUv.x) : workUv.x;
    float dx = sideX - 0.5;
    float dy = workUv.y - 0.5;
    float sinEnv = sin(p * PI);

    // Flexible paper bow lets the middle of the page lead slightly ahead of its top/bottom edges.
    float bow = curl * 0.16 * sinEnv * (1.0 - 4.0 * dy * dy);
    float theta = clamp(p * PI + bow, 0.0, PI);
    float c = cos(theta);
    float sn = sin(theta);
    float camD = mix(3.4, 1.25, tilt);

    // Background open book spread beneath the turning leaf.
    vec3 outRgb;
    if (dx >= 0.0) {
        outRgb = textureLod(destinationImage, hypr_uv, 0.0).rgb;
        float rCast = shadow * 0.52 * max(c, 0.0) * exp(-dx / max(0.07 + 0.42 * max(c, 0.0), 0.04));
        float rWake = shadow * 0.16 * sinEnv * exp(-dx / 0.14);
        outRgb *= 1.0 - max(rCast, rWake);
    } else {
        outRgb = textureLod(sourceImage, hypr_uv, 0.0).rgb;
        float lCast = shadow * 0.52 * max(-c, 0.0) * exp(dx / max(0.07 + 0.42 * max(-c, 0.0), 0.04));
        float lWake = shadow * 0.16 * sinEnv * exp(dx / 0.14);
        outRgb *= 1.0 - max(lCast, lWake);
    }

    // Open-book spine crease down the center.
    float spine = shadow * 0.28 * sinEnv * exp(-abs(dx) / 0.032);
    outRgb *= 1.0 - spine;

    // Turning leaf hinged at x = 0.5 (front shows source right half, back shows destination left half).
    bool showFront = (theta < PI * 0.5);
    float onHalf = showFront ? (dx >= 0.0 ? 1.0 : 0.0) : (dx <= 0.0 ? 1.0 : 0.0);
    float denom = camD * c + dx * sn;
    float vertFade = smoothstep(0.0, 0.018, abs(c));

    if (onHalf > 0.5 && abs(denom) > 1e-5 && vertFade > 0.001) {
        float u = (dx * camD) / denom;
        float z = u * sn;
        float vLeaf = 0.5 + dy * (camD - z) / camD;
        float edgeDist = min(min(u, 0.5 - u), min(vLeaf, 1.0 - vLeaf));
        float aa = max(1.1 / max(tTarget.y, 1.0), 0.0005);
        float cov = smoothstep(-aa, aa, edgeDist) * vertFade;

        if (cov > 0.001) {
            float sx = showFront ? (0.5 + u) : (0.5 - u);
            vec2 sampleUv = clamp(vec2(backward ? (1.0 - sx) : sx, vLeaf), vec2(0.0), vec2(1.0));
            vec2 screenUv = to_screen(sampleUv);
            vec3 leafRgb = showFront
                ? textureLod(sourceImage, screenUv, 0.0).rgb
                : textureLod(destinationImage, screenUv, 0.0).rgb;

            float faceLit = mix(1.0, 0.48 + 0.52 * abs(c), shadow * 0.85);
            float sheen = 1.0 + shadow * 0.09 * sin(u * 2.0 * PI) * sinEnv;
            float foldDark = 1.0 - shadow * 0.24 * sinEnv * exp(-u / 0.045);
            float spec = pow(max(1.0 - abs(abs(c) - 0.55) * 2.2, 0.0), 4.0) * 0.08 * shadow * sinEnv;
            float rim = (1.0 - smoothstep(0.0, aa * 2.2, 0.5 - u)) * 0.14 * shadow * sinEnv;
            leafRgb = leafRgb * (faceLit * sheen * foldDark) + vec3(spec + rim);
            outRgb = mix(outRgb, leafRgb, cov);
        }
    }

    return outRgb;
}

void main() {
    float p = clamp(hypr_progress, 0.0, 1.0);
    if (p <= 0.0001) {
        color = vec4(textureLod(sourceImage, hypr_uv, 0.0).rgb, 1.0);
        return;
    }
    if (p >= 0.9999) {
        color = vec4(textureLod(destinationImage, hypr_uv, 0.0).rgb, 1.0);
        return;
    }
    vec3 rgb = (variant == 0) ? render_curl(p) : render_flip(p);
    color = vec4(rgb, 1.0);
}
