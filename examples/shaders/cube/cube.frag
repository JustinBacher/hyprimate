in vec3 tint;
flat in int face;
layout(location = 0) out vec4 color;

// The native material samples level zero with linear filtering and clamps at
// the capture edge. Restrict the clamp to the supplied image subrectangle.
vec3 sampleChart(sampler2D image, vec4 rect, vec2 uv) {
    vec2 halfTexel = 0.5 / vec2(textureSize(image, 0));
    vec2 lo = rect.xy + halfTexel;
    vec2 hi = max(lo, rect.xy + rect.zw - halfTexel);
    return textureLod(image, clamp(rect.xy + uv * rect.zw, lo, hi), 0.0).rgb;
}

void main() {
    vec3 rgb = tint;
    if (face == 0) {
        rgb *= sampleChart(hypr_source, hypr_source_uv, hypr_uv);
    } else if (face == 1) {
        rgb *= sampleChart(hypr_destination, hypr_destination_uv, hypr_uv);
    } else if (face == 2) {
        vec2 p = hypr_uv * vec2(0.88, 0.83) + vec2(0.14, 0.19);
        float light = exp(-dot(p, p));
        rgb = mix(vec3(0.048, 0.060, 0.075), vec3(0.119, 0.147, 0.173), light);
    }
    color = vec4(rgb, 1.0);
}
