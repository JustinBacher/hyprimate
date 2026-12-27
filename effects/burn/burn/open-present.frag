uniform sampler2D openScene;
layout(location=0) out vec4 color;

void main() {
    if (hypr_event != 0 || hypr_window_rounding <= 0.0) discard;
    vec2 windowUV = hypr_window_uv();
    vec2 bodyUV = (windowUV - body_capture.xy) / body_capture.zw;
    if (any(lessThan(bodyUV, vec2(0.0))) || any(greaterThanEqual(bodyUV, vec2(1.0)))) discard;
    float openBodyCoverage = 1.0;
    vec2 bodySize = hypr_size * body_capture.zw;
    float radius = bodyUV.y < 0.5 ? (bodyUV.x < 0.5 ? hypr_window_radii.x : hypr_window_radii.y)
                                  : (bodyUV.x < 0.5 ? hypr_window_radii.w : hypr_window_radii.z);
    vec2 p = abs(bodyUV * bodySize - bodySize * 0.5) - (bodySize * 0.5 - radius) + 1.0 / bodySize;
    if (radius > 0.0 && p.x + p.y > radius) {
        float power = hypr_window_rounding_power;
        float distance = pow(pow(p.x, power) + pow(p.y, power), 1.0 / power);
        const float smoothing = 3.14159265 / 5.34665793;
        openBodyCoverage =
            1.0 - smoothstep(0.0, 1.0, (distance - radius + smoothing) / (2.0 * smoothing));
    }
    vec4 scene = texture(openScene, windowUV);
    if (hypr_blur_mask) {
        float mask = scene.r * openBodyCoverage;
        if (mask < 0.001) discard;
        color = vec4(mask);
        return;
    }
    vec4 outColor = scene * openBodyCoverage;
    if (outColor.a < 0.001) discard;
    color = outColor;
}
