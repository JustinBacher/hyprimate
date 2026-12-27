// One native double-hemisphere mesh instance per endpoint; Apache-2.0 license.
out vec2 hypr_uv;
out vec2 vUV;
out vec3 vNormal;
out vec3 vWorld;
out vec3 vLocalNormal;
flat out float vHemisphere;
flat out float vEnvelope;
flat out int vLayer;
flat out int vSide;
flat out vec3 vEye;
flat out vec3 vShell;
flat out vec3 vLightDir;
uniform highp sampler2D frame;
void main(){
 int endpoint=gl_InstanceID;
 PlanetVertex v=planet_geometry(gl_VertexID,endpoint,-1,frame);
 vEye=v.eye;
 vShell=v.shell;
 vec3 lightInput=light_direction;
 vLightDir=length(lightInput)>0.0001?normalize(lightInput):vec3(0.0,0.0,1.0);
 float facing=planet_facing(endpoint),co=cos(facing),si=sin(facing);
 vLightDir=vec3(co*vLightDir.x+si*vLightDir.z,vLightDir.y,co*vLightDir.z-si*vLightDir.x);
 gl_Position=v.clip;hypr_uv=v.uv;vUV=v.uv;vNormal=v.normal;vWorld=v.world;vLocalNormal=v.localNormal;
 vHemisphere=v.hemisphere;vEnvelope=v.envelope;vLayer=-1;vSide=endpoint;
}
