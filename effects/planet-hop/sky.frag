// World-space Planet Hop star field adapted from Hyprimate native source; Apache-2.0 license.
layout(location=0) out vec4 color;
float hash31(vec3 p){p=fract(p*0.1031);p+=dot(p,p.yzx+33.33);return fract((p.x+p.y)*p.z);}
vec3 stars(vec3 direction,vec3 offset,float scale,float seed,float density){
 vec3 n=direction,a=abs(n);vec2 uv,shift;float face;
 if(a.x>=a.y&&a.x>=a.z){uv=n.yz/a.x;shift=offset.yz;face=n.x>0.0?1.0:2.0;}
 else if(a.y>=a.z){uv=n.xz/a.y;shift=offset.xz;face=n.y>0.0?3.0:4.0;}
 else{uv=n.xy/a.z;shift=offset.xy;face=n.z>0.0?5.0:6.0;}
 vec2 p=uv*scale+shift;float width=max(length(fwidth(p)),0.03);
 vec2 cell=mod(floor(p),1024.0);float h=hash31(vec3(cell,seed+face*17.0));
 if(h<1.0-density*0.035){return vec3(0.0);}
 vec2 center=vec2(hash31(vec3(cell,seed+31.0)),hash31(vec3(cell,seed+73.0)));
 float radius=mix(0.045,0.13,h),d=length(fract(p)-center);
 float intensity=1.0-smoothstep(max(0.0,radius-width),radius+width,d);
 intensity*=min(1.0,(radius*radius)/(width*width));
 vec3 tint=mix(vec3(0.53,0.7,1.0),vec3(1.0,0.83,0.61),hash31(vec3(cell,seed+91.0)));
 return tint*intensity*mix(0.4,1.0,h);
}
void main(){
 float p=clamp(hypr_progress,0.0,1.0),env=16.0*p*p*(1.0-p)*(1.0-p);
 float a=max(hypr_size.x/hypr_size.y,0.001);
 PlanetCamera camera=planet_camera(p,a);
 vec2 ndc=2.0*hypr_uv-1.0;
 vec3 direction=normalize(camera.right*(ndc.x*a)-camera.up*ndc.y-camera.back*PLANET_FOCAL);
 vec3 origin=(vec3(camera.delta*camera.travel,0.0,0.0)+camera.eye)*star_parallax;
 vec3 c=vec3(0.0015,0.002,0.005);
 float density=stars_enabled?clamp(star_density,0.0,1.0):0.0;
 if(env>0.0&&density>0.0){c+=stars(direction,origin/40.0,58.0,13.0,density);c+=0.7*stars(direction,origin/90.0,93.0,41.0,density);c+=0.45*stars(direction,origin/210.0,147.0,79.0,density);}
 color=vec4(c*env,1.0);
}
