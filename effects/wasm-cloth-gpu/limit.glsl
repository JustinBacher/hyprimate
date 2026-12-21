void kernel(ivec3 id, inout float correction) {
    float peak = 0.;
    for (int x = 0; x < 57; x++) peak = max(peak, hc_read_peaks(x));
    correction = (peak > 9. ? .10 : .08) / 56.;
}
