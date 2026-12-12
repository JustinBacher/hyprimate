layout(location = 0) out vec4 color;
void main() {
    // Direct R/B swap of the window source at the same UV: no offset, no
    // scale. Every rendered frame is visibly distinct from the native
    // window at the identical box, so a harness can tell package frames
    // apart from native fallback by colour alone.
    vec4 source = hypr_sample_source(hypr_window_uv());
    color = vec4(source.b, source.g, source.r, source.a);
}
