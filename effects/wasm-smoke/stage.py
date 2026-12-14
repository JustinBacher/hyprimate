#!/usr/bin/env python3
"""Write the Smoke package metadata and stage its composite shader."""
import argparse
import json
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument('output', type=Path)
parser.add_argument('--indices-output', type=Path, required=True)
parser.add_argument('--pressure-iterations', type=int, choices=range(1, 23), default=22)
parser.add_argument('--capture-state', action='store_true')
parser.add_argument('--private-phase-marker', action='store_true',
                    help='embed private in-band Smoke phase diagnostics')
parser.add_argument('--evidence-update-trap', action='store_true',
                    help='build a private guest that traps on a positive-time update')
args = parser.parse_args()
out = args.output
out.mkdir(parents=True, exist_ok=True)

shaders = Path(__file__).resolve().parent
composite = (shaders / 'smoke.frag').read_bytes()
with (out / 'smoke.frag').open('wb') as shader:
    if args.private_phase_marker:
        # The private entry point draws the marker or delegates to the unmodified composite.
        shader.write(b'#define main hypr_smoke_composite\n')
    shader.write(composite)
    if args.private_phase_marker:
        shader.write(b'\n')
        shader.write((shaders / 'phase-marker.glsl').read_bytes())

# Byte-for-byte same xorshift32 stream and order as SmokeMaterial::initialize.
state = 0x91e10da5
noise = bytearray()
for _ in range(32**3):
    state ^= (state << 13) & 0xffffffff
    state ^= state >> 17
    state ^= (state << 5) & 0xffffffff
    state &= 0xffffffff
    noise.append(state >> 24)
(out / 'noise.r8').write_bytes(noise)

def fl(default, low, high):
    return {'type':'float', 'default':default, 'min':low, 'max':high}
parameters = {
    'cfg_color': {'type':'vec4','default':[0,0,0,0]},
    'cfg_density':fl(1, .25, 2), 'cfg_drag_follow':fl(0, 0, 1), 'cfg_mass':fl(.45, .15, 1),
    'cfg_reform':fl(.48, .15, 1.5), 'cfg_roundness':fl(.7, 0, 1), 'cfg_settle_speed':fl(1, .1, 2),
    'cfg_strength':fl(.85, 0, 1.5), 'cfg_trail':fl(.65, 0, 1), 'cfg_trail_length':fl(0, 0, 2400),
    'cfg_trail_lifetime':fl(0, 0, 4000), 'cfg_trail_thickness':fl(1, .25, 2.5),
    'cfg_transit_turbulence':fl(.65, 0, 1),
    'cfg_turbulence':fl(.65, 0, 1), 'cfg_variation':fl(.5, 0, 1),
    'direction':{'type':'int','default':-1,'min':-1,'max':4},
    'grid_width':{'type':'int','default':320,'min':16,'max':320},
    'grid_height':{'type':'int','default':320,'min':16,'max':320},
    'advance_fluid':{'type':'bool','default':False},
}
for i in range(22):
    parameters[f'p{i:02}'] = {'type':'vec4','default':[0,0,0,0]}
model_params = [f'capture_model_{i:02}' for i in range(15)] + ['capture_model_color']
history_params = [f'capture_history_{i:02}' for i in range(4)]
if args.capture_state:
    for name in model_params[:-1] + history_params:
        parameters[name] = {'type':'vec4', 'default':[0,0,0,0]}
    parameters['capture_model_color'] = {
        'type':'int', 'default':0, 'min':-2147483648, 'max':2147483647}
project_params = ['advance_fluid', 'grid_height', 'grid_width'] + [f'p{i:02}' for i in range(22)]
def aliases(prefix, names):
    return ''.join(f'constexpr unsigned {prefix}_{name.upper()} = {index};\n'
                   for index, name in enumerate(names))
header = '#pragma once\n' + aliases('PARAM', sorted(parameters))
if args.evidence_update_trap:
    header += '#define HYPRIMATE_SMOKE_EVIDENCE_UPDATE_TRAP 1\n'
header += aliases('WRITE_PROJECT', project_params)
if args.capture_state:
    header += aliases('WRITE_OBSERVE', model_params)
    header += aliases('WRITE_CAPTURE', project_params + history_params)
args.indices_output.parent.mkdir(parents=True, exist_ok=True)
args.indices_output.write_text(header)
textures = {}
for name, fmt, ping in [('velocity','rg16f',True),('pressure','r16f',True),('dye','rgba16f',True),
                        ('age','r16f',True),('divergence','r16f',False),
                        ('predicted','rgba16f',False),('predicted_age','r16f',False)]:
    textures[name] = {'extent':'first_owner', 'format':fmt, 'filter':'linear', 'ping_pong':ping}
textures['noise'] = {'path':'noise.r8','volume':{'width':32,'height':32,'depth':32},
                     'filter':'linear','wrap':'repeat'}

def step(name, inputs, outputs, iterations=1):
    result = {'name':name, 'phase':'update', 'fragment':name+'.frag', 'inputs':inputs,
              'outputs':outputs, 'clear':False}
    if iterations != 1: result['iterations'] = iterations
    return result
noise_binding = {'u_noise':'noise'}
fluid = {'u_velocity_field':'velocity.read','u_dye':'dye.read','u_age':'age.read'}
passes = [
    {'name':'begin','phase':'initialize','cpu':'begin'},
    {'name':'observe','phase':'update','cpu':'observe'},
    {'name':'project_cpu','phase':'update','cpu':'project','parameters':project_params},
    step('velocity', fluid | noise_binding, ['velocity.write']),
    step('divergence', {'u_velocity_field':'velocity.read'}, ['divergence']),
    step('pressure', {'u_pressure':'pressure.read','u_divergence':'divergence'}, ['pressure.write'],
         args.pressure_iterations),
    step('project', {'u_velocity_field':'velocity.read','u_pressure':'pressure.read'}, ['velocity.write']),
    step('advect', fluid | noise_binding, ['predicted','predicted_age']),
    step('dye', fluid | noise_binding | {'u_window':'source','u_predicted':'predicted','u_predicted_age':'predicted_age'}, ['dye.write','age.write']),
    {'name':'composite','phase':'render','fragment':'smoke.frag','inputs':fluid | noise_binding | {'u_window':'source'},
     'outputs':['output']},
]
manifest = {'version':2, 'events':['open','close','move','resize'],
    'wasm':{'path':'simulation.wasm','abi':1},
    'window_lifecycle':{'version':1,'drive_body':True,'settle_open_fade':True,
        'motion_trigger':'selected','close_placement':'fixed',
        'edge_frame':{
            'open':{'bounds':'screen','preferred_parameter':'direction'},
            'close':{'bounds':'screen','fallback':'bottom','preferred_parameter':'direction'}},
        'gpu_update':{'extent_parameters':['grid_width','grid_height'],'run_parameter':'advance_fluid'}},
    'parameters':parameters,'textures':textures,'passes':passes}
if args.capture_state:
    manifest['window_lifecycle']['capture_projection'] = {
        'project':'capture_project', 'model_parameters':model_params,
        'history_parameters':history_params}
    passes[1]['parameters'] = model_params
(out / 'effect.json').write_text(json.dumps(manifest, indent=2) + '\n')
