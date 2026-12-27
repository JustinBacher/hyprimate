// Draw each inventory preview on its own orbit or row; Apache-2.0 license.
uniform highp sampler2D frame;
out vec2 hypr_uv;
out vec2 vUV;
out vec3 vNormal;
out vec3 vWorld;
flat out float vHemisphere;
flat out float vEnvelope;
flat out vec4 vPlacement;
flat out vec2 vSurface;
flat out vec3 vTint;
void main(){
 int row=int(hypr_item_state.x+0.5);
 vec4 monitor=texelFetch(inventory,ivec2(0,row),0),chunks=texelFetch(inventory,ivec2(2,row),0),camera=planet_frame(frame,10);
 vec3 center=workspace_center(inventory,frame,row);
 float a=monitor.w>0.0?monitor.z/monitor.w:1.0;
 float base=scene_radius(),radius=base*max(0.0,solar_background_scale);
 if(planet_layout==3)radius*=smoothstep(base,3.0*base,length(center-camera.xyz));
 if(radius<=0.0||!planet_preview_visible(frame,center,radius*max(1.0,a))){gl_Position=vec4(2.0,2.0,2.0,1.0);return;}
 float angle=(rotation_enabled?clamp(rotation_limit,0.0,0.5):0.0)*camera.w*(0.3*placement_phase(placement_bits(chunks))+0.08*sin(hypr_progress*SCENE_PI));
 float shade=mix(1.0-hypr_item_images.z,1.0-hypr_item_images.x,hypr_item_state.y),scalar=(0.04+0.04*shade)*camera.w;
 int slot=placement_mod9(chunks);
 vTint=vec3(0.0);vTint[slot%3]=-scalar;vTint[(slot/3+1)%3]-=scalar*0.5;
 vPlacement=vec4(center,radius);vSurface=vec2(a,angle);
 PlanetVertex v=planet_geometry(frame,gl_VertexID,-1,vec4(center,1.0),a,radius,angle);
 gl_Position=v.clip;hypr_uv=v.uv;vUV=v.uv;vNormal=v.normal;vWorld=v.world;
 vHemisphere=v.hemisphere;vEnvelope=v.envelope;
}
