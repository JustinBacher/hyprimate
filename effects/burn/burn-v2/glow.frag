// Burn glow: composite's bloom term (take6.cu `composite`) as an additive overlay, alpha 0.
// bloom covers the whole gas field, whatever its own resolution.
uniform highp sampler2D bloom;
layout(location=0) out vec4 color;

void main() {
    if (FIELD_FADE <= 0.0 || HIDDEN(VIEW_POS)) {
        color = vec4(0.0);
        return;
    }
    vec2 uv = clamp((VIEW_POS - FIELD_ORIGIN) / FIELD_SPAN, 0.0, 1.0);
    vec4 l = textureLod(bloom, uv, 0.0);
    float b = dot(l.xyz, vec3(0.105, 0.166, 0.218));
    color = vec4(fire_tint(vec3(1.0, 0.326, 0.061)) * b * FIELD_FADE * REACH(VIEW_POS), 0.0);
}
