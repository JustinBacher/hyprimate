#undef main

void main() {
    vec2 local = hypr_physical_window_uv();
    // Private evidence only: time bits, complement and magic in source-local pixels.
    // The tag identifies this shader raster, not output presentation.
    vec2 marker = floor(local * p20.zw) - vec2(8.0);
    if (all(greaterThanEqual(marker, vec2(0.0))) && all(lessThan(marker, vec2(48.0)))) {
        highp ivec2 cell = ivec2(floor(marker / 4.0));
        bool border = cell.x == 0 || cell.y == 0 || cell.x == 11 || cell.y == 11;
        bool white = border ? ((cell.x + cell.y) % 2 == 0) : false;
        if (!border) {
            highp int bit = (cell.y - 1) * 10 + cell.x - 1;
            highp uint value = floatBitsToUint(p12.y);
            if (bit >= 64) value = 0xd39a65c7u;
            highp uint shift = uint(bit % 32);
            white = ((value >> shift) & 1u) != 0u;
            if (bit >= 32 && bit < 64) white = !white;
        }
        frag = white ? vec4(1.0) : vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    hypr_smoke_composite();
}
