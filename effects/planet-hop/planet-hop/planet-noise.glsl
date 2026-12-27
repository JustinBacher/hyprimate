// Hash without Sine by David Hoskins, Copyright (c) 2014; MIT. See THIRD_PARTY_NOTICES.md.
float planet_hash31(vec3 p){p=fract(p*0.1031);p+=dot(p,p.yzx+33.33);return fract((p.x+p.y)*p.z);}
float planet_noise3(vec3 p){
 vec3 i=floor(p),f=fract(p);f=f*f*(3.0-2.0*f);
 return mix(mix(mix(planet_hash31(i),planet_hash31(i+vec3(1,0,0)),f.x),mix(planet_hash31(i+vec3(0,1,0)),planet_hash31(i+vec3(1,1,0)),f.x),f.y),mix(mix(planet_hash31(i+vec3(0,0,1)),planet_hash31(i+vec3(1,0,1)),f.x),mix(planet_hash31(i+vec3(0,1,1)),planet_hash31(i+vec3(1,1,1)),f.x),f.y),f.z);
}
float planet_terrain(vec3 normal){
 // Translate the noise lattice by whole cells. Both bytes participate, and
 // seed zero keeps the original sample coordinates at every level of detail.
 int low=depth_seed&255,high=depth_seed>>8;
 vec3 offset=vec3(low,high,(low*73+high*151)&255);
 float field=planet_noise3(normal*5.0+(vec3(19,7,3)+offset));
 if(sampling_quality>0)field=field*0.72+planet_noise3(normal*13.0+offset)*0.28;
 if(sampling_quality>1)field=field*0.88+planet_noise3(normal*29.0+offset)*0.12;
 return field;
}
