// Three ordered surface instances for each endpoint; Apache-2.0 license.
out vec2 hypr_uv;
out vec2 vUV;
out vec3 vNormal;
out vec3 vWorld;
flat out float vHemisphere;
flat out int vLayer;
flat out int vSide;
uniform highp sampler2D frame;
void main(){
 int endpoint=gl_InstanceID/3;
 int layer=gl_InstanceID%3;
 PlanetVertex v=planet_geometry(gl_VertexID,endpoint,layer,frame);
 gl_Position=v.clip;hypr_uv=v.uv;vUV=v.uv;vNormal=v.normal;vWorld=v.world;
 vHemisphere=v.hemisphere;vLayer=layer;vSide=endpoint;
}
