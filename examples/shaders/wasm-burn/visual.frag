in vec2 localUV;
in float damage;
flat in vec4 values;
flat in vec4 misc;
layout(location=0) out vec4 color;

float hashCell(vec2 cell) {
    vec3 p=fract(vec3(cell.xyx)*vec3(0.1031,0.1030,0.0973));
    p+=dot(p,p.yzx+33.33);
    return fract((p.x+p.y)*p.z);
}
float grain(vec2 p) {
    vec2 i=floor(p), f=fract(p);
    f=f*f*(3.0-2.0*f);
    return mix(mix(hashCell(i),hashCell(i+vec2(1,0)),f.x),
               mix(hashCell(i+vec2(0,1)),hashCell(i+vec2(1,1)),f.x),f.y);
}
void main() {
    if (misc.x < 0.5) {
        // Every possible grain threshold is at least 0.10.
        if (damage <= 0.10) {
            color=vec4(0.0);
            return;
        }
        vec2 paper=hypr_uv*hypr_size;
        float stock=grain(paper*vec2(0.027,0.042));
        float fiber=grain(paper*vec2(0.071,0.21)+19.0);
        float mottle=0.7*stock+0.3*fiber;
        float severity=smoothstep(0.10+0.29*(1.0-mottle),0.87,damage);
        float alpha=severity*(0.67+0.26*fiber);
        float heat=misc.y*severity*smoothstep(0.48,0.78,mottle);
        float ash=smoothstep(0.56,0.87,stock)*(0.40+0.60*fiber);
        float crust=smoothstep(0.26,0.74,mottle);
        vec3 coal=mix(vec3(0.018,0.015,0.014),vec3(0.085,0.073,0.062),crust);
        coal=mix(coal,vec3(0.19,0.175,0.155),ash);
        vec3 rgb=coal+vec3(0.53,0.15,0.025)*heat+vec3(0.16,0.10,0.025)*heat*heat;
        color=vec4(rgb*alpha,alpha);
    } else {
        vec2 q=localUV*2.0-1.0;
        float coverage;
        vec3 rgb;
        float alpha;
        if (misc.x < 2.5) {
            float c=cos(values.y), s=sin(values.y);
            q=mat2(c,-s,s,c)*q;
            coverage=1.0-smoothstep(0.65,1.0,max(abs(q.x),abs(q.y)*(1.0+0.4*values.w)));
            rgb=mix(vec3(0.20,0.14,0.09),vec3(0.035,0.025,0.019),clamp(values.z,0.0,1.0));
            alpha=values.x*0.65*coverage;
        } else {
            coverage=1.0-smoothstep(0.2,1.0,length(q));
            bool smoke=misc.x<3.5;
            rgb=smoke ? vec3(0.16,0.14,0.12) : vec3(0.75,0.29,0.065);
            alpha=values.x*(smoke ? 0.18 : 0.65)*coverage;
        }
        color=vec4(rgb*alpha,alpha);
    }
}
