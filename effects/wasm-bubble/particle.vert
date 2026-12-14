layout(location=0) in vec4 geometry;
layout(location=1) in vec4 detail;
out vec2 hypr_uv;
out vec2 pixel, centre, tail;
out vec4 params;
void main() {
    vec2 sourceSize=hypr_target_size/hypr_domain.zw;
    vec2 scale=sourceSize/hypr_size;
    vec2 canvasCentre=(.5-hypr_domain.xy)*sourceSize;
    centre=canvasCentre+geometry.xy*scale;
    tail=canvasCentre+geometry.zw*scale;
    float r=max(detail.x,detail.y)*max(scale.x,scale.y)+2.0+detail.w*2.0;
    vec2 lo=min(centre,tail)-r, hi=max(centre,tail)+r;
    vec2 corner=vec2(float((gl_VertexID<<1)&2),float(gl_VertexID&2));
    pixel=mix(lo,hi,corner);
    hypr_uv=pixel/hypr_target_size; gl_Position=vec4(hypr_uv*2.0-1.0,0,1);
    params=vec4(detail.xy*max(scale.x,scale.y),detail.zw);
}
