in vec2 localUV;
in float damage;
in float movementDamage;
flat in vec4 values;
flat in vec4 movementValues;
flat in vec4 misc;
layout(location=0) out vec4 color;

float burnArrival(vec2 uv, float seedPhase, float variation) {
    vec2 p=2.0*uv-1.0;
    float r=max(abs(p.x),abs(p.y));
    float angle=dot(p,p)>0.0 ? atan(p.y,p.x) : 0.0;
    float a=angle+0.19*sin(3.0*angle+seedPhase+1.3*r);
    float grain=0.5+0.19*sin(3.0*a+seedPhase)+0.14*sin(7.0*a-seedPhase)+
        0.10*sin(17.0*a+2.0*seedPhase+4.0*r)+0.05*sin(41.0*a+seedPhase+6.0*r)+
        0.02*sin(89.0*a-seedPhase);
    float v=clamp(variation,0.0,1.0);
    float radius=mix(r,length(p)*0.70710678,0.82*v);
    float site=0.5+0.5*cos(5.0*angle+seedPhase+0.7*sin(3.0*angle-seedPhase));
    float site2=site*site,site4=site2*site2;
    return mix(radius*(1.0-0.43*v*grain),r,smoothstep(0.65,1.0,r)*site4*site4);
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


vec3 burnPrintedChar(vec3 content, float depth, float ash) {
    float ink=dot(content,vec3(0.2126,0.7152,0.0722));
    vec3 print=mix(vec3(ink),content,0.36);
    vec3 toasted=content*vec3(0.91,0.63,0.40)+vec3(0.079,0.037,0.009);
    vec3 carbon=vec3(0.032,0.020,0.015)+print*vec3(0.42,0.36,0.32);
    vec3 pale=vec3(0.22,0.208,0.18)+0.36*print;
    return mix(mix(content,toasted,smoothstep(0.0,0.43,depth)),
               mix(carbon,pale,ash),smoothstep(0.30,0.96,depth));
}
vec3 movementGrain(vec2 point) {
    vec2 cell=floor(point), f=fract(point);
    vec2 t=f*f*(3.0-2.0*f);
    float a=burnHash(cell), b=burnHash(cell+vec2(1.0,0.0));
    float c=burnHash(cell+vec2(0.0,1.0)), d=burnHash(cell+vec2(1.0));
    vec2 slope=mix(vec2(b-a,c-a),vec2(d-c,d-b),t.yx)*6.0*f*(1.0-f);
    return vec3(mix(mix(a,b,t.x),mix(c,d,t.x),t.y),slope);
}
// The wallpaper print under the effect, as native's ground shader reads it. Without a
// lease the print is a neutral grey.
vec3 wallpaperPrint() {
    if(hypr_wallpaper_original_available) {
        vec4 wallpaper=hypr_sample_wallpaper_original(hypr_uv);
        if(wallpaper.a>0.0001) return wallpaper.rgb/wallpaper.a;
    }
    return vec3(0.42);
}
vec4 movementSurface(vec2 paper, float state, float heat, vec3 source) {
    const mat2 TURN=mat2(0.8,-0.6,0.6,0.8);
    vec3 stock=movementGrain(paper*0.0105+vec2(9.3,18.7));
    vec3 broad=movementGrain(paper*0.032);
    vec2 angled=TURN*paper;
    vec3 rag=movementGrain(angled*0.131+vec2(18.6,7.1));
    float mottle=0.45*stock.x+0.37*broad.x+0.18*rag.x;
    float singe=state-(0.02+0.14*mottle);
    float opacity=smoothstep(0.0,0.29,singe);
    if(opacity<=0.0) return vec4(0.0);
    float bite=state-(0.583+0.76*mottle);
    vec2 slope=-0.76*(0.45*0.0105*stock.yz+0.37*0.032*broad.yz+0.18*0.131*(rag.yz*TURN));
    float rim=bite/max(length(slope),0.012);
    vec2 intoHole=slope*inversesqrt(max(dot(slope,slope),0.000025));
    float facing=dot(intoHole,vec2(-0.66,-0.75));
    float hole=smoothstep(-0.55,0.7,rim);
    float curl=smoothstep(-8.0,-3.2,rim)*(1.0-smoothstep(-2.3,-0.3,rim));
    float edge=1.0-smoothstep(0.1,1.6,abs(rim+0.45));
    float fiber=burnGrain(angled*vec2(0.31,0.067)+vec2(13.5,26.8));
    float depth=smoothstep(0.06,0.85,state-0.42*stock.x-0.18*broad.x+0.15*(0.5-rag.x));
    depth=max(depth,0.41*smoothstep(0.0,0.24,singe));
    float ash=smoothstep(0.58,0.84,broad.x)*smoothstep(0.36,0.73,fiber)*depth;
    float seam=abs(fiber-0.48), branch=abs(rag.x-0.49)+0.3*seam;
    float fracture=(1.0-smoothstep(0.012,0.063,min(seam,branch)))*smoothstep(0.28,0.66,broad.x);
    vec3 print=burnPrintedChar(source,depth,ash);
    print*=1.0+curl*(0.12+0.29*facing)-0.23*edge-fracture*0.46*depth;
    print+=vec3(0.105,0.073,0.046)*curl*max(facing,0.0);
    print+=vec3(0.21,0.20,0.17)*edge*smoothstep(0.42,0.72,fiber);
    vec3 backing=vec3(0.164,0.153,0.140)+0.027*stock.x+0.014*(fiber-0.5);
    float shadow=(1.0-smoothstep(0.0,3.2+1.8*facing,rim))*(0.42+0.13*facing);
    backing*=1.0-shadow;
    float outerEdge=1.0-smoothstep(0.015,0.055,abs(singe-0.12));
    float glow=smoothstep(0.63,0.85,fiber)*smoothstep(0.20,0.85,heat);
    vec3 surface=mix(print,backing,hole)+vec3(0.53,0.15,0.025)*glow*max(edge,0.22*outerEdge);
    // No source capture: let the existing print show through paper; keep cut backing opaque.
    float alpha=opacity*mix(0.8,1.0,hole);
    return vec4(surface*alpha,alpha);
}
void main() {
    if(hypr_blur_mask) discard;
    vec2 paper=visual_logical_screen.xy+hypr_uv*visual_logical_screen.zw;
    if(misc.x>=1.5) {
        vec2 q=localUV*2.0-1.0;
        float coverage; vec3 rgb; float alpha;
        if(misc.x<2.5) {
            float c=cos(values.y), s=sin(values.y); q=mat2(c,-s,s,c)*q;
            coverage=1.0-smoothstep(0.65,1.0,max(abs(q.x),abs(q.y)*(1.0+0.4*values.w)));
            rgb=mix(vec3(0.20,0.14,0.09),vec3(0.035,0.025,0.019),clamp(values.z,0.0,1.0));
            alpha=values.x*0.65*coverage;
        } else {
            coverage=1.0-smoothstep(0.2,1.0,length(q));
            bool smoke=misc.x<3.5;
            rgb=smoke?vec3(0.16,0.14,0.12):vec3(0.75,0.29,0.065);
            alpha=values.x*(smoke?0.18:0.65)*coverage;
        }
        color=vec4(rgb*alpha,alpha); return;
    }
    if(misc.x<0.5) {
        // values carry the warped heat at the cell corners, movement the warped severity, and
        // misc.z the coarse field's presence, as native's ground shader samples them per pixel.
        if(misc.z<=0.0) discard;
        float grain=burnFbm(paper*0.019);
        float scorch=smoothstep(0.10+0.19*(1.0-grain),0.90,movementDamage);
        if(scorch<=0.001) discard;
        float heat=damage*(0.25+1.25*grain);
        vec3 clean=wallpaperPrint();
        vec3 desaturated=mix(clean,vec3(dot(clean,vec3(0.2126,0.7152,0.0722))),scorch*0.85);
        vec3 scorched=burnChar(desaturated,(1.0-scorch)*0.055*2.6,0.055,paper/800.0,heat);
        color=vec4(scorched*scorch,scorch); return;
    }
    float move=damage;
    vec4 movementLayer=vec4(0.0);
    if(move>0.02) {
        movementLayer=movementSurface(paper,move,misc.z,wallpaperPrint());
    }
    color=movementLayer;
}
