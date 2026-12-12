layout(location = 0) out vec4 color;
in highp float hypr_state;
void main() {
    // R/B permutation makes a package-drawn frame unmistakable. Brightness
    // carries the serialized progress state (0.25 + 0.70 * progress): a
    // restored checkpoint/handoff frame matches its predecessor exactly, a
    // fresh/restarted Close starts near the dark base, and advancing Close
    // visibly brightens. The witness estimates this scale from fiducials.
    vec4 source = hypr_sample_source(hypr_uv);
    float brightness = 0.25 + 0.70 * clamp(hypr_state, 0.0, 1.0);
    color = vec4(source.b, source.g, source.r, source.a) * brightness;
    color.a = source.a;
}
