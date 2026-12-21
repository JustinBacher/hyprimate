
void main() {
    if (hypr_blur_mask) discard;
    vec4 run0=curlRuns[runIndex*5], run1=curlRuns[runIndex*5+1], run4=curlRuns[runIndex*5+4];
    int side=int(run0.z); sheet=bubbleSurface(side); size=hypr_size;
    sheetMode=int(run1.x)>0 ? 1 : 0; sector=run1.yz; imageFade=run1.w;
    maskCount=sheetMode!=0 ? int(run1.x)-1 : int(curlMeta[1+side]);
    for(int i=0;i<7;++i) { int m=(side*7+i)*3; masks[i].domain=curlMasks[m]; masks[i].radii=curlMasks[m+1]; masks[i].onsets=curlMasks[m+2]; }
    if(sheetMode!=0) {
        int m=(side*7+int(run1.x)-1)*3;
        for(int i=0;i<4;++i) { sheet.holes[i].radius=curlMasks[m+1][i]; sheet.holes[i].amplitude=curlMasks[m+2][i]*vec4(.014,.012,.010,.008); }
        sheet.visibility=run4.w;
    }
    float R=min(sheet.halfSize.x,sheet.halfSize.y);
    vec2 p=sheet.spherical!=0 ? materialPoint.xy*R : materialPoint.xy;
    float sd=boxDistance(p,sheet.halfSize,clamp(sheet.corner,0.0,R));
    float coverage=1.0-smoothstep(-max(fwidth(sd),.5),max(fwidth(sd),.5),sd);
    // Derivatives must be evaluated before per-fragment discards and before
    // branching on holeIndex; otherwise neighbouring lanes in a quad are
    // undefined and identical native/package geometry can shade differently.
    float phis[4], distances[4], boundaries[4], widths[4], antialias[4];
    for (int i=0;i<4;i++) {
        if (i>=sheet.holeCount) break;
        Hole h=sheet.holes[i];
        coordinates(h,materialPoint,R,phis[i],distances[i]);
        boundaries[i]=h.radius*(sheet.spherical!=0 ? R : 1.0)*
            (1.0+dot(h.amplitude,cos(vec4(3,5,9,14)*phis[i]+h.phase)));
        widths[i]=peelWidth(boundaries[i],R);
        antialias[i]=max(fwidth(distances[i]-boundaries[i]),.35);
    }
    if (boundaryRadius<=0.0 || (sheet.spherical!=0 && boundaryRadius>=3.14159265359)) discard;
    float ownPhi=phis[holeIndex], ownDist=distances[holeIndex];
    float ownBoundary=boundaries[holeIndex], ownWidth=widths[holeIndex];
    if (ownWidth<=0.0) discard;
    float ownRank=(ownDist-ownBoundary)/ownWidth;
    if (sheetMode!=0) {
        float delta=atan(sin(ownPhi-sector.x),cos(ownPhi-sector.x));
        float u=1.0-ownRank;
        float limit=sector.y*(.82+.14*sin(3.14159265359*u)+
            .04*sin(3.0*3.14159265359*u+sheet.holes[holeIndex].phase.x));
        if (u<0.0 || u>1.0 || abs(delta)>limit) discard;
    }
    for (int i=0;i<7;i++) {
        if (i>=maskCount) break;
        if (containsMask(masks[i],materialPoint,R)) discard;
    }
    for (int i=0;i<4;i++) {
        if (i>=sheet.holeCount) break;
        if (i==holeIndex) continue;
        Hole h=sheet.holes[i];
        float boundary=boundaries[i], d=distances[i]-boundary, aa=antialias[i];
        if (sheet.spherical!=0 && boundary>=3.14159265359*R) discard;
        float width=widths[i];
        float rank=d/max(width,.00001);
        if (h.radius>0.0 && width>0.0 && rank>=0.0 && rank<=1.0 &&
            (rank<ownRank || (rank==ownRank && i<holeIndex))) discard;
        if (h.radius>0.0) coverage*=smoothstep(-aa,aa,d);
    }
    if (coverage<=0.0) discard;
    vec3 n=normalize(filmNormal);
    vec3 reflectance=texture(filmLut,vec2(clamp(filmThicknessU(sheet.thickness),0.0,1.0),abs(n.z))).rgb;
    float lightAlpha=dot(reflectance,vec3(.2126,.7152,.0722));
    vec3 light=reflectance*soapLight(n.z<0.0 ? -n : n);
    vec4 imageColour=vec4(0);
    float imageMask=1.0;
    if (sheet.spherical==0) {
        vec2 corePoint=sourcePoint/max(sheet.halfSize,vec2(1));
        vec2 b=max(vec2(0),vec2(1)-corePoint*corePoint);
        vec2 grad=-4.0*corePoint*vec2(b.x*b.y*b.y,b.y*b.x*b.x);
        vec2 coreNormal=-(grad*(sheet.core.x+sheet.core.y*dot(corePoint,corePoint))+b.x*b.x*b.y*b.y*sheet.core.y*2.0*corePoint)/max(sheet.halfSize,vec2(1));
        float sdRoot=boxDistance(sourcePoint,sheet.halfSize,clamp(sheet.corner,0.0,R));
        float radius=clamp(1.0+sdRoot/max(R,1.0),0.0,1.0);
        float cap=sqrt(max(0.0,1.0-radius*radius));
        float curve=clamp(sheet.depth/max(R,1.0),0.0,1.0);
        vec2 unit=.5+.5*corePoint*(1.0-.12*curve*(1.0-cap))-coreNormal*.15;
        vec2 halfPixel=.5/(hypr_target_size/hypr_domain.zw);
        imageColour=hypr_sample_source(clamp(unit,halfPixel,vec2(1)-halfPixel));
        imageMask=mix(1.0,imageColour.a,clamp(sheet.content,0.0,1.0));
        // The rolled film carries the consumed image inward; the turned-over free edge is transparent soap film.
        imageColour*=sheet.content*(1.0-smoothstep(.1,.72,roll))*(sheetMode!=0 ? imageFade : 1.0);
    } else if (hypr_lower_scene_available && facing>0.0) {
        vec2 unit=(sourcePoint+size*.5)/size;
        imageColour=texture(hypr_lower_scene,hypr_lower_scene_uv.xy+unit*hypr_lower_scene_uv.zw)*(.25*(1.0-clamp(facing,0.0,1.0))*sheet.content)*(sheetMode!=0 ? imageFade : 1.0);
    }
    float attenuation=sheet.spherical!=0 && facing<0.0 ? .45 : 1.0;
    float alpha=(lightAlpha*imageMask+imageColour.a*(1.0-lightAlpha))*coverage*sheet.visibility*attenuation;
    vec3 rgb=(light*imageMask+imageColour.rgb*(1.0-lightAlpha))*coverage*sheet.visibility*attenuation;
    colour=vec4(min(rgb,vec3(1.0)),clamp(alpha,0.0,1.0));
}
