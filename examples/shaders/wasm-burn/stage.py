#!/usr/bin/env python3
"""Stage the native Burn material with the lifecycle source adapter."""
from pathlib import Path
import re
import shutil
import sys

root = Path(__file__).resolve().parents[3]
package = Path(__file__).resolve().parent
out = Path(sys.argv[1])
out.mkdir(parents=True, exist_ok=True)
text = (root / 'src/window/burn/BurnShaders.hpp').read_text()
common = re.search(r'COMMON = R"GLSL\((.*?)\)GLSL";', text, re.S)
fragment = re.search(r'inline std::string fragment\(\).*?R"GLSL\(\n(void main\(\).*?)\)GLSL";', text, re.S)
sheet = re.search(r'\n(vec3 sheet\(vec2 q\) \{.*?\n\})\nvoid main\(\)', text, re.S)
if not common or not fragment or not sheet:
    raise RuntimeError('native Burn material layout changed')
body = fragment.group(1)
source = 'texture(image,clamp(uvTransform.xy+sampleUV*uvTransform.zw,uvBounds.xy,uvBounds.zw))'
if body.count(source) != 1:
    raise RuntimeError('native Burn source sampling changed')
body = body.replace(source, 'hypr_sample_source(clamp(sampleUV, 0.5 / hypr_size, 1.0 - 0.5 / hypr_size))')
body = re.sub(r'\bseedPhase\b', 'seed_phase', body)
body = re.sub(r'\bfrontWidth\b', '0.055', body)
vertex = (package / 'burn.vert').read_text()
sheet_body = sheet.group(1)
for source_name, replacement in (
    ('source.xy', 'vec2(0.0)'), ('source.zw', 'hypr_size'),
    ('source.z', 'hypr_size.x'), ('source.w', 'hypr_size.y'),
    ('seedPhase', 'seed_phase'), ('frontWidth', '0.055'), ('curl', 'material_curl')
):
    sheet_body = sheet_body.replace(source_name, replacement)
if vertex.count('// NATIVE_COMMON') != 1 or vertex.count('// NATIVE_SHEET') != 1:
    raise RuntimeError('Burn vertex adapter layout changed')
vertex = vertex.replace('// NATIVE_COMMON', common.group(1)).replace('// NATIVE_SHEET', sheet_body)
(out / 'burn.vert').write_text(vertex)
(out / 'burn.frag').write_text('in vec2 materialUV, localUV;\nin vec3 surfacePosition, surfaceNormal;\n'
    'in vec4 properties;\nlayout(location=0) out vec4 color;\n' + common.group(1) + body)
shutil.copyfile(package / 'ground.vert', out / 'ground.vert')
shutil.copyfile(package / 'ground.frag', out / 'ground.frag')
shutil.copyfile(package / 'effect.json', out / 'effect.json')
