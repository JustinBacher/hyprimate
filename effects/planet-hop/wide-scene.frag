// Planet Hop wide scene frame writer; Apache-2.0 license.
layout(location=0) out vec4 value;
void main(){
 scene_frame f=scene_evaluate(inventory);
 int n=int(gl_FragCoord.x);
 if(n<4)value=f.vp[n];
 else if(n<8)value=f.ivp[n-4];
 else if(n==8)value=f.source;
 else if(n==9)value=f.destination;
 else if(n==10)value=f.camera;
 else if(n==11)value=f.origin;
 else if(n==12)value=f.yaws;
 else if(n==13)value=f.grid;
 else value=vec4(0.0);
}
