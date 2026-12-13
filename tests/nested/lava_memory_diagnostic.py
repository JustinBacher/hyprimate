#!/usr/bin/env python3
"""Sample a private Lava native/package A/B/A/B run; not a peak-memory certification."""
import argparse
import ctypes
import json
import os
from pathlib import Path
import threading
import time

import compute_evidence as evidence
from cube_package_evidence import configure
import lava_cutover_evidence as lava
import smoke_gpu_session

PCI = '0000:04:00.0'
INTERVAL = .01


class NvmlProcess(ctypes.Structure):
    _fields_ = [('pid', ctypes.c_uint), ('usedGpuMemory', ctypes.c_ulonglong),
                ('gpuInstanceId', ctypes.c_uint), ('computeInstanceId', ctypes.c_uint)]


class GraphicsMemory:
    """NVML's lazy initialization and a single explicitly addressed PCI device."""
    def __init__(self):
        self.lib = None
        self.initialized = False
        self.handle = ctypes.c_void_p()
        self.error = None
        try:
            self.lib = ctypes.CDLL('/usr/lib/libnvidia-ml.so.1')
            self.lib.nvmlInit_v2.restype = ctypes.c_int
            self.lib.nvmlShutdown.restype = ctypes.c_int
            self.lib.nvmlDeviceGetHandleByPciBusId_v2.argtypes = [ctypes.c_char_p, ctypes.POINTER(ctypes.c_void_p)]
            self.lib.nvmlDeviceGetHandleByPciBusId_v2.restype = ctypes.c_int
            self.lib.nvmlDeviceGetGraphicsRunningProcesses_v3.argtypes = [
                ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint), ctypes.POINTER(NvmlProcess)]
            self.lib.nvmlDeviceGetGraphicsRunningProcesses_v3.restype = ctypes.c_int
            status = self.lib.nvmlInit_v2()
            if status:
                self.error = f'nvmlInit_v2 returned {status}'
                return
            self.initialized = True
            status = self.lib.nvmlDeviceGetHandleByPciBusId_v2(PCI.encode(), ctypes.byref(self.handle))
            if status:
                self.error = f'nvmlDeviceGetHandleByPciBusId_v2 returned {status}'
        except (OSError, AttributeError) as error:
            self.error = str(error)

    def sample(self, pids):
        if self.error:
            return {'available': False, 'error': self.error, 'processes': {}}
        count = ctypes.c_uint(128)
        entries = (NvmlProcess * count.value)()
        status = self.lib.nvmlDeviceGetGraphicsRunningProcesses_v3(self.handle, ctypes.byref(count), entries)
        if status:
            return {'available': False, 'error': f'graphics process query returned {status}', 'processes': {}}
        rows = {str(pid): {'available': False, 'reason': 'PID not reported by graphics query'} for pid in pids}
        for item in entries[:count.value]:
            if item.pid in pids:
                value = int(item.usedGpuMemory)
                rows[str(item.pid)] = ({'available': False, 'reason': 'NVML_VALUE_NOT_AVAILABLE'}
                                       if value == (1 << 64) - 1 else
                                       {'available': True, 'used_gpu_bytes': value})
        return {'available': True, 'processes': rows}

    def close(self):
        if self.initialized:
            self.lib.nvmlShutdown()


def start_ticks(pid):
    return int((Path('/proc') / str(pid) / 'stat').read_text().rsplit(')', 1)[1].split()[19])


def descendants(root):
    """Follow only children of a private process; no host-wide process enumeration."""
    found, pending = set(), [root]
    while pending:
        pid = pending.pop()
        if pid in found:
            continue
        found.add(pid)
        for children in (Path('/proc') / str(pid) / 'task').glob('*/children'):
            try:
                pending.extend(int(value) for value in children.read_text().split())
            except FileNotFoundError:
                continue
    return found


def identity(pid):
    proc = Path('/proc') / str(pid)
    return {'pid': pid, 'start_ticks': start_ticks(pid), 'exe': str((proc / 'exe').readlink())}


def selected_fd(pid, gpu):
    matches = []
    for fd in (Path('/proc') / str(pid) / 'fd').iterdir():
        try:
            target = str(fd.readlink())
        except FileNotFoundError:
            continue
        if target in (gpu['nvidia_device'], gpu['render_node']):
            matches.append({'fd': fd.name, 'device': target})
    return matches


def parent_identity(session):
    supervisor = session.processes[0].pid
    candidates = []
    for pid in descendants(supervisor):
        try:
            item = identity(pid)
            if Path(item['exe']).name == 'kwin_wayland':
                try:
                    item['selected_gpu_fds'] = selected_fd(pid, session.gpu)
                except PermissionError as error:
                    item['selected_gpu_fds'] = []
                    item['fd_inspection_error'] = str(error)
                candidates.append(item)
        except FileNotFoundError:
            continue
    if len(candidates) != 1:
        raise RuntimeError(f'private KWin process not uniquely attributable under {supervisor}: {candidates}')
    return {'supervisor_pid': supervisor, **candidates[0]}


def process_memory(pid):
    before = start_ticks(pid)
    values = {}
    for line in (Path('/proc') / str(pid) / 'smaps_rollup').read_text().splitlines():
        fields = line.split()
        if fields and fields[0] in ('Rss:', 'Pss:'):
            values[fields[0][:-1].lower() + '_bytes'] = int(fields[1]) * 1024
    if set(values) != {'rss_bytes', 'pss_bytes'} or start_ticks(pid) != before:
        raise RuntimeError(f'incomplete or reused process identity: {pid}')
    return {'start_ticks': before, **values}


class Sampler:
    def __init__(self, session, parent):
        self.hypr_start = start_ticks(session.hypr_pid)
        self.session, self.parent = session, parent
        self.phase = 'setup'
        self.stop_event = threading.Event()
        self.path = session.out / 'memory-samples.jsonl'
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.error = None

    def run(self):
        gpu = GraphicsMemory()
        try:
            with self.path.open('w') as output:
                deadline = time.monotonic()
                while not self.stop_event.is_set():
                    start = time.monotonic_ns()
                    phase = self.phase
                    roots = [process.pid for process in list(self.session.processes) if process.poll() is None]
                    pids = set().union(*(descendants(pid) for pid in roots)) if roots else set()
                    memory, errors = {}, {}
                    for pid in sorted(pids):
                        try:
                            memory[str(pid)] = process_memory(pid)
                        except (OSError, ValueError, RuntimeError) as error:
                            errors[str(pid)] = str(error)
                    expected = {self.session.hypr_pid: self.hypr_start, self.parent['pid']: self.parent['start_ticks']}
                    selected = {pid for pid, ticks in expected.items()
                                if memory.get(str(pid), {}).get('start_ticks') == ticks and
                                (pid != self.parent['pid'] or self.parent['selected_gpu_fds'])}
                    row = {'phase': phase, 'request_ns': start, 'roots': roots,
                           'processes': memory, 'process_errors': errors,
                           'sum_pss_bytes': sum(item['pss_bytes'] for item in memory.values()) if not errors else None,
                           'graphics': gpu.sample(selected)}
                    for pid in expected:
                        if str(pid) not in row['graphics']['processes']:
                            row['graphics']['processes'][str(pid)] = {
                                'available': False, 'reason': row['graphics'].get('error') or
                                'process identity or selected GPU descriptor unverified'}
                    row['return_ns'] = time.monotonic_ns()
                    row['phase_at_return'] = self.phase
                    output.write(json.dumps(row) + '\n')
                    output.flush()
                    deadline = max(deadline + INTERVAL, time.monotonic())
                    self.stop_event.wait(max(0, deadline - time.monotonic()))
        except (OSError, ValueError, RuntimeError) as error:
            self.error = str(error)
        finally:
            gpu.close()

    def start(self):
        self.thread.start()

    def stop(self):
        self.stop_event.set()
        self.thread.join()
        if self.error:
            raise RuntimeError(f'memory sampler failed: {self.error}')
        if not self.path.exists() or not self.path.stat().st_size:
            raise RuntimeError('memory sampler produced no samples')


def summarize_samples(path, pids):
    phases = {}
    with path.open() as stream:
        for line in stream:
            row = json.loads(line)
            group = phases.setdefault(row['phase'], {'samples': 0, 'boundary_samples': 0,
                'max_sample_latency_ns': 0, 'sampled_max_sum_pss_bytes': None,
                'pss_unavailable_samples': 0,
                'graphics': {str(pid): {'sampled_max_bytes': None, 'unavailable_samples': 0} for pid in pids}})
            group['samples'] += 1
            group['max_sample_latency_ns'] = max(group['max_sample_latency_ns'], row['return_ns'] - row['request_ns'])
            if row['phase'] != row['phase_at_return']:
                group['boundary_samples'] += 1
                continue
            value = row['sum_pss_bytes']
            if value is None:
                group['pss_unavailable_samples'] += 1
            else:
                previous = group['sampled_max_sum_pss_bytes']
                group['sampled_max_sum_pss_bytes'] = value if previous is None else max(previous, value)
            for pid, item in group['graphics'].items():
                sample = row['graphics']['processes'][pid]
                if not sample['available']:
                    item['unavailable_samples'] += 1
                else:
                    previous = item['sampled_max_bytes']
                    value = sample['used_gpu_bytes']
                    item['sampled_max_bytes'] = value if previous is None else max(previous, value)
    return phases


def run_trial(session, manifest, route, mode):
    parent = parent_identity(session)
    hypr = identity(session.hypr_pid)
    hypr['selected_gpu_fds'] = selected_fd(session.hypr_pid, session.gpu)
    if not hypr['selected_gpu_fds']:
        raise RuntimeError('private Hyprland has no selected GPU descriptor')
    result = {'route': route, 'mode': mode, 'variant': 'crust_plates',
              'hyprland': hypr, 'kwin': parent, 'pci': PCI,
              'kwin_gpu_ownership_verified': bool(parent['selected_gpu_fds']),
              'memory_scope': 'sampled PSS of owned process trees; per-PID graphics memory is not a physical sum',
              'limitations': '10 ms target samples are not an instantaneous peak; instrumentation is not a timing benchmark'}
    sampler = Sampler(session, parent)
    sampler.start()
    try:
        session.hc('eval', lava.monitor_rule(session, mode='1920x1440@60'))
        evidence.until(lambda: (m := session.monitor()) and (m['width'], m['height']) == (1920, 1440), session.hypr)
        configure(session, 'window={enabled=false,movement={enabled=false}},workspace={enabled=false}')
        session.hc('eval', 'hl.animation({leaf="workspacesIn",enabled=false,speed=6,bezier="default"})')
        for number, x, y in ((12, 675, 525), (11, 125, 120)):
            session.hc('dispatch', f'hl.dsp.focus({{workspace="{number}"}})')
            session.move(session.open(f'lava-memory-{number}'), x, y)
        behavior = 'burn_up' if mode == 'burn-up' else 'melt_with_workspace'
        settings = ('workspace={enabled=true,style="lava",options={lava={variant="crust_plates",'
                    + 'window_behavior=' + json.dumps(behavior) + '}}')
        if route == 'package':
            settings += (',effect=' + json.dumps(str(manifest)) + ',effect_duration=600,effect_parameters='
                         + json.dumps(json.dumps({'variant': lava.VARIANTS.index('crust_plates')})))
        session.hc('eval', 'hl.animation({leaf="workspacesIn",enabled=true,speed=6,bezier="default"})')
        configure(session, settings + '}')
        sampler.phase = 'configured'
        time.sleep(.05)
        result['configuration_before_dispatch'] = lava.configuration_receipt(session)
        selected = result['configuration_before_dispatch']['options']['plugin:hyprimate:workspace:effect'].get('str', '')
        if selected != (str(manifest) if route == 'package' else ''):
            raise RuntimeError('unexpected workspace effect selection')
        style = 'shader' if route == 'package' else 'lava'
        result['turns'] = []
        for phase, destination in (('warmup-out', 12), ('warmup-back', 11),
                                   ('turn-out', 12), ('turn-back', 11)):
            sampler.phase = phase
            receipt = lava.turn(session, destination, style=style, settle=.9)
            if receipt['active_after'] != destination or receipt['route_frames'] <= 0:
                raise RuntimeError(f'route did not draw and land: {phase}: {receipt}')
            result['turns'].append({'phase': phase, **receipt})
        sampler.phase = 'settled'
        time.sleep(.2)
    finally:
        sampler.stop()
    result['samples'] = str(sampler.path)
    result['sampled_maxima_by_phase'] = summarize_samples(sampler.path, (session.hypr_pid, parent['pid']))
    result['status'] = 'observed'
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--plugin', type=Path, required=True)
    parser.add_argument('--native-plugin', type=Path, required=True)
    parser.add_argument('--private-lib', type=Path, required=True)
    parser.add_argument('--mode', choices=('melt', 'burn-up'), required=True)
    args = parser.parse_args()
    package = args.plugin.resolve(strict=True)
    native = args.native_plugin.resolve(strict=True)
    manifest = (evidence.ROOT / 'effects' / 'lava' / (args.mode + '.json')).resolve(strict=True)
    out = args.output.resolve()
    results = []
    for index, route in enumerate(('native', 'package', 'native', 'package'), 1):
        plugin = native if route == 'native' else package
        folder = out / f'{index}-{route}'
        result = smoke_gpu_session.session_run(folder, plugin,
            lambda session: run_trial(session, manifest, route, args.mode),
            private_lib=args.private_lib, child_env={}, pci=PCI)
        result.update(plugin_sha256=evidence.construction.digest(plugin),
                      manifest_sha256=evidence.construction.digest(manifest))
        evidence.save(folder / 'observations.json', result)
        results.append(result)
    evidence.save(out / 'observations.json', {'mode': args.mode, 'trials': results,
        'interpretation': 'diagnostic sampled maxima only; no physical scanout, instantaneous peak, or performance claim'})


if __name__ == '__main__':
    main()
