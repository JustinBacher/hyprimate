// One native double-hemisphere mesh instance per endpoint; Apache-2.0 license.
uniform highp sampler2D frame;
out vec2 hypr_uv;
out vec2 vUV;
out vec3 vNormal;
out vec3 vWorld;
flat out float vHemisphere;
flat out float vEnvelope;
flat out int vSide;
void main(){
 int endpoint=gl_InstanceID;
 PlanetVertex v=planet_geometry(frame,gl_VertexID,-1,planet_endpoint(frame,endpoint),scene_aspect(),scene_radius(),planet_yaw(frame,endpoint));
 gl_Position=v.clip;hypr_uv=v.uv;vUV=v.uv;vNormal=v.normal;vWorld=v.world;
 vHemisphere=v.hemisphere;vEnvelope=v.envelope;vSide=endpoint;
}
