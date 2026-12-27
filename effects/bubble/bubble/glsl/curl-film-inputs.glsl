
flat in int runIndex;
Membrane sheet;
uniform sampler2D filmLut;
vec2 size;
struct Mask { vec4 domain, radii, onsets; };
Mask masks[7]; int sheetMode, maskCount; vec2 sector; float imageFade;
in vec3 materialPoint, filmNormal;
in vec2 rootPoint, sourcePoint;
flat in int holeIndex;
in float facing, boundaryRadius, roll;
layout(location=0) out vec4 colour;
float boxDistance(vec2 p, vec2 h, float r) {
    vec2 q=abs(p)-h+r;
    return length(max(q,0.0))+min(max(q.x,q.y),0.0)-r;
}
void coordinates(Hole h, vec3 material, float R, out float phi, out float dist) {
    if (sheet.spherical!=0) {
        vec3 axis=abs(h.centre.z)<.9 ? vec3(0,0,1) : vec3(1,0,0);
        vec3 e1=normalize(cross(axis,h.centre)), e2=cross(h.centre,e1);
        vec3 point=normalize(material);
        phi=atan(dot(point,e2),dot(point,e1));
        dist=acos(clamp(dot(point,h.centre),-1.0,1.0))*R;
    } else {
        vec2 delta=material.xy-h.centre.xy;
        phi=atan(delta.y,delta.x);
        dist=length(delta);
    }
}
float peelWidth(float boundary, float R) {
    float width=max(0.0,min(64.0,min(.24*R,.45*boundary)))*clamp(sheet.aureole,0.0,1.0);
    return sheet.spherical!=0 ? min(width,max(0.0,3.14159265359*R-boundary)) : width;
}
bool containsMask(Mask mask, vec3 material, float R) {
    int index=int(mask.domain.x);
    Hole h=sheet.holes[index];
    float phi, dist;
    coordinates(h,material,R,phi,dist);
    vec4 amp=mask.onsets[index]*vec4(.014,.012,.010,.008);
    float boundary=mask.radii[index]*(sheet.spherical!=0 ? R : 1.0)*
        (1.0+dot(amp,cos(vec4(3,5,9,14)*phi+h.phase)));
    float width=peelWidth(boundary,R);
    if (width<=0.0) return false;
    float u=1.0-(dist-boundary)/width;
    float delta=atan(sin(phi-mask.domain.y),cos(phi-mask.domain.y));
    float limit=mask.domain.z*(.82+.14*sin(3.14159265359*u)+.04*sin(3.0*3.14159265359*u+h.phase.x));
    if (u<0.0 || u>1.0 || abs(delta)>limit) return false;
    float ownRank=(dist-boundary)/width;
    // A sector removes only the material its source hole owned at detachment.
    for (int i=0;i<4;i++) {
        if (i>=sheet.holeCount) break;
        if (i==index || mask.radii[i]<=0.0) continue;
        Hole other=sheet.holes[i];
        float otherPhi, otherDist;
        coordinates(other,material,R,otherPhi,otherDist);
        vec4 otherAmp=mask.onsets[i]*vec4(.014,.012,.010,.008);
        float otherBoundary=mask.radii[i]*(sheet.spherical!=0 ? R : 1.0)*
            (1.0+dot(otherAmp,cos(vec4(3,5,9,14)*otherPhi+other.phase)));
        float otherWidth=peelWidth(otherBoundary,R);
        float rank=(otherDist-otherBoundary)/max(otherWidth,.00001);
        if (otherWidth>0.0 && rank>=0.0 && rank<=1.0 &&
            (rank<ownRank || (rank==ownRank && i<index))) return false;
    }
    return true;
}
// Helpers every soap-film fragment program shares.
