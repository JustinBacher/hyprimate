layout(location=0) in vec3 position;
layout(location=1) in vec2 uv;
layout(location=2) in vec2 patchUV;
layout(location=3) in vec3 normal;
layout(location=4) in vec4 material;
out vec2 hypr_uv;
out vec2 materialUV, localUV;
out vec3 surfacePosition, surfaceNormal;
out vec4 properties;
out float openScenePass;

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
// Shared by wallpaper, retained window, and flakes: muted coal, not opaque white speckles.
vec3 charPalette(float amount, float heat) {
    vec3 coal=mix(vec3(0.12,0.061,0.031),vec3(0.019,0.017,0.015),clamp(amount,0.0,1.0));
    return coal+vec3(1.0,0.19,0.012)*heat+vec3(0.55,0.35,0.055)*heat*heat;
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
    return mix(content,carbon,amount)+vec3(0.22,0.033,0.002)*crease*glow;
}

vec3 sheet(vec2 q) {
    vec3 p=vec3(vec2(0.0)+q*hypr_size,0.0);
    if(closing==0 || threshold<=0.0 || threshold>=1.0) return p;
    float d=threshold-burnArrival(q,seed_phase,variation);
    float t=clamp(d/max(0.055,0.0001),0.0,1.0);
    vec2 radial=q-0.5;
    vec2 direction=length(radial)>0.0001 ? normalize(radial) : vec2(1.0,0.0);
    float a=atan(direction.y,direction.x);
    float roll=(1.0-t)*3.14159265*curl*(0.78+0.17*sin(a*11.0+seed_phase));
    float radius=min(hypr_size.x,hypr_size.y)*0.055/3.14159265;
    p.xy+=direction*(sin(roll)-roll)*radius;
    p.z=(1.0-cos(roll))*radius;
    return p;
}
void main() {
    vec3 p = position;
    vec3 n = normal;
    if (material.x < 0.5) {
        p = vec3(uv * hypr_size, 0.0);
        if (closing != 0 && material_curl > 0.0 && threshold > 0.0 && threshold < 1.0) {
            p = sheet(uv);
            float edge = threshold - burnArrival(uv, seed_phase, variation);
            if (abs(edge) < 0.055 * 1.05) {
                float e = 0.0002;
                n = normalize(cross(sheet(uv + vec2(e, 0.0)) - sheet(uv - vec2(e, 0.0)),
                                    sheet(uv + vec2(0.0, e)) - sheet(uv - vec2(0.0, e))));
            }
        }
    }
    vec2 canvas = hypr_size * hypr_domain.zw;
    float eye = max(canvas.x, canvas.y) * 3.0;
    vec2 pixel = hypr_size * 0.5 + (p.xy - hypr_size * 0.5) * eye / (eye - p.z);
    vec2 target = (pixel / hypr_size - hypr_domain.xy) / hypr_domain.zw;
    hypr_uv = target;
    gl_Position = vec4(target * 2.0 - 1.0, -p.z / max(canvas.x, canvas.y), 1.0);
    surfacePosition = p;
    surfaceNormal = n;
    materialUV = uv;
    localUV = patchUV;
    properties = material;
    openScenePass = 0.0;
}
