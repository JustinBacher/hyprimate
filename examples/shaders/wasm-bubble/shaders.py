#!/usr/bin/env python3
"""Adapt the native Bubble GLSL to the window package's bounded std140 ABI."""
from pathlib import Path
import sys

root = Path(__file__).resolve().parents[3]
src = root / 'src/window/bubble/shaders'
out = Path(sys.argv[1])

def load(name):
    text = (src / name).read_text()
    return '\n'.join(line for line in text.splitlines()
                     if not line.startswith('#version') and not line.startswith('precision ')) + '\n'

def change(text, old, new):
    if text.count(old) != 1:
        raise RuntimeError(f'expected one shader fragment: {old!r}')
    return text.replace(old, new)

membrane = load('membrane.glsl')
soap = load('soap.glsl')
blocks = '''
layout(std140) uniform BubbleSurfaces { vec4 surfaceData[56]; };
Membrane bubbleSurface(int index) {
    int i=index*28;
    Membrane s;
    s.halfSize=surfaceData[i].xy; s.core=surfaceData[i].zw;
    s.corner=surfaceData[i+1].x; s.depth=surfaceData[i+1].y;
    s.content=surfaceData[i+1].z; s.film=surfaceData[i+1].w;
    s.visibility=surfaceData[i+2].x; s.ripple=surfaceData[i+2].y;
    s.thickness=surfaceData[i+2].z; s.flow=surfaceData[i+2].w;
    s.aureole=surfaceData[i+3].x; s.spherical=int(surfaceData[i+3].y);
    s.holeCount=int(surfaceData[i+3].z); s.transparency=surfaceData[i+3].w;
    s.drag=surfaceData[i+4].xy; s.sheen=surfaceData[i+4].z; s.round=surfaceData[i+4].w;
    s.extent=surfaceData[i+5].xy; s.carry=surfaceData[i+5].zw;
    s.waveCos=surfaceData[i+6]; s.waveSin=surfaceData[i+7];
    for (int h=0; h<4; ++h) {
        s.buds[h]=surfaceData[i+8+h];
        vec4 a=surfaceData[i+12+4*h], b=surfaceData[i+13+4*h];
        s.holes[h].centre=a.xyz; s.holes[h].radius=a.w;
        s.holes[h].rim=b.x; s.holes[h].precursor=b.y;
        s.holes[h].amplitude=surfaceData[i+14+4*h]; s.holes[h].phase=surfaceData[i+15+4*h];
    }
    return s;
}
'''
curlblocks = '''
layout(std140) uniform BubbleCurls { vec4 curlMeta; vec4 curlMasks[42]; vec4 curlRuns[110]; };
'''

s = load('membrane.frag')
s = change(s, 'uniform sampler2D image, wallpaperImage, filmLut;', 'uniform sampler2D filmLut;')
s = change(s, 'uniform vec2 wallpaperOrigin, wallpaperX, wallpaperY, wallpaperPixel;\nuniform int wallpaperReady;\nuniform vec2 sourcePos, sourceSize, textureOrigin, imageSize, outputOrigin, size;',
'''const int wallpaperReady=0;
const vec2 wallpaperOrigin=vec2(0), wallpaperX=vec2(0), wallpaperY=vec2(0), wallpaperPixel=vec2(1);
#define_unused_wallpaper'''.replace('#define_unused_wallpaper', 'uniform sampler2D wallpaperImage;\nvec2 size;'))
s = change(s, '#include "membrane.glsl"\nuniform Membrane windowSurface, shellSurface;', membrane + blocks)
s = change(s, '#include "soap.glsl"', soap)
s = change(s, 'out vec4 colour;', 'layout(location=0) out vec4 colour;')
s = change(s, 'vec2 uv=(sourcePos+sourceSize*unit-textureOrigin)/imageSize;\n            vec2 lo=max((sourcePos-textureOrigin+.5)/imageSize,vec2(.5)/imageSize);\n            vec2 hi=min((sourcePos+sourceSize-textureOrigin-.5)/imageSize,vec2(1)-.5/imageSize);\n            vec4 windowImage=texture(image,clamp(uv,lo,hi));',
'''vec2 halfPixel=.5/(hypr_target_size/hypr_domain.zw);
            vec4 windowImage=hypr_sample_source(clamp(unit,halfPixel,vec2(1)-halfPixel));''')
s = change(s, 'vec2 base=(sourcePos+sourceSize*(logical/size)-textureOrigin)/imageSize;', 'vec2 base=logical/size;')
s = change(s, 'return texture(image,clamp(base,max((sourcePos-textureOrigin+.5)/imageSize,vec2(.5)/imageSize),\n                     min((sourcePos+sourceSize-textureOrigin-.5)/imageSize,vec2(1)-.5/imageSize)));', 'return hypr_sample_source(base);')
s = change(s, 'max(size.x/sourceSize.x,size.y/sourceSize.y)',
    'max(size.x*hypr_domain.z/hypr_target_size.x,size.y*hypr_domain.w/hypr_target_size.y)')
s = change(s, 'vec2 slope=-vec2(dFdx(height),dFdy(height))*sourceSize/size;', 'vec2 slope=-vec2(dFdx(height),dFdy(height))*(hypr_target_size/hypr_domain.zw)/size;')
s = change(s, 'vec2 logical=(outputOrigin+gl_FragCoord.xy-sourcePos)*size/sourceSize;\n    colour=over(membrane(shellSurface,logical,true),membrane(windowSurface,logical,false));',
'''size=hypr_size;
    vec2 logical=hypr_window_uv()*size;
    colour=over(membrane(bubbleSurface(1),logical,true),membrane(bubbleSurface(0),logical,false));''')
(out/'membrane.frag').write_text(s)

s = load('curl.vert')
s = change(s, '#include "membrane.glsl"\nuniform Membrane sheet;\nuniform vec2 size, canvas, origin, sourcePos, sourceSize;\nuniform int sheetMode, sheetHole;\nuniform vec3 pivot, axis, translation;\nuniform float rotation, shrink;', membrane + blocks + curlblocks + '''
flat out int runIndex;
out vec2 hypr_uv;
''')
s = change(s, 'int cell=gl_VertexID/6, corner=gl_VertexID%6;', '''int id=gl_VertexID, previous=0;
    runIndex=0;
    for (int i=0; i<22; ++i) { if (i>=int(curlMeta.x)) break; int end=int(curlRuns[i*5].x); if (id<end) { runIndex=i; break; } previous=end; }
    vec4 run0=curlRuns[runIndex*5], run1=curlRuns[runIndex*5+1];
    vec4 run2=curlRuns[runIndex*5+2], run3=curlRuns[runIndex*5+3], run4=curlRuns[runIndex*5+4];
    Membrane sheet=bubbleSurface(int(run0.z));
    int sheetMode=int(run1.x)>0 ? 1 : 0, sheetHole=int(run0.w);
    if (sheetMode!=0) {
        int mask=(int(run0.z)*7+int(run1.x)-1)*3;
        for(int i=0;i<4;++i) { sheet.holes[i].radius=curlMasks[mask+1][i]; sheet.holes[i].amplitude=curlMasks[mask+2][i]*vec4(.014,.012,.010,.008); }
    }
    vec3 pivot=run2.xyz, axis=run3.xyz, translation=run4.xyz;
    float rotation=run2.w, shrink=run3.w;
    int localId=id-previous;
    int cell=localId/6, corner=localId%6;''')
s = change(s, 'int x=cell/12, y=cell%12;', 'int x=(int(run0.y)+cell/12)%96, y=cell%12;')
s = change(s, 'holeIndex=sheetMode!=0 ? sheetHole : gl_InstanceID;', 'holeIndex=sheetHole;')
s = change(s, 'vec2 pixel=sourcePos+sourceSize*((position.xy+size*.5)/size)-origin;\n    gl_Position=vec4(pixel/canvas*2.0-1.0,0,1);',
'''vec2 unit=position.xy/hypr_size+.5;
    vec2 target=(unit-hypr_domain.xy)/hypr_domain.zw;
    hypr_uv=target;
    gl_Position=vec4(target*2.0-1.0,0,1);''')
(out/'curl.vert').write_text(s)

s = load('curl.frag')
s = change(s, '#include "membrane.glsl"\nuniform Membrane sheet;', membrane + blocks + curlblocks + '\nflat in int runIndex;\nMembrane sheet;')
s = change(s, 'uniform sampler2D image, wallpaperImage, filmLut;\nuniform vec2 size, sourcePos, sourceSize, textureOrigin, imageSize;\nuniform vec2 wallpaperOrigin, wallpaperX, wallpaperY, wallpaperPixel;\nuniform int wallpaperReady;',
'''uniform sampler2D filmLut, wallpaperImage;
const vec2 wallpaperOrigin=vec2(0), wallpaperX=vec2(0), wallpaperY=vec2(0), wallpaperPixel=vec2(1);
const int wallpaperReady=0;
vec2 size;''')
s = change(s, 'uniform Mask masks[7];\nuniform int sheetMode, maskCount;\nuniform vec2 sector;\nuniform float imageFade;',
'Mask masks[7]; int sheetMode, maskCount; vec2 sector; float imageFade;')
s = change(s, 'out vec4 colour;', 'layout(location=0) out vec4 colour;')
s = change(s, '#include "soap.glsl"', soap)
s = change(s, 'void main() {', '''void main() {
    vec4 run0=curlRuns[runIndex*5], run1=curlRuns[runIndex*5+1], run4=curlRuns[runIndex*5+4];
    int side=int(run0.z); sheet=bubbleSurface(side); size=hypr_size;
    sheetMode=int(run1.x)>0 ? 1 : 0; sector=run1.yz; imageFade=run1.w;
    maskCount=sheetMode!=0 ? int(run1.x)-1 : int(curlMeta[1+side]);
    for(int i=0;i<7;++i) { int m=(side*7+i)*3; masks[i].domain=curlMasks[m]; masks[i].radii=curlMasks[m+1]; masks[i].onsets=curlMasks[m+2]; }
    if(sheetMode!=0) {
        int m=(side*7+int(run1.x)-1)*3;
        for(int i=0;i<4;++i) { sheet.holes[i].radius=curlMasks[m+1][i]; sheet.holes[i].amplitude=curlMasks[m+2][i]*vec4(.014,.012,.010,.008); }
        sheet.visibility=run4.w;
    }''')
s = change(s, 'vec2 uv=(sourcePos+sourceSize*unit-textureOrigin)/imageSize;\n        vec2 lo=max((sourcePos-textureOrigin+.5)/imageSize,vec2(.5)/imageSize);\n        vec2 hi=min((sourcePos+sourceSize-textureOrigin-.5)/imageSize,vec2(1)-.5/imageSize);\n        imageColour=texture(image,clamp(uv,lo,hi));',
'''vec2 halfPixel=.5/(hypr_target_size/hypr_domain.zw);
        imageColour=hypr_sample_source(clamp(unit,halfPixel,vec2(1)-halfPixel));''')
(out/'curl.frag').write_text(s)

s = load('microbubble.vert')
s = change(s, 'uniform vec2 canvas, origin, sourcePos, sourceSize, size;', 'out vec2 hypr_uv;')
s = change(s, 'vec2 scale=sourceSize/size;\n    centre=sourcePos+sourceSize*.5+shape.xy*scale-origin;\n    anchor=sourcePos+sourceSize*.5+neck.xy*scale-origin;',
'''vec2 sourceSize=hypr_target_size/hypr_domain.zw;
    vec2 scale=sourceSize/hypr_size;
    vec2 canvasCentre=(.5-hypr_domain.xy)*sourceSize;
    centre=canvasCentre+shape.xy*scale;
    anchor=canvasCentre+neck.xy*scale;''')
s = change(s, 'gl_Position=vec4(pixel/canvas*2.0-1.0,0,1);', 'hypr_uv=pixel/hypr_target_size; gl_Position=vec4(hypr_uv*2.0-1.0,0,1);')
(out/'microbubble.vert').write_text(s)
s = change(load('microbubble.frag'), '#include "soap.glsl"', soap)
s = change(s, 'out vec4 colour;', 'layout(location=0) out vec4 colour;')
(out/'microbubble.frag').write_text(s)

s = load('particle.vert')
s = change(s, 'uniform vec2 canvas, origin, sourcePos, sourceSize, size;', 'out vec2 hypr_uv;')
s = change(s, 'vec2 scale=sourceSize/size;\n    centre=sourcePos+sourceSize*.5+geometry.xy*scale-origin;\n    tail=sourcePos+sourceSize*.5+geometry.zw*scale-origin;',
'''vec2 sourceSize=hypr_target_size/hypr_domain.zw;
    vec2 scale=sourceSize/hypr_size;
    vec2 canvasCentre=(.5-hypr_domain.xy)*sourceSize;
    centre=canvasCentre+geometry.xy*scale;
    tail=canvasCentre+geometry.zw*scale;''')
s = change(s, 'gl_Position=vec4(pixel/canvas*2.0-1.0,0,1);', 'hypr_uv=pixel/hypr_target_size; gl_Position=vec4(hypr_uv*2.0-1.0,0,1);')
(out/'particle.vert').write_text(s)
s = change(load('particle.frag'), 'uniform int onGlass;', 'const int onGlass=0;')
s = change(s, 'out vec4 colour;', 'layout(location=0) out vec4 colour;')
(out/'particle.frag').write_text(s)
