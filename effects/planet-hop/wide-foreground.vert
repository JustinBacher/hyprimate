// Scene-stack foreground and independently anchored window charts; Apache-2.0 license.
uniform highp sampler2D frame;
out vec2 hypr_uv;
out vec2 vUV;
flat out float vHemisphere;
void main() {
 int kind=int(hypr_item_state.w+0.5), side=int(hypr_item_state.x+0.5);
 if(kind==2) {
  vec2 uv=vec2(float(gl_VertexID%65),float(gl_VertexID/65))/64.0;
  vec4 rect=hypr_item_image_rect;
  vUV=rect.xy+uv*rect.zw;
  vec4 endpoint=planet_endpoint(frame,side);
  float aspect=scene_aspect(),radius=scene_radius(),curve=endpoint.w,angle=planet_yaw(frame,side);
  vec2 uvc=hypr_item_rect.xy+0.5*hypr_item_rect.zw;
  vec2 dx=vec2(.001,0.0);
  PlanetSurface anchor=planet_surface(clamp(uvc,0.0,1.0),aspect,radius,curve,1.0,angle);
  PlanetSurface east=planet_surface(clamp(uvc+dx,0.0,1.0),aspect,radius,curve,1.0,angle);
  PlanetSurface west=planet_surface(clamp(uvc-dx,0.0,1.0),aspect,radius,curve,1.0,angle);
  vec3 span=east.position-west.position;
  float spanLength=length(span);
  if(spanLength<=1e-6) {
   gl_Position=vec4(2.0,2.0,2.0,1.0);hypr_uv=uv;vHemisphere=1.0;
  } else {
   vec3 right=span/spanLength;
   vec3 up=cross(anchor.normal,right);
   float lift=(depth_enabled?abs(depth_strength)*.5:0.0)+max(0.0,elevation);
   vec3 world=endpoint.xyz+anchor.position+anchor.normal*lift*endpoint.w;
   mat4 item=mat4(vec4(right*(2.0*aspect*hypr_item_rect.z),0.0),vec4(up*(2.0*hypr_item_rect.w),0.0),vec4(0.0,0.0,1.0,0.0),vec4(world,1.0));
   vec4 clip=planet_projection(frame)*item*vec4(uv.x-0.5,0.5-uv.y,0.0,1.0);
   clip.y=-clip.y;gl_Position=clip;hypr_uv=uv;vHemisphere=1.0;
  }
 } else {
  int layer=kind==3?2:kind;
  vec4 endpoint=planet_endpoint(frame,side);
  PlanetVertex v=planet_geometry(frame,gl_VertexID,layer,endpoint,scene_aspect(),scene_radius(),planet_yaw(frame,side));
  gl_Position=v.clip;hypr_uv=v.uv;vUV=v.uv;vHemisphere=v.hemisphere;
 }
}
