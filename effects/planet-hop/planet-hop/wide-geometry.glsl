// Shared native-density chart, projection and relief; Apache-2.0 license.
// Hash without Sine by David Hoskins, Copyright (c) 2014; MIT. See THIRD_PARTY_NOTICES.md.
struct PlanetVertex {
    vec4 clip;
    vec2 uv;
    vec3 world;
    vec3 normal;
    float hemisphere;
    float envelope;
};
struct PlanetSurface { vec3 position; vec3 normal; vec3 localNormal; };
vec4 planet_frame(highp sampler2D frame,int n){return texelFetch(frame,ivec2(n,0),0);}
mat4 planet_projection(highp sampler2D frame){return mat4(planet_frame(frame,0),planet_frame(frame,1),planet_frame(frame,2),planet_frame(frame,3));}
vec4 planet_endpoint(highp sampler2D frame,int side){return planet_frame(frame,8+side);}
float planet_yaw(highp sampler2D frame,int side){return planet_frame(frame,12)[side];}
uniform highp sampler2D depth_image;
float planet_hash31(vec3 p){p=fract(p*0.1031);p+=dot(p,p.yzx+33.33);return fract((p.x+p.y)*p.z);}
float planet_noise3(vec3 p){
 vec3 i=floor(p),f=fract(p);f=f*f*(3.0-2.0*f);
 return mix(mix(mix(planet_hash31(i),planet_hash31(i+vec3(1,0,0)),f.x),mix(planet_hash31(i+vec3(0,1,0)),planet_hash31(i+vec3(1,1,0)),f.x),f.y),mix(mix(planet_hash31(i+vec3(0,0,1)),planet_hash31(i+vec3(1,0,1)),f.x),mix(planet_hash31(i+vec3(0,1,1)),planet_hash31(i+vec3(1,1,1)),f.x),f.y),f.z);
}
// The projection's W row contains the camera's forward direction. When the
// eye turns away from -Z, show the night side instead of a black backing.
// The head-on monitor and all views keep their original rim.
vec3 planet_back(highp sampler2D frame,vec3 surface){
 float turn=smoothstep(-0.85,-0.2,planet_frame(frame,2).w);
 return mix(vec3(0.008,0.012,0.023),mix(surface,vec3(0.10,0.16,0.27),0.35),turn);
}
PlanetSurface planet_surface(vec2 uv,float a,float radius,float curve,float hemi,float angle){
 vec2 n=vec2(2.0*uv.x-1.0,1.0-2.0*uv.y),density=planet_coverage*vec2(min(1.0,a),min(1.0,1.0/a));
 vec2 q=n*(density+(1.0-density)*n*n),root=sqrt(max(vec2(0.0),1.0-0.5*q.yx*q.yx));
 float z=sqrt(max(0.0,(1.0-q.x*q.x)*(1.0-q.y*q.y)));
 vec3 sph=vec3(q*root,hemi*z),desktop=vec3(a*n.x,n.y,radius);
 vec3 pos=vec3(mix(desktop.xy,radius*sph.xy,curve),radius*(1.0-curve+curve*hemi*z));
 float co=cos(angle),si=sin(angle);
 pos=vec3(co*pos.x+si*pos.z,pos.y,-si*pos.x+co*pos.z);
 vec3 localNormal=normalize(sph);vec2 derivative=density+3.0*(1.0-density)*n*n;
 float xx=(1.0-curve)*a+curve*radius*derivative.x*root.x;
 float xy=-curve*radius*q.x*q.y*derivative.y/(2.0*max(root.x,0.000001));
 float yx=-curve*radius*q.y*q.x*derivative.x/(2.0*max(root.y,0.000001));
 float yy=(1.0-curve)+curve*radius*derivative.y*root.y;
 float zx=-hemi*curve*radius*q.x*(1.0-q.y*q.y)*derivative.x;
 float zy=-hemi*curve*radius*q.y*(1.0-q.x*q.x)*derivative.y;
 vec3 crossed=hemi*vec3(yx*zy-zx*yy,zx*xy-xx*zy,(xx*yy-yx*xy)*z);
 vec3 surfaceNormal=curve==0.0?vec3(0.0,0.0,hemi):(length(crossed)>0.000001?normalize(crossed):localNormal);
 vec3 normal=normalize(vec3(co*surfaceNormal.x+si*surfaceNormal.z,surfaceNormal.y,-si*surfaceNormal.x+co*surfaceNormal.z));
 return PlanetSurface(pos,normal,localNormal);
}
PlanetVertex planet_geometry(highp sampler2D frame,int vertexID,int layer,vec4 placement,float a,float radius,float angle){
 PlanetVertex result;
 const int side=65,vertexCount=side*side;
 int hemisphere=vertexID/vertexCount,localID=vertexID-hemisphere*vertexCount;
 int x=localID%side,y=localID/side;
 vec2 uv=vec2(float(x),float(y))/64.0;
 vec2 guv=uv;
 if(sampling_quality==0)guv=floor(uv*24.0+0.5)/24.0;
 else if(sampling_quality==1)guv=floor(uv*40.0+0.5)/40.0;
 float bend=placement.w,hemi=hemisphere==0?1.0:-1.0;
 PlanetSurface surface=planet_surface(guv,a,radius,bend,hemi,angle);
 float relief=0.0;
 if(bend>0.0){
  float chart=min(1.0,3.0*sqrt(bend));vec2 edge=min(guv,1.0-guv);
  vec2 boundary=smoothstep(vec2(0.0),vec2(max(0.000001,0.16*chart)),edge);
  float radial=1.0-smoothstep(mix(1.5,0.62,chart),mix(1.75,1.05,chart),length((guv-0.5)*2.0));
  float horizon=mix(-1.05,0.0,chart);
  float mask=boundary.x*boundary.y*radial*smoothstep(horizon,horizon+0.06,surface.localNormal.z);
  if(depth_enabled&&mask>0.0){
   float field=depth_png?textureLod(depth_image,clamp(guv,0.0,1.0),0.0).r:planet_noise3(surface.localNormal*5.0+vec3(19,7,3));
   if(!depth_png&&sampling_quality>0)field=field*0.72+planet_noise3(surface.localNormal*13.0)*0.28;
   if(!depth_png&&sampling_quality>1)field=field*0.88+planet_noise3(surface.localNormal*29.0)*0.12;
   relief=(field-0.5)*depth_strength*mask;
  }
 }
 float layerElevation=layer<0?0.0:layer==0?0.003:layer==1?0.006:elevation+0.01;
 vec3 pos=surface.position+surface.normal*(layerElevation+relief)*bend;
 vec3 world=placement.xyz+pos;
 vec4 clip=planet_projection(frame)*vec4(world,1.0);
 if(layer<0)clip.z+=clip.w*(8.0/16777216.0)*(1.0-bend);
 clip.y=-clip.y;
 result.clip=clip;result.uv=guv;result.world=world;result.normal=surface.normal;result.hemisphere=hemi;result.envelope=bend;
 return result;
}
bool planet_preview_visible(highp sampler2D frame,vec3 center,float radius){
 vec4 from=planet_frame(frame,8),to=planet_frame(frame,9);
 float travel=planet_frame(frame,11).w;
 vec3 native;
 if(from.w<1.0||travel==0.0)native=from.xyz;
 else if(to.w<1.0||travel==1.0)native=to.xyz;
 else return true;
 mat4 projection=planet_projection(frame);
 vec4 clip=projection*vec4(center,1.0);
 if(clip.w-radius>=(projection*vec4(native,1.0)).w)return true;
 vec2 extent=radius*vec2(length(vec3(projection[0].x,projection[1].x,projection[2].x)),length(vec3(projection[0].y,projection[1].y,projection[2].y)));
 return any(greaterThan(abs(clip.xy),vec2(clip.w+radius)+extent));
}
