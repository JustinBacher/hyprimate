// Planet Hop wide scene: journey, camera and row layout helpers; Apache-2.0 license.
const float SCENE_PI=3.141592653589793;
const float SCENE_FOCAL=2.414213562373095;
const float SCENE_FLANK=50.0*SCENE_PI/180.0;
float scene_unit(float x){return clamp(x,0.0,1.0);}
float scene_smooth(float x){return x*x*x*(x*(x*6.0-15.0)+10.0);}
float scene_envelope(float p){return 16.0*p*p*(1.0-p)*(1.0-p);}
float scene_travel(float p,bool solar){
 float start=solar?0.2:0.1,span=solar?0.6:0.8,finish=solar?0.8:0.9;
 return p>=finish?1.0:scene_smooth(scene_unit((p-start)/span));
}
float scene_radius(){return max(planet_size,0.001);}
float scene_separation(){return max(planet_separation,0.001);}
float scene_spread(){return clamp(solar_vertical_spread,0.0,4.0);}
float scene_turn_limit(){return clamp(rotation_limit,0.0,SCENE_PI);}
float scene_aspect(){return max(hypr_size.x/hypr_size.y,0.001);}
float scene_sign(){return hypr_direction<0.0?-1.0:1.0;}
float scene_copysign(float magnitude,float value){return (floatBitsToUint(value)&0x80000000u)!=0u?-magnitude:magnitude;}
vec3 scene_normalized(vec3 v,vec3 fallback){float len=length(v);return len>1e-12?v/len:fallback;}
vec3 scene_limit(vec3 v,float maximum){float len=length(v);return len>maximum?v*(maximum/len):v;}
vec3 scene_facing(float yaw){return vec3(sin(yaw),0.0,cos(yaw));}
vec3 scene_solar_back(vec3 delta,float turn){
 if(turn==0.0||all(equal(delta,vec3(0.0))))return vec3(0.0,0.0,1.0);
 float bearing=dot(delta.xz,delta.xz)>0.0?atan(-delta.x,-delta.z):0.0;
 float slope=atan(delta.y,length(delta.xz));
 float yaw=turn*(0.58*bearing+scene_copysign(0.47,bearing));
 float pitch=turn*(scene_copysign(0.28,delta.y)-0.6*slope);
 return vec3(sin(yaw)*cos(pitch),sin(pitch),cos(yaw)*cos(pitch));
}
// Gap between neighbouring planets; the row floor applies to every layout but solar_system.
float wide_spacing(){
 float radius=scene_radius(),clearance=2.0*(radius+abs(elevation));
 return max(scene_separation()*radius,clearance+(planet_layout==3?0.0:2.0*radius));
}
// Position of a workspace in arrange_rows, before journey placement. grid = (scale, cell).
vec3 row_center(vec4 monitor,vec4 order,vec2 grid){
 float x=monitor.x+0.5*max(monitor.z,0.001),y=monitor.y+0.5*max(monitor.w,0.001);
 float offset=order.x-0.5*(order.y-1.0);
 return vec3(grid.y*(grid.x*x+offset),-grid.y*grid.x*y,0.0);
}
// Preview row position relative to the floating origin (frame texel 11), for every layout.
vec3 workspace_center(highp sampler2D inventory,highp sampler2D frame,int row){
 vec4 monitor=texelFetch(inventory,ivec2(0,row),0),order=texelFetch(inventory,ivec2(1,row),0),bits=texelFetch(inventory,ivec2(2,row),0);
 vec3 center=planet_layout==3?solar_center(monitor,bits,wide_spacing(),scene_spread()):row_center(monitor,order,texelFetch(frame,ivec2(13,0),0).xy);
 return center-texelFetch(frame,ivec2(11,0),0).xyz;
}
struct scene_journey{vec3 src;vec3 dst;float yaw;float range;float overview;float scale;float cell;};
float scene_stop_distance(float aspect){
 return scene_radius()+SCENE_FOCAL+(2.0*scene_radius()+wide_spacing())/min(1.0,aspect);
}
float scene_fit(float half_extent,float scale,float margin){return half_extent*scale+margin*sqrt(1.0+scale*scale);}
float scene_overview_distance(vec2 extent,float aspect,float margin){
 return max(scene_fit(extent.x,SCENE_FOCAL/aspect,margin),scene_fit(extent.y,SCENE_FOCAL,margin));
}
void scene_place_pair(vec3 stop,inout scene_journey j){
 j.src=stop-scene_facing(j.yaw)*j.range;
 j.dst=stop-scene_facing(-j.yaw)*j.range;
}
// The scale fits every row's monitor. The extent uses rows 2 and up only.
void scene_arrange_rows(highp sampler2D inventory,float aspect,inout scene_journey j){
 int rows=textureSize(inventory,0).y;
 float scale=0.0;
 for(int i=0;i<rows;++i){
  vec4 monitor=texelFetch(inventory,ivec2(0,i),0),order=texelFetch(inventory,ivec2(1,i),0);
  scale=max(scale,max((order.y+0.5)/max(monitor.z,0.001),1.0/max(monitor.w,0.001)));
 }
 float cell=wide_spacing();
 vec2 lo=vec2(0.0),hi=vec2(0.0);
 for(int i=2;i<rows;++i){
  vec2 c=row_center(texelFetch(inventory,ivec2(0,i),0),texelFetch(inventory,ivec2(1,i),0),vec2(scale,cell)).xy;
  lo=i==2?c:min(lo,c);
  hi=i==2?c:max(hi,c);
 }
 float margin=1.3*scene_radius()+abs(elevation);
 float overview=max(j.range,scene_overview_distance(0.5*(hi-lo),aspect,margin)+scene_radius());
 j.scale=scale;
 j.cell=cell;
 j.overview=overview;
 scene_place_pair(vec3(0.5*(lo+hi),overview),j);
}
// Rows 0 and 1 are the source and destination. Equal placement chunks mean the same workspace.
scene_journey scene_make_journey(highp sampler2D inventory){
 scene_journey j=scene_journey(vec3(0.0),vec3(0.0),0.0,0.0,0.0,0.0,0.0);
 vec4 sourceMonitor=texelFetch(inventory,ivec2(0,0),0),sourceBits=texelFetch(inventory,ivec2(2,0),0);
 vec4 destinationMonitor=texelFetch(inventory,ivec2(0,1),0),destinationBits=texelFetch(inventory,ivec2(2,1),0);
 bool same=all(equal(sourceBits,destinationBits));
 if(planet_layout==3){
  j.src=solar_center(sourceMonitor,sourceBits,wide_spacing(),scene_spread());
  j.dst=solar_center(destinationMonitor,destinationBits,wide_spacing(),scene_spread());
 }else{
  float aspect=scene_aspect();
  j.yaw=same?0.0:scene_sign()*SCENE_FLANK;
  j.range=scene_stop_distance(aspect);
  scene_arrange_rows(inventory,aspect,j);
 }
 if(same)j.dst=j.src;
 return j;
}
// Bends while the planet is close to the camera, and eases with the endpoint's age.
float scene_curvature(float dist,float age){
 float coverage=SCENE_FOCAL/max(0.001,dist-scene_radius());
 return max(scene_smooth(scene_unit((1.0-coverage)/0.18)),scene_smooth(scene_unit(age/0.15)));
}
struct scene_frame{mat4 vp;mat4 ivp;vec4 source;vec4 destination;vec4 camera;vec4 origin;vec4 yaws;vec4 grid;};
// Every position below is relative to the floating origin (centre of travel).
scene_frame scene_evaluate(highp sampler2D inventory){
 scene_journey j=scene_make_journey(inventory);
 float aspect=scene_aspect(),radius=scene_radius(),position=scene_unit(hypr_progress),cell=wide_spacing();
 bool solar=planet_layout==3,arriving=position>=0.5;
 float travel=scene_travel(position,solar),envelope=scene_envelope(position);
 vec3 delta=j.dst-j.src;
 vec3 origin=j.src*(1.0-travel)+j.dst*travel;
 vec3 srcRel=-delta*travel,dstRel=delta*(1.0-travel);
 float reveal=scene_smooth(scene_unit((position-0.09)/0.23));
 float approach=scene_smooth(scene_unit((1.0-position-0.09)/0.23));
 float lift=reveal*approach,pullback=0.0,focal=SCENE_FOCAL,turn=0.0,rng=0.0;
 vec3 camera,target;
 if(solar){
  turn=scene_smooth(scene_unit((min(position,1.0-position)-0.15)/0.35));
  pullback=lift*(radius+2.0*cell);
  // Solar keeps the reference's absolute target and camera; only the flights are origin-relative.
  target=scene_limit(delta,3.0*cell)*(0.25*turn);
  camera=target+scene_solar_back(delta,turn)*(radius+SCENE_FOCAL+pullback);
  focal=mix(SCENE_FOCAL,2.0*min(1.0,sqrt(aspect)),turn);
 }else{
  float pan=scene_unit((position-0.32)/0.36),gaze=pan*pan*(3.0-2.0*pan);
  pullback=lift*(j.range-radius-SCENE_FOCAL);
  rng=radius+SCENE_FOCAL+pullback;
  camera=(arriving?dstRel:srcRel)+scene_facing(arriving?-j.yaw:j.yaw)*rng;
  target=camera-scene_facing(mix(j.yaw,-j.yaw,gaze))*rng;
 }
 vec3 back=scene_normalized(camera-target,vec3(0.0,0.0,1.0));
 // The attached planet sits exactly rng from the camera, so use rng instead of subtracting.
 float srcDist=length(camera-srcRel),dstDist=length(camera-dstRel);
 if(!solar){
  if(arriving)dstDist=rng;else srcDist=rng;
 }
 float srcCurv=scene_curvature(srcDist,position),dstCurv=scene_curvature(dstDist,1.0-position);
 float angle=rotation_enabled?scene_turn_limit()*envelope*scene_sign():0.0;
 float srcYaw=j.yaw+angle*srcCurv,dstYaw=-j.yaw-angle*dstCurv;
 float ratio=focal/aspect,inv=aspect/focal;
 float znear=0.01+pullback*0.01;
 float zfar=max(100.0,max(4.0*(radius+pullback+SCENE_FOCAL),2.0*j.overview));
 float depthA=-(zfar+znear)/(zfar-znear),depthB=-2.0*zfar*znear/(zfar-znear);
 vec3 right=scene_normalized(cross(vec3(0.0,1.0,0.0),back),vec3(0.0,0.0,1.0));
 vec3 vertical=cross(back,right);
 vec3 shift=-vec3(dot(right,camera),dot(vertical,camera),dot(back,camera));
 scene_frame f;
 f.vp=mat4(
  vec4(ratio*right.x,focal*vertical.x,depthA*back.x,-back.x),
  vec4(ratio*right.y,focal*vertical.y,depthA*back.y,-back.y),
  vec4(ratio*right.z,focal*vertical.z,depthA*back.z,-back.z),
  vec4(ratio*shift.x,focal*shift.y,depthA*shift.z+depthB,-shift.z));
 f.ivp=mat4(
  vec4(inv*right,0.0),
  vec4(vertical/focal,0.0),
  vec4(camera/depthB,1.0/depthB),
  vec4(-back+camera*(depthA/depthB),depthA/depthB));
 f.source=vec4(-delta*travel,srcCurv);
 f.destination=vec4(delta*(1.0-travel),dstCurv);
 f.camera=vec4(camera,envelope);
 f.origin=vec4(origin,travel);
 f.yaws=vec4(srcYaw,dstYaw,j.yaw,0.0);
 f.grid=vec4(j.scale,j.cell,0.0,0.0);
 return f;
}
