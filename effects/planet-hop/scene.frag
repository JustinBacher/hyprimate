// Focused Planet Hop camera equations adapted from Hyprimate native source; Apache-2.0 license.
layout(location = 0) out vec4 frame;
void main() {
    float aspect=max(hypr_size.x/hypr_size.y,0.001);
    PlanetCamera camera=planet_camera(clamp(hypr_progress,0.0,1.0),aspect);
    float nearZ=0.01+camera.pull*0.01;
    float farZ=max(100.0,4.0*camera.range);
    float depthA=-(farZ+nearZ)/(farZ-nearZ);
    float depthB=-2.0*farZ*nearZ/(farZ-nearZ);

    int column=int(gl_FragCoord.x);
    if(column==3) {
        float distanceZ=dot(camera.back,camera.eye);
        frame=vec4(-PLANET_FOCAL/aspect*dot(camera.right,camera.eye),
                   -PLANET_FOCAL*dot(camera.up,camera.eye),
                   depthB-depthA*distanceZ,distanceZ);
    }
    else frame=vec4(PLANET_FOCAL/aspect*camera.right[column],
                    PLANET_FOCAL*camera.up[column],
                    depthA*camera.back[column],-camera.back[column]);
}
