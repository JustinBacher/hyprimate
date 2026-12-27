// Reflectance of film `thick` nm thick at viewing cosine `c`, averaged over a relative thickness
// spread the pixel cannot resolve.
vec3 film(float thick, float c, float spread) {
    vec2 at=vec2(filmThicknessU(thick),c);
    vec3 R=texture(filmLut,vec2(clamp(at.x,0.0,1.0),at.y)).rgb;
    if (spread<=.01) return R;
    vec3 lo=texture(filmLut,vec2(clamp(at.x*(1.0-spread),0.0,1.0),at.y)).rgb;
    vec3 hi=texture(filmLut,vec2(clamp(at.x*(1.0+spread),0.0,1.0),at.y)).rgb;
    return (lo+R+hi)/3.0;
}
// Thickness of the wall at unit-sphere point P: gravity drains it from the cap toward the bottom,
// and the film flow advects a marbled thickness pattern that is only as fine as can be resolved.
float thickness(vec3 P, float base, float seed, float flow, float detail) {
    vec3 q=P*mix(1.1,2.4,detail)+vec3(seed*17.0,seed*31.0,flow*.12);
    float turn=flow*.15;
    q.xy=mat2(cos(turn),-sin(turn),sin(turn),cos(turn))*q.xy;
    vec3 warp=q+(vec3(noise(q*.8),noise(q*.8+vec3(5.2,1.3,2.7)),0.0)*2.0-1.0)*1.1;
    float marble=(noise(warp)*.65+noise(warp*2.1+3.1)*.35)*2.0-1.0;
    // Screen y points down: the lower wall holds the drained liquid.
    return base*exp(.32*P.y+.55*detail*marble);
}
