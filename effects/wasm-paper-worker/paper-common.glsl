vec2 paper_source_size() { return hypr_size * hypr_scale; }
vec2 paper_center(vec2 source_size) {
    return source_size * 0.5 + floor((hypr_target_size - source_size) * 0.5);
}
float paper_unit(vec2 source_size) { return sqrt(source_size.x) * sqrt(source_size.y); }
vec2 paper_material_uv(int vertex_id) {
    return vec2(float(vertex_id % 25), float(vertex_id / 25)) / 24.0;
}
