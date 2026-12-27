in vec2 localUV;
in float damage;
in float secondary;
flat in vec4 values;
flat in vec4 movementValues;
flat in vec4 misc;
layout(location=0) out vec4 color;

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
// Recolor only emitted light. Red carries intensity in the orange palette;
// excess green at hot cores lifts the other channels toward the peak.
vec3 fireLight(vec3 warm) {
    float peak=max(fire_color.r,max(fire_color.g,fire_color.b));
    float highlight=max(0.0,warm.g-0.28*warm.r);
    vec3 tinted=fire_color.rgb*warm.r+(vec3(peak)-fire_color.rgb)*highlight;
    return mix(warm,tinted,fire_color.a);
}
// Retained close scorch.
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

vec3 movementGrain(vec2 point) {
    vec2 cell=floor(point), f=fract(point);
    vec2 t=f*f*(3.0-2.0*f);
    float a=burnHash(cell), b=burnHash(cell+vec2(1.0,0.0));
    float c=burnHash(cell+vec2(0.0,1.0)), d=burnHash(cell+vec2(1.0));
    vec2 slope=mix(vec2(b-a,c-a),vec2(d-c,d-b),t.yx)*6.0*f*(1.0-f);
    return vec3(mix(mix(a,b,t.x),mix(c,d,t.x),t.y),slope);
}
// Keep the print, heat and erosion in output logical coordinates. The same
// tear travels through all three finishes; only the exposed material changes.
vec4 movementSurface(vec2 paper, float state, float heat) {
    const mat2 TURN=mat2(0.8,-0.6,0.6,0.8);
    vec3 stock=movementGrain(paper*0.014+vec2(9.3,18.7));
    vec3 broad=movementGrain(paper*0.037);
    vec2 angled=TURN*paper;
    vec3 rag=movementGrain(angled*0.126+vec2(18.6,7.1));
    float grain=0.39*stock.x+0.40*broad.x+0.21*rag.x;
    float fiber=burnGrain(angled*vec2(0.31,0.067)+vec2(13.5,26.8));
    float hot=smoothstep(0.09,0.61,heat);
    float contact=smoothstep(0.53,0.96,heat);
    float cooling=smoothstep(0.008,0.16,heat);
    float bite=state-0.32-1.09*grain-0.30*(1.0-cooling);
    float stain=smoothstep(-0.40,-0.06,bite)*smoothstep(0.0,0.35,state);
    if(stain<=0.0 && contact<=0.0) return vec4(0.0);

    // Convert the distance to the erosion contour into logical pixels. The
    // signed slope lights the raised side and shadows the exposed paper.
    vec2 slope=-1.09*(0.39*0.014*stock.yz+0.40*0.037*broad.yz+0.21*0.126*(rag.yz*TURN));
    float scale=inversesqrt(max(dot(slope,slope),0.0004));
    float rim=bite*scale+1.9*(fiber-0.5);
    float facing=dot(slope*scale,vec2(-0.66,-0.75));
    float distance=abs(rim);
    float lip=1.0-smoothstep(0.4,3.9,distance);
    float curl=smoothstep(-7.0,-3.0,rim)*(1.0-smoothstep(-3.0,0.0,rim));
    float shadow=smoothstep(-0.5,0.5,rim)*(1.0-smoothstep(0.5,6.0,rim));
    float interior=smoothstep(-0.8,1.0,rim);
    vec4 source=hypr_sample_wallpaper_original(hypr_uv);
    vec3 ink=source.a>0.001 ? source.rgb/source.a : vec3(0.0);
    vec3 charred=vec3(0.095,0.033,0.014)*(0.55+fiber);
    vec3 surface;
    vec3 light=vec3(0.0);
    float opening=0.0;
    float opacity;
    if(finish==1) {
        // Scorch: leave the landscape continuous even inside the tear.
        surface=ink*vec3(0.93,0.85,0.77)+vec3(0.025,0.009,0.003);
        opacity=mix(0.10,0.68,source.a);
    } else {
        vec3 toasted=ink*vec3(0.62,0.37,0.19)+vec3(0.085,0.024,0.006);
        vec3 coal=ink*vec3(0.20,0.077,0.04)+charred*(0.60+0.55*rag.x);
        surface=mix(toasted,coal,interior);
        opacity=mix(mix(0.20,0.77,source.a),1.0,interior);
        if(finish==0) {
            // Ember: fine, branching fissures, anchored in the char. The
            // fissures smolder longer than the bright edge that started them.
            vec2 veins=vec2(broad.x+0.26*(rag.x-0.5),rag.x+0.29*(fiber-0.5));
            vec2 cracks=1.0-smoothstep(vec2(0.0),vec2(0.040,0.071),abs(veins-0.5));
            float ember=interior*cooling*max(cracks.x,cracks.y*0.48)*
                smoothstep(0.24,0.68,stock.x+0.44*fiber);
            light+=vec3(1.14,0.20,0.012)*ember;
        } else {
            // Erradicate: the hole opens behind the ignition line and narrows
            // as it cools. Only its perimeter emits light, never its interior.
            float erode=smoothstep(0.018,0.22,heat)*(1.0-smoothstep(0.50,0.85,heat));
            float cut=min(rim,19.0)-2.6+0.8*(fiber-0.5)-18.0*(1.0-erode);
            opening=smoothstep(-0.55,0.55,cut);
            light+=vec3(1.33,0.35,0.044)*exp(-abs(cut+0.5)*1.6)*cooling*(0.38+fiber);
        }
    }
    surface*=1.0-0.63*shadow;
    surface=mix(surface,charred,lip*0.92);
    surface+=vec3(0.34,0.22,0.12)*curl*max(facing,0.0);
    float spark=hot*(0.22+1.05*rag.x+0.56*fiber);
    float core=exp(-distance*1.15)*spark;
    light+=vec3(2.0,0.56,0.04)*core+vec3(0.0,0.50,0.40)*core*core+
        vec3(0.65,0.12,0.008)*exp(-distance*0.26)*spark;
    light+=vec3(1.68,0.40,0.031)*contact*(0.18+rag.x+0.32*fiber);
    float strength=stain*mix(opacity,1.0,lip)*(0.065+0.935*cooling);
    float alpha=max(strength,contact*0.9);
    vec3 rgb=min(surface+fireLight(light),vec3(1.0));
    return mix(vec4(rgb*alpha,alpha),vec4(0.0,0.0,0.0,1.0),opening);
}

vec4 paperFlake(vec2 q) {
    float age=1.0-values.x;
    float seed=values.w;
    float lift=smoothstep(0.0,0.15,fract(misc.x));
    float fold=movementValues.z;
    float c=cos(values.y), s=sin(values.y);
    vec2 p=mat2(c,-s,s,c)*q/(1.0-0.42*age*age);
    // Project a curled strip back onto its unfolded print. The sign of the
    // fold selects the inked face or the unprinted, fibrous reverse.
    float turn=mix(1.0,fold,lift);
    float bend=lift*(0.53*p.x+0.28*(seed-0.5));
    float normal=clamp(turn+bend,-1.0,1.0);
    p.y-=lift*(0.26*p.x*p.x-0.07)*(2.0*seed-1.0);
    p.y/=0.14+0.86*abs(normal);
    float fiber=burnGrain(p*vec2(11.0,23.0)+seed*59.0);
    float width=0.26+0.23*seed;
    float edge=min(0.84-abs(p.x+0.27*p.y),width-abs(p.y+0.10*p.x)-0.24*abs(p.x));
    edge+=0.15*(fiber-0.5)-0.31*age*age;
    float aa=0.65/movementValues.w;
    float coverage=smoothstep(-aa,aa,edge);
    float fade=smoothstep(0.0,0.07,age)*smoothstep(0.0,0.24,values.x);
    float shadow=0.35*(1.0-lift*0.72)*smoothstep(-0.34,0.0,edge)*(1.0-coverage);
    if(coverage<=0.0) return vec4(0.0,0.0,0.0,shadow*fade);
    float bc=cos(misc.y), bs=sin(misc.y);
    vec2 uv=movementValues.xy+mat2(bc,bs,-bs,bc)*p*movementValues.w/visual_logical_screen.zw;
    vec4 source=hypr_sample_wallpaper_original(uv);
    vec3 pulp=vec3(0.73,0.63,0.50)*(0.86+0.23*fiber);
    vec3 print=source.a>0.001 ? source.rgb/source.a : pulp;
    vec3 sheet=mix(pulp,print,smoothstep(-0.18,0.18,normal));
    float seam=edge-0.04-values.z*age*0.32;
    float light=0.72+0.32*normal+0.52*bend+0.37*p.y;
    vec3 rgb=mix(vec3(0.09,0.052,0.032),sheet,smoothstep(-0.04,0.11,seam))*light;
    rgb+=fireLight(vec3(1.45,0.46,0.06))*exp(-abs(seam)*27.0)*values.x*(0.42+fiber);
    return vec4(min(rgb,vec3(1.0))*coverage,coverage+shadow)*fade;
}
void main() {
    if(hypr_blur_mask) discard;
    vec2 paper=visual_logical_screen.xy+hypr_uv*visual_logical_screen.zw;
    if(misc.x>=1.5) {
        vec2 q=(paper-misc.zw)/movementValues.w;
        if(misc.x<2.5) {
            color=paperFlake(q); return;
        }
        bool smoke=misc.x<3.5;
        float coverage=1.0-smoothstep(0.15,1.0,length(q));
        vec3 rgb=smoke?vec3(0.16,0.14,0.12):fireLight(vec3(1.0,0.29+0.44*values.x,0.095));
        float alpha=values.x*(smoke?0.11:0.95)*coverage;
        color=vec4(rgb*alpha,alpha); return;
    }
    if(misc.x<0.5) {
        // values carry the warped heat at the cell corners, movement the warped severity, and
        // misc.z the coarse field's presence, as native's ground shader samples them per pixel.
        if(misc.z<=0.0) discard;
        float grain=burnFbm(paper*0.019);
        float scorch=smoothstep(0.10+0.19*(1.0-grain),0.90,secondary);
        if(scorch<=0.001) discard;
        float heat=damage*(0.25+1.25*grain);
        vec4 source=hypr_sample_wallpaper_original(hypr_uv);
        vec3 clean=source.a>0.0001 ? source.rgb/source.a : vec3(0.42);
        vec3 desaturated=mix(clean,vec3(dot(clean,vec3(0.2126,0.7152,0.0722))),scorch*0.85);
        vec3 scorched=burnChar(desaturated,(1.0-scorch)*0.055*2.6,0.055,paper/800.0,heat);
        color=vec4(scorched*scorch,scorch); return;
    }
    // The instance carries a 4x4 mask of the swept paper, independent of
    // the interpolated damage and heat shared with neighboring cells.
    vec2 tile=min(floor(localUV*4.0),vec2(3.0));
    float bit=tile.x+4.0*tile.y;
    if(mod(floor(misc.y*exp2(-bit)),2.0)<0.5) discard;
    color=movementSurface(paper,damage,secondary);
}
