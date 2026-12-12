layout(location = 0) out vec4 color;
void main() {
    // Deliberate R/B permutation: identical coverage to the native box, but a
    // post-release staged frame is unmistakable in a screenshot. While the
    // worker pose is held (Awaiting), this pass never runs and the native
    // fiducials at their original colours/box remain the primary gate.
    vec4 source = hypr_sample_source(hypr_uv);
    color = vec4(source.b, source.g, source.r, source.a);
}
