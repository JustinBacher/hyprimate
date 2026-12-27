in vec2 vSrcUv;
in vec2 vLocalUv;
in vec3 vNormal;
flat in vec4 vCut;
flat in vec4 vEdge;
flat in float vAlpha;

layout(location = 0) out vec4 fragColor;

float hash21(vec2 p) {
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

void main() {
    float cutFront = vCut.x;
    float seam = vCut.z;
    if (cutFront < 0.999) {
        float cutMask = smoothstep(0.0, 0.05, cutFront)
            * smoothstep(1.0 - cutFront - 0.04, 1.0 - cutFront + 0.025, vLocalUv.y);
        seam *= cutMask;
    }

    float edgeActive = mix(vEdge.x, vEdge.y, step(0.5, vLocalUv.x));
    float edgeDistPx = min(vLocalUv.x, 1.0 - vLocalUv.x) * vEdge.z;
    float slitInset = 0.72 * seam * edgeActive;
    float cov = seam > 0.004
        ? smoothstep(slitInset - 0.65, slitInset + 0.55, edgeDistPx)
        : 1.0;
    if (cov < 0.04) discard;

    vec4 src = hypr_sample_source(vSrcUv);
    if (src.a < 0.003) discard;

    float shading = vCut.w;
    vec3 n = normalize(vNormal);
    bool front = n.z >= 0.0;
    vec3 nf = front ? n : -n;
    vec3 light = normalize(vec3(-0.32, -0.52, 0.80));
    float tilt = clamp(1.0 - nf.z, 0.0, 1.0);
    float ndl = max(dot(nf, light), 0.0);
    float activeShade = clamp(tilt * 3.0 + seam, 0.0, 1.0);
    float litMix = clamp(shading * (0.28 * activeShade + 0.95 * tilt + 0.65 * seam), 0.0, 1.0);
    float diffuse = mix(1.0, 0.62 + 0.52 * ndl, litMix);
    float spec = pow(max(dot(reflect(-light, nf), vec3(0.0, 0.0, 1.0)), 0.0), 14.0)
        * 0.14 * shading * tilt;

    float grain = (hash21(floor(vSrcUv * vec2(220.0, 320.0))) - 0.5) * 0.045;
    float bevel = (1.0 - smoothstep(slitInset, slitInset + 2.3, edgeDistPx)) * seam * edgeActive;
    float crease = (1.0 - smoothstep(slitInset, slitInset + 1.05, edgeDistPx)) * seam * edgeActive;
    vec3 paperStock = vec3(0.925, 0.905, 0.862) + grain;
    vec3 edgeStock = vec3(0.97, 0.955, 0.925) + grain * 0.6;

    vec3 outRgb;
    if (front) {
        outRgb = src.rgb * diffuse + vec3(spec) * src.a;
        outRgb = mix(outRgb, edgeStock * src.a, bevel * 0.58 * (0.45 + 0.55 * shading));
        outRgb *= 1.0 - crease * 0.24 * (0.4 + 0.6 * shading);
    } else {
        float backShade = mix(0.92, 0.56 + 0.52 * ndl, clamp(0.35 + 0.65 * shading, 0.0, 1.0));
        vec3 baseBack = mix(paperStock * src.a, src.rgb, 0.14);
        outRgb = baseBack * backShade;
        outRgb = mix(outRgb, edgeStock * src.a, bevel * 0.45);
        outRgb *= 1.0 - crease * 0.20;
    }

    float a = src.a * cov * vAlpha;
    fragColor = vec4(outRgb * (cov * vAlpha), a);
}
