// Recover premultiplied scene contributions against their own capture backdrop; Apache-2.0 license.
layout(location=0) out vec4 color;
in vec2 vUV;
flat in float vHemisphere;
void main(){
 if(vHemisphere<0.0)discard;
 int kind=int(hypr_item_state.w+0.5), side=int(hypr_item_state.x+0.5);
 float amount=hypr_item_state.y;
 float opacity=hypr_item_state.z;
 if((kind==1&&window_fade)||((kind==0||kind==3)&&!overlay_world)) {
  float d=side==0?hypr_progress:1.0-hypr_progress;
  float f=clamp(d/clamp(fade,.02,1.),0.0,1.0);
  opacity*=1.0-f*f*(3.0-2.0*f);
 }
 vec4 c;
 if(amount<=0.0)c=peel(texture(oldImage,vUV),texture(oldBackdrop,vUV));
 else {
  c=peel(texture(image,vUV),texture(backdrop,vUV));
  if(amount<1.0)c=mix(peel(texture(oldImage,vUV),texture(oldBackdrop,vUV)),c,amount);
 }
 color=c*opacity;
}
