in vec2 localUV;
in float damage;
flat in vec4 values;
flat in vec4 misc;
layout(location=0) out vec4 color;

// NATIVE_COMMON
void main() {
    if (hypr_blur_mask) discard;
    if (misc.x < 0.5) {
        // Every possible grain threshold is at least 0.10.
        if (damage <= 0.10) {
            color=vec4(0.0);
            return;
        }
        vec2 paper=hypr_uv*hypr_size;
        float mottle=burnFbm(paper*0.019);
        float severity=smoothstep(0.10+0.19*(1.0-mottle),0.90,damage);
        float heat=misc.y*(0.25+1.25*mottle);
        vec3 rgb=burnChar(vec3(0.5),(1.0-severity)*0.055*2.6,0.055,paper/800.0,heat);
        color=vec4(rgb*severity,severity);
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
