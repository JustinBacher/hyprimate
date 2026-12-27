layout(location = 0) in vec4 stripBox;
layout(location = 1) in vec4 stripPlace;
layout(location = 2) in vec4 stripQuat;
layout(location = 3) in vec4 stripBend;
layout(location = 4) in vec4 stripCut;
layout(location = 5) in vec4 stripMeta;

out vec2 hypr_uv;
out vec2 vSrcUv;
out vec2 vLocalUv;
out vec3 vNormal;
flat out vec4 vCut;
flat out vec4 vEdge;
flat out float vAlpha;

const vec2 CORNERS[6] = vec2[6](
    vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(0.0, 1.0),
    vec2(0.0, 1.0), vec2(1.0, 0.0), vec2(1.0, 1.0)
);

vec3 rotateQuat(vec4 q, vec3 v) {
    vec3 t = 2.0 * cross(q.xyz, v);
    return v + q.w * t + cross(q.xyz, t);
}

void main() {
    int cell = gl_VertexID / 6;
    int col = cell % 2;
    int row = cell / 2;
    vec2 corner = CORNERS[gl_VertexID % 6];
    vec2 st = vec2((float(col) + corner.x) * 0.5, (float(row) + corner.y) / 16.0);

    vec2 viewSize = max(stripMeta.zw, vec2(1.0));
    vec2 stripSize = max(stripBox.zw - stripBox.xy, vec2(1.0));
    vec2 srcPx = mix(stripBox.xy, stripBox.zw, st);
    vec2 restCenter = 0.5 * (stripBox.xy + stripBox.zw);
    vec2 q = srcPx - restCenter;

    float cutFront = stripCut.x;
    float belowCut = cutFront >= 0.999
        ? 1.0
        : smoothstep(1.0 - cutFront - 0.08, 1.0 - cutFront + 0.14, st.y);
    float wHeight = cutFront >= 0.999 ? 1.0 : (belowCut * belowCut);

    float xc = (st.x - 0.5) * 2.0;
    float yc = st.y - 0.5;
    float waveArg = st.y * 7.2256631 + stripBend.w;
    float zLong = stripBend.x * wHeight * (4.0 * yc * yc - 0.35);
    float zCross = stripBend.y * wHeight * (xc * xc - 0.33);
    float zWave = stripBend.z * wHeight * sin(waveArg);
    float xPeel = stripCut.y * wHeight * st.y;

    float dzdx = (2.0 * stripBend.y * wHeight * xc) / max(0.5 * stripSize.x, 1.0);
    float dzdy = (stripBend.x * wHeight * 8.0 * yc
        + stripBend.z * wHeight * cos(waveArg) * 7.2256631) / max(stripSize.y, 1.0);
    vec3 localNormal = normalize(vec3(-dzdx, -dzdy, 1.0));

    vec3 local = vec3(q.x + xPeel, q.y, zLong + zCross + zWave);
    vec3 world = stripPlace.xyz + rotateQuat(stripQuat, local);
    vNormal = rotateQuat(stripQuat, localNormal);

    float persp = max(max(viewSize.x, viewSize.y) * 1.45, 900.0);
    float w = max((persp - world.z) / persp, 0.25);
    vec2 screen = 0.5 * viewSize + (world.xy - 0.5 * viewSize) / w;
    vec2 tuv = (screen / max(hypr_size, vec2(1.0)) - hypr_domain.xy) / max(hypr_domain.zw, vec2(1e-5));
    float ndcZ = clamp(-world.z / persp, -0.95, 0.95);

    hypr_uv = tuv;
    vSrcUv = srcPx / viewSize;
    vLocalUv = st;
    vCut = stripCut;
    vEdge = vec4(stripMeta.x, stripMeta.y, stripSize.x, stripSize.y);
    vAlpha = stripPlace.w;
    gl_Position = vec4((tuv * 2.0 - 1.0) * w, ndcZ * w, w);
}
