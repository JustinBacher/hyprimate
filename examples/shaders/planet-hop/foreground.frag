// Premultiplied Planet Hop scene-stack recovery adapted from Hyprimate native source; Apache-2.0 license.
layout(location=0) out vec4 color;
in vec2 vUV;
in vec3 vNormal;
in vec3 vWorld;
flat in float vHemisphere;
flat in int vLayer;
flat in int vSide;
vec4 peel(vec4 c,vec4 b){return vec4(max(c.rgb-b.rgb*(1.0-c.a),vec3(0.0)),c.a);}
vec4 recover(highp sampler2D image,highp sampler2D backdrop,highp sampler2D oldImage,highp sampler2D oldBackdrop,vec2 uv,float mixValue){
 if(mixValue<=0.0)return peel(textureLod(oldImage,uv,0.0),textureLod(oldBackdrop,uv,0.0));
 vec4 now=peel(textureLod(image,uv,0.0),textureLod(backdrop,uv,0.0));
 if(mixValue>=1.0)return now;
 vec4 old=peel(textureLod(oldImage,uv,0.0),textureLod(oldBackdrop,uv,0.0));
 return mix(old,now,clamp(mixValue,0.0,1.0));
}
void main(){
 if(vLayer<0||vHemisphere<0.0)discard;
 float p=clamp(hypr_progress,0.0,1.0),width=0.2;
 float distance=vSide==0?p:1.0-p;
 float amount=clamp(distance/width,0.0,1.0);
 float fade=1.0-amount*amount*(3.0-2.0*amount);
 float live=vSide==0?hypr_workspace_live_mix.x:hypr_workspace_live_mix.y;
 vec4 c;
 if(vSide==0){
  if(vLayer==0)c=recover(sb,sw,spb,spw,vUV,live);
  else if(vLayer==1)c=recover(sc,sb,spc,spb,vUV,live);
  else c=recover(st,sc,spt,spc,vUV,live);
 }else{
  if(vLayer==0)c=recover(db,dw,dpb,dpw,vUV,live);
  else if(vLayer==1)c=recover(dc,db,dpc,dpb,vUV,live);
  else c=recover(dt,dc,dpt,dpc,vUV,live);
 }
 // World overlays and surface windows keep full opacity; their fade variants
 // use the same geometry and ordered bottom/windows/top compositing.
 float opacity=vLayer==1?(window_fade?fade:1.0):(overlay_world?1.0:fade);
 color=c*opacity;
}
