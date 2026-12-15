#!/usr/bin/env python3
"""Generate the deterministic parameter index header of a manifest v2 package.

Global `parameter(index, ptr)` indices are ascending manifest parameter names,
regardless of JSON order. This tool sorts the manifest's parameter names, maps
each name to a C++ identifier, and writes one `constexpr unsigned` per
parameter at its sorted position. Two names mapping to the same identifier are
a hard error. Output is byte-stable for a given manifest, so repeated runs and
different checkouts agree.

Packages whose guests keep additional named index banks for a CPU entry (or a
capture projection) can ask for extra alias groups under their own prefixes,
and for plain `#define NAME 1` macros emitted after the global indices.
"""
import argparse
import json
import re
import sys
from pathlib import Path

IDENTIFIER = re.compile(r'[A-Za-z_][A-Za-z0-9_]*\Z')


def unique_pairs(pairs):
    """Reject duplicate JSON keys anywhere in the document, as the runtime does."""
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f'duplicate JSON key: {key}')
        result[key] = value
    return result


def escape_dep_path(path):
    """GCC depfile escaping for make-style parsers."""
    return re.sub(r'[ \\:]', lambda match: '\\' + match.group(0), str(path))


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('manifest', type=Path, help='manifest v2 effect.json')
    parser.add_argument('--output', type=Path, required=True, help='generated C++ header path')
    parser.add_argument('--prefix', default='PARAM_', help='identifier prefix (default: PARAM_)')
    parser.add_argument('--define', action='append', default=[], metavar='NAME',
                        help='also emit `#define NAME 1` after the global indices (repeatable)')
    parser.add_argument('--alias-group', action='append', default=[],
                        metavar='PREFIX=SOURCE(+SOURCE)*',
                        help='also emit PREFIX_<PARAMETER> indices for the named manifest '
                             'sources in source order (repeatable); a source is a CPU pass '
                             'name, @capture_model or @capture_history. Naming a pass '
                             'replaces its default PASS_ entries')
    parser.add_argument('--depfile', type=Path,
                        help='also write a GCC depfile recording the manifest as the header input')
    parser.add_argument('--check', action='store_true',
                        help='verify the existing output is current instead of writing it')
    args = parser.parse_args()

    document = json.loads(args.manifest.read_text(), object_pairs_hook=unique_pairs)
    parameters = document.get('parameters', {})
    if not isinstance(parameters, dict):
        raise ValueError('manifest parameters must be an object')
    names = sorted(parameters)

    seen = {}
    entries = []
    for index, name in enumerate(names):
        ident = args.prefix + re.sub(r'[^A-Za-z0-9]', '_', name).upper()
        if not IDENTIFIER.fullmatch(ident):
            raise ValueError(f'parameter "{name}" maps to invalid C++ identifier "{ident}"')
        if ident in seen:
            raise ValueError(
                f'parameters "{seen[ident]}" and "{name}" collide on identifier "{ident}"')
        seen[ident] = name
        entries.append((ident, index))

    passes = document.get('passes', [])
    groups = []
    referenced_passes = set()
    for group in args.alias_group:
        prefix, sep, sources = group.partition('=')
        if not sep or not IDENTIFIER.fullmatch(prefix):
            raise ValueError(
                f'invalid alias group {group!r}; expected PREFIX=SOURCE(+SOURCE)*')
        group_names = []
        for source in sources.split('+'):
            if source in ('@capture_model', '@capture_history'):
                capture = document.get('window_lifecycle', {}).get('capture_projection', {})
                key = ('model_parameters' if source == '@capture_model'
                       else 'history_parameters')
                if key not in capture:
                    raise ValueError(
                        f'alias group {group!r} needs a capture_projection {key} list')
                group_names += capture[key]
            else:
                match = next((p for p in passes if p.get('name') == source), None)
                if match is None or 'parameters' not in match:
                    raise ValueError(f'alias group {group!r} names unknown CPU pass {source!r}')
                referenced_passes.add(source)
                group_names += match['parameters']
        groups.append((prefix, group_names))

    # A CPU pass sees the named subset in manifest list order, not the global bank.
    local_entries = []
    for effect_pass in passes:
        if 'parameters' not in effect_pass or effect_pass['name'] in referenced_passes:
            continue
        pass_name = effect_pass['name']
        prefix = 'PASS_' + re.sub(r'[^A-Za-z0-9]', '_', pass_name).upper() + '_'
        local_names = effect_pass['parameters']
        for index, name in enumerate(local_names):
            ident = prefix + re.sub(r'[^A-Za-z0-9]', '_', name).upper()
            if ident in seen or name not in parameters:
                raise ValueError(f'invalid or duplicate CPU parameter {name!r} in {pass_name!r}')
            seen[ident] = name
            local_entries.append((ident, index))
        count = prefix + 'PARAMETER_COUNT'
        if count in seen:
            raise ValueError(f'CPU parameter name conflicts with {count}')
        seen[count] = pass_name
        local_entries.append((count, len(local_names)))

    for prefix, group_names in groups:
        for index, name in enumerate(group_names):
            ident = prefix + '_' + re.sub(r'[^A-Za-z0-9]', '_', name).upper()
            if ident in seen or name not in parameters:
                raise ValueError(f'invalid or duplicate alias parameter {name!r} in {prefix!r}')
            seen[ident] = name
            local_entries.append((ident, index))

    defines = []
    for define in args.define:
        if not IDENTIFIER.fullmatch(define) or define in defines:
            raise ValueError(f'invalid or duplicate --define {define!r}')
        defines.append(define)

    lines = ['// Generated by tools/generate_parameter_indices.py from the manifest parameters;',
             '// global parameter indices ascend by name. Do not edit.',
             '#pragma once', '']
    lines += [f'constexpr unsigned {ident} = {index};' for ident, index in entries]
    lines += [f'#define {define} 1' for define in defines]
    lines += [f'constexpr unsigned {ident} = {index};' for ident, index in local_entries]
    content = '\n'.join(lines) + '\n'

    if args.check:
        if not args.output.is_file() or args.output.read_text() != content:
            print(f'{args.output} is stale; regenerate it', file=sys.stderr)
            return 1
        return 0
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(content)
    if args.depfile:
        args.depfile.parent.mkdir(parents=True, exist_ok=True)
        args.depfile.write_text(f'{escape_dep_path(args.output)}: {escape_dep_path(args.manifest)}\n')
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (OSError, ValueError, KeyError, TypeError) as error:
        print(f'error: {error}', file=sys.stderr)
        sys.exit(1)
