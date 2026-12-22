in vec2 materialUV, localUV;
in vec3 surfacePosition, surfaceNormal;
in vec4 properties;
layout(location=0) out vec4 color;

float burnArrival(vec2 uv, float seedPhase, float variation) {
    vec2 p=2.0*uv-1.0;
    float r=max(abs(p.x),abs(p.y));
    float v=clamp(variation,0.0,1.0);
    if(r<=0.0 || v<=0.0) return clamp(r,0.0,1.0);
    float angle=atan(p.y,p.x);
    float b1=seedPhase*1.61803399;
    float b2=seedPhase*2.71828183+1.1;
    float a=angle+0.24*v*sin(3.0*angle+seedPhase)+0.12*v*cos(5.0*angle-1.3*seedPhase);
    float grain=0.5+0.18*sin(3.0*a+seedPhase)+0.14*sin(7.0*a-seedPhase)+
        0.10*sin(13.0*a+2.0*seedPhase)+0.06*cos(19.0*a+1.7*seedPhase)+0.02*sin(37.0*a-seedPhase);
    float dir=clamp(0.5+0.5*(0.78*cos(angle-b1)+0.22*cos(2.0*angle-b2)),0.0,1.0);
    float baseR=mix(r,length(p)*0.70710678,0.72*v);
    float wrap=smoothstep(0.10,0.68,dir);
    float pwr=mix(1.0,mix(1.92,0.42,smoothstep(0.08,0.88,dir)),v);
    float edgeCap=mix(1.0,(0.48+0.48*wrap)*(1.0-0.24*grain),v);
    float site=0.5+0.5*cos(5.0*a+seedPhase+0.8*sin(3.0*a-b2));
    float site2=site*site,site4=site2*site2;
    float stepV=pow(max(baseR,1e-6),pwr);
    float wave=clamp(stepV+0.018*v*sin(6.28318530718*stepV)*sin(9.0*a+b2),0.0,1.0);
    float core=clamp(wave*edgeCap+(1.0-edgeCap)*pow(max(baseR,1e-6),3.0)*0.42*smoothstep(0.24,0.88,dir+0.28*site),0.0,1.0);
    float corner=min(abs(p.x),abs(p.y))/r;
    float cornerBoost=smoothstep(0.70,1.0,r)*(corner*corner*corner)*v;
    float siteBoost=0.92*smoothstep(0.72,1.0,r)*site4*smoothstep(0.18,0.85,dir)*v;
    float weight=clamp(max(cornerBoost,siteBoost),0.0,1.0);
    return mix(core,max(core,r),weight);
}
float burnHash(vec2 cell) {
    vec3 p=fract(vec3(cell.xyx)*vec3(0.1031,0.1030,0.0973));
    p+=dot(p,p.yzx+33.33);
    return fract((p.x+p.y)*p.z);
}
// Hash only lattice corners; interpolation keeps ash and pores spatially coherent.
float burnGrain(vec2 point) {
    vec2 cell=floor(point);
    vec2 fraction=fract(point);
    fraction=fraction*fraction*(3.0-2.0*fraction);
    return mix(mix(burnHash(cell),burnHash(cell+vec2(1.0,0.0)),fraction.x),
        mix(burnHash(cell+vec2(0.0,1.0)),burnHash(cell+vec2(1.0)),fraction.x),fraction.y);
}
float burnFbm(vec2 point) {
    const mat2 TURN=mat2(0.8,-0.6,0.6,0.8);
    float broad=burnGrain(point);
    point=TURN*point*2.03+vec2(17.3,9.1);
    float middle=burnGrain(point);
    point=TURN*point*2.07+vec2(4.7,21.2);
    return broad*0.57+middle*0.29+burnGrain(point)*0.14;
}
vec2 burnWarp(vec2 uv, float heat) {
    return uv+(vec2(burnGrain(uv*28.0),burnGrain(uv*28.0+vec2(23.7,8.3)))-0.5)*0.003*heat;
}
// Recolor only emitted light. Red carries intensity in the orange palette;
// excess green at hot cores lifts the other channels toward the peak.
vec3 fireLight(vec3 warm) {
    float peak=max(fire_color.r,max(fire_color.g,fire_color.b));
    float highlight=max(0.0,warm.g-0.28*warm.r);
    vec3 tinted=fire_color.rgb*warm.r+(vec3(peak)-fire_color.rgb)*highlight;
    return mix(warm,tinted,fire_color.a);
}
// Shared by wallpaper, retained window, and flakes: muted coal, not opaque white speckles.
vec3 charPalette(float amount, float heat) {
    vec3 coal=mix(vec3(0.12,0.061,0.031),vec3(0.019,0.017,0.015),clamp(amount,0.0,1.0));
    return coal+fireLight(vec3(1.0,0.19,0.012)*heat+vec3(0.55,0.35,0.055)*heat*heat);
}
vec3 burnChar(vec3 content, float distance, float width, vec2 uv, float heat) {
    float mottle=burnFbm(uv*23.0);
    vec2 fibers=uv*vec2(9.0,112.0)+vec2(mottle*3.5,mottle*2.0);
    float fiber=burnGrain(fibers);
    float amount=1.0-smoothstep(0.0,width*2.6,distance);
    float glow=exp(-abs(distance)/max(width*0.20,0.0001))*heat*(0.45+0.8*mottle);
    float ink=dot(content,vec3(0.2126,0.7152,0.0722));
    vec3 carbon=charPalette(amount,glow)+vec3(ink*(0.34+0.13*mottle));
    carbon*=0.76+0.30*mottle+0.10*fiber;
    // Sparse broad ash islands retain the original dark ink, never independent bright pixels.
    float ash=smoothstep(0.57,0.78,mottle)*(0.35+0.65*fiber)*(1.0-clamp(glow,0.0,1.0));
    carbon=mix(carbon,vec3(0.20+ink*0.45),ash*0.72);
    float crease=1.0-smoothstep(0.015,0.075,abs(fiber-0.48));
    carbon*=1.0-crease*0.15;
    return mix(content,carbon,amount)+fireLight(vec3(0.22,0.033,0.002))*crease*glow;
}
void main() {
    float openBodyCoverage=1.0;
    if(hypr_event==0 && hypr_window_rounding>0.0) {
        vec2 windowUV=hypr_window_uv();
        vec2 bodyUV=(windowUV-body_capture.xy)/body_capture.zw;
        if(any(lessThan(bodyUV,vec2(0.0))) || any(greaterThanEqual(bodyUV,vec2(1.0)))) discard;
        vec2 bodySize=hypr_size*body_capture.zw;
        float radius=bodyUV.y<0.5 ? (bodyUV.x<0.5 ? hypr_window_radii.x : hypr_window_radii.y)
                                  : (bodyUV.x<0.5 ? hypr_window_radii.w : hypr_window_radii.z);
        vec2 p=abs(bodyUV*bodySize-bodySize*0.5)-(bodySize*0.5-radius)+1.0/bodySize;
        if(radius>0.0 && p.x+p.y>radius) {
            float power=hypr_window_rounding_power;
            float distance=pow(pow(p.x,power)+pow(p.y,power),1.0/power);
            const float smoothing=3.14159265/5.34665793;
            openBodyCoverage=1.0-smoothstep(0.0,1.0,(distance-radius+smoothing)/(2.0*smoothing));
        }
    }
    float kind=properties.x;
    float heat=properties.y;
    float opacity=properties.z;
    if(kind>1.5) {
        if(hypr_blur_mask) discard;
        float radius=length(localUV*2.0-1.0);
        float coverage=1.0-smoothstep(0.35,1.0,radius);
        vec3 rgb=kind>2.5 ? charPalette(1.0,heat*1.7) : vec3(0.15+properties.w*0.54);
        float a=coverage*opacity;
        color=vec4(rgb*a,a)*openBodyCoverage;
        return;
    }
    float arrival=burnArrival(materialUV,seed_phase,variation);
    float distance=threshold-arrival;
    if(kind<0.5 && threshold<=0.0) discard;
    if(kind<0.5 && threshold<1.0 && distance<0.0) {
        if(hypr_blur_mask) discard;
        float fade=4.0*threshold*(1.0-threshold);
        float edge=smoothstep(0.0,0.055,-distance);
        float sootAlpha=0.0;
        if(scorch_opacity*fade*edge>=0.001) {
            float soot=0.45+0.55*burnFbm(materialUV*23.0);
            sootAlpha=scorch_opacity*fade*edge*soot;
        }
        vec4 veil=vec4(vec3(0.025,0.012,0.006)*sootAlpha,sootAlpha);
        if(closing==0 && opening_rim>0.0 && -distance<0.055*2.6) {
            float d=-distance;
            float rim=1.0-smoothstep(0.055*0.25,0.055*2.6,d);
            float mottle=burnGrain(materialUV*vec2(250.0,170.0));
            float glow=exp(-d/(0.055*0.20))*(0.55+0.45*mottle);
            float alpha=opening_rim*rim*(0.55+0.35*mottle);
            vec3 rgb=vec3(0.035,0.017,0.009)+fireLight(vec3(1.0,0.20,0.015))*glow;
            veil=vec4(rgb*alpha,alpha)+veil*(1.0-alpha);
        }
        if(veil.a<0.001) discard;
        color=veil*((hypr_event==0 && hypr_window_rounding>0.0) ? openBodyCoverage : hypr_window_rounding_coverage(materialUV));
        return;
    }
    float coverage=1.0;
    float exposed=0.0;
    if(kind>0.5) {
        // Intersect a torn patch with an oblique fracture in material space.
        // Its exposed outline keeps receding as the detached sheet oxidizes.
        vec2 p=localUV*2.0-1.0;
        float fiber=burnGrain(materialUV*157.0);
        float footprint=max(max(abs(p.x),abs(p.y)),abs(p.x*0.68+p.y*0.76+0.15));
        exposed=0.98-0.51*properties.w-(footprint+0.22*(fiber-0.5));
        coverage=smoothstep(-0.055,0.035,exposed);
        if(coverage<=0.0) discard;
    }
    float heated=kind>0.5 ? heat :
        (closing!=0 && threshold<1.0 ? heat*(1.0-smoothstep(0.055*0.15,0.055*1.2,distance)) : 0.0);
    vec2 sampleUV=heated>0.0 ? burnWarp(materialUV,heated) : materialUV;
    vec4 texel=hypr_sample_source(clamp(sampleUV, 0.5 / (hypr_snapshot_backing.x > 0 ? hypr_snapshot_rect.zw : vec2(textureSize(hypr_source, 0)) * hypr_source_uv.zw), 1.0 - 0.5 / (hypr_snapshot_backing.x > 0 ? hypr_snapshot_rect.zw : vec2(textureSize(hypr_source, 0)) * hypr_source_uv.zw)));
    // Captures are premultiplied. Material arithmetic operates on straight RGB.
    float sourceWindowCoverage=kind<0.5 ? ((hypr_event==0 && hypr_window_rounding>0.0) ? openBodyCoverage : hypr_window_rounding_coverage(materialUV)) : 1.0;
    vec3 content=texel.a>0.0001 ? texel.rgb/texel.a : vec3(0.0);
    if(hypr_blur_mask) {
        float mask=texel.r*opacity*coverage*((hypr_event==0 && hypr_window_rounding>0.0) ? openBodyCoverage : 1.0);
        if(mask<0.001) discard;
        color=vec4(mask);
        return;
    }
    if((hypr_event==2 || hypr_event==3) && kind<0.5 && threshold>=1.0) {
        vec2 p=(materialUV-body_capture.xy)*hypr_size;
        vec4 edge=vec4(p,body_capture.zw*hypr_size-p);
        if(all(greaterThanEqual(edge,vec4(0.0))) && any(lessThan(edge,vec4(14.0)))) {
            float grain=burnGrain(p*0.095+vec2(seed_phase,hypr_elapsed*6.0));
            vec4 glow=motion_heat*(1.0-smoothstep(vec4(0.0),vec4(5.0+5.0*grain),edge));
            float strength=max(max(glow.x,glow.y),max(glow.z,glow.w));
            // A fire reflection on the bevel, not a second burnt sheet over the client.
            vec3 reflected=fireLight(vec3(1.0,0.18+0.25*grain,0.035));
            content=mix(content,reflected,strength*strength*(0.66+0.28*grain));
        }
    }
    vec3 n=normalize(surfaceNormal);
    float lighting=0.55+0.45*max(0.0,dot(n,normalize(vec3(-0.35,-0.45,1.0))));
    bool burning=(closing!=0 && threshold<1.0) || kind>0.5;
    if(burning && (kind>0.5 || distance<0.055*2.6)) {
        float d=kind>0.5 ? 0.055*clamp(exposed,0.0,0.8) : distance;
        content=burnChar(content,d,0.055,materialUV,heat);
        // The reverse face is fibrous carbon, not a mirrored bright window.
        if(n.z<0.0) content=mix(charPalette(0.8,heat*0.15),content,0.16);
        content*=mix(1.0,lighting,kind>0.5 ? 1.0 : 1.0-smoothstep(0.0,0.055*2.6,d));
    }
    if(kind<0.5 && closing!=0 && threshold<1.0) {
        // Small separated bites at the hot front produce brittle breakup rather
        // than an opacity wipe. Detached pieces retain their own image footprint.
        float brittle=burnGrain(materialUV*170.0);
        if(distance<0.055*0.20 && brittle>0.72+0.28*distance/(0.055*0.20)) discard;
    }
    float a=texel.a*opacity*coverage*(kind<0.5 ? sourceWindowCoverage : ((hypr_event==0 && hypr_window_rounding>0.0) ? openBodyCoverage : 1.0));
    if(a<0.001) discard;
    color=vec4(content*a,a);
}
