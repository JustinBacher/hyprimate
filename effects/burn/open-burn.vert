layout(location=0) in vec3 position;
layout(location=1) in vec2 uv;
layout(location=2) in vec2 patchUV;
layout(location=3) in vec3 normal;
layout(location=4) in vec4 material;
out vec2 hypr_uv;
out vec2 materialUV, localUV;
out vec3 surfacePosition, surfaceNormal;
out vec4 properties;
out float openScenePass;

void main() {
    vec3 p = material.x < 0.5 ? vec3(uv * hypr_size, 0.0) : position;
    vec2 target = p.xy / hypr_size;
    hypr_uv = target;
    gl_Position = vec4(target * 2.0 - 1.0, 0.0, 1.0);
    surfacePosition = p;
    surfaceNormal = normal;
    materialUV = uv;
    localUV = patchUV;
    properties = material;
    openScenePass = 1.0;
}
