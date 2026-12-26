#!/usr/bin/env python3
"""Generate configuration headers, the nested Lua example and the configuration reference from config/settings.json.

The header holds the settings handles (SConfigValues), their registration, the typed configuration tree (SConfig)
and readConfig(), which clamps every float to its schema range and maps every string choice to an enum class.
Open and close share one STransitionConfig shape; direction-only settings occupy the shared fields of the
direction that owns them and keep their zero value in the other direction.
Registration is emitted in schema order through one shared validator helper.
"""
import argparse
import json
import math
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BEGIN = '<!-- BEGIN GENERATED CONFIGURATION -->'
END = '<!-- END GENERATED CONFIGURATION -->'
STYLE_BEGIN = '<!-- BEGIN GENERATED OPTIONS -->'
STYLE_END = '<!-- END GENERATED OPTIONS -->'
LUA_BEGIN = '-- BEGIN GENERATED PLUGIN CONFIG'
LUA_END = '-- END GENERATED PLUGIN CONFIG'
KEY_PREFIX = 'plugin:hyprimate:'
KINDS = {'boolean': 'CBoolValue', 'int': 'CIntValue', 'float': 'CFloatValue', 'string': 'CStringValue',
         'set': 'CStringValue', 'color': 'CColorValue'}
CTYPES = {'boolean': 'bool', 'int': 'int', 'float': 'double', 'color': 'std::uint32_t'}
SEGMENT = re.compile(r'[a-z][a-z0-9_]*\Z')
MEMBER = re.compile(r'm_[A-Za-z][A-Za-z0-9]*\Z')
COLOR = re.compile(r'0x[0-9a-fA-F]{8}\Z')
TRANSITIONS = ('open', 'close')
DIRECTIONS = (*TRANSITIONS, 'movement')
# Setting names that cannot be C++ field names; the field gets a trailing underscore.
CPP_KEYWORDS = frozenset(('auto', 'char', 'class', 'default', 'double', 'float', 'int', 'long', 'short', 'static', 'switch'))
# The style that selects no effect; it has no options, page or implementation.
NO_STYLE = 'none'


def literal(value):
    if isinstance(value, bool):
        return 'true' if value else 'false'
    if isinstance(value, str):
        return '"' + value.replace('\\', '\\\\').replace('"', '\\"') + '"'
    return str(value)


def float_literal(value):
    text = str(value)
    return (text if '.' in text or 'e' in text.lower() else text + '.0') + 'F'


def pascal(text):
    return ''.join(part[:1].upper() + part[1:] for part in text.split('_'))


def camel(text):
    name = pascal(text)
    name = name[:1].lower() + name[1:]
    return name + '_' if name in CPP_KEYWORDS else name


def key(item):
    return KEY_PREFIX + item['path'].replace('.', ':')


def style_title(style):
    return style.replace('_', ' ').title()


def derived_styles(settings, root):
    selector = next((item for item in settings if item['path'] == f'{root}.style'), None)
    if selector is not None and 'choices' in selector:
        return [style for style in selector['choices'] if style != NO_STYLE]
    styles = []
    for item in settings:
        parts = item['path'].split('.')
        style = None
        if parts[0] == root and len(parts) >= 3 and parts[1] == 'options':
            style = parts[2]
        elif root == 'window' and len(parts) >= 5 and parts[1] in DIRECTIONS and parts[2] == 'options':
            style = parts[3]
        if style and style not in styles:
            styles.append(style)
    return styles


def work_in_progress_styles(settings):
    styles = []
    for item in settings:
        for style in item.get('work_in_progress', []):
            if style not in styles:
                styles.append(style)
    return styles


def wiki_style_pages(settings):
    pages = {}
    for kind, root in (('window', 'window'), ('workspace', 'workspace')):
        for style in derived_styles(settings, root):
            pages[f"{style_title(style).replace(' ', '-')}.md"] = (kind, style)
    return pages


def is_number(value):
    return isinstance(value, (int, float)) and not isinstance(value, bool) and math.isfinite(value)


def validate(settings):
    if not isinstance(settings, list) or not settings:
        raise ValueError('schema must be a non-empty list')
    paths, members = set(), set()
    for item in settings:
        path, kind = item['path'], item['type']
        if not all(SEGMENT.match(part) for part in path.split('.')):
            raise ValueError(f'invalid setting path {path!r}')
        if 'inherit' in item:
            parts = path.split('.')
            if (not isinstance(item['inherit'], bool) or len(parts) < 5
                    or parts[0] != 'window' or parts[1] not in ('open', 'close', 'movement') or parts[2] != 'options'):
                raise ValueError(f'{path}: inherit must be boolean on an animation style option')
        if path in paths:
            raise ValueError(f'duplicate setting path {path!r}')
        if not isinstance(item['description'], str) or not item['description'].strip():
            raise ValueError(f'{path}: description must be non-empty text')
        paths.add(path)
        member = item['member']
        if not MEMBER.match(member) or member in members:
            raise ValueError(f'{path}: invalid or duplicate member {member!r}')
        if kind not in KINDS:
            raise ValueError(f'{path}: unsupported type {kind!r}')
        default = item['default']
        if kind == 'boolean' and not isinstance(default, bool):
            raise ValueError(f'{path}: boolean default must be true or false')
        if kind == 'int':
            low, high = item['min'], item['max']
            if not all(type(value) is int for value in (low, high, default)) or not low <= default <= high:
                raise ValueError(f'{path}: int default must lie within integer min..max')
        if kind == 'float':
            low = item['min']
            if (not is_number(low) or not is_number(default) or default < low
                    or ('max' in item and (not is_number(item['max']) or default > item['max']))):
                raise ValueError(f'{path}: float default must lie within the finite schema bounds')
        if kind == 'string' and 'choices' in item:
            choices = item['choices']
            if not isinstance(choices, list) or not choices or not all(isinstance(c, str) for c in choices) or default not in choices:
                raise ValueError(f'{path}: string default must be one of the non-empty string choices')
        elif kind == 'string' and not isinstance(default, str):
            raise ValueError(f'{path}: string default must be text')
        if 'internal_choices' in item:
            internal = item['internal_choices']
            if (kind != 'string' or 'choices' not in item or not isinstance(internal, list)
                    or not internal or not all(isinstance(c, str) and SEGMENT.fullmatch(c) for c in internal)
                    or len(set(internal)) != len(internal) or set(internal) & set(item['choices'])):
                raise ValueError(f'{path}: internal_choices must be distinct private string enum names')
        if 'work_in_progress' in item:
            wip = item['work_in_progress']
            if (kind != 'string' or 'choices' not in item or not isinstance(wip, list)
                    or not all(isinstance(c, str) for c in wip) or len(set(wip)) != len(wip)
                    or not set(wip) <= set(item['choices'])):
                raise ValueError(f'{path}: work_in_progress must be distinct names chosen from choices')
        if kind == 'set':
            choices, all_keyword = item['choices'], item['all']
            if (not isinstance(choices, list) or not 1 <= len(choices) <= 8
                    or not all(isinstance(c, str) and SEGMENT.fullmatch(c) for c in choices)
                    or len(set(choices)) != len(choices)):
                raise ValueError(f'{path}: set choices must be 1..8 distinct valid names')
            if not isinstance(all_keyword, str) or not SEGMENT.fullmatch(all_keyword) or all_keyword in choices:
                raise ValueError(f'{path}: set all must be a distinct valid name')
            if not isinstance(default, str) or not all(token.strip(' \t') in choices + [all_keyword]
                                                       for token in default.split(',')):
                raise ValueError(f'{path}: set default must be a comma-separated list of the choices')
        if kind == 'color' and not (isinstance(default, str) and COLOR.match(default)):
            raise ValueError(f'{path}: color default must be 0x followed by eight hex digits')
        members.add(member)
    by_path = {item['path']: item for item in settings}
    for item in settings:
        if 'fallback' not in item:
            continue
        parts = item['path'].split('.')
        fallback = by_path.get(item['fallback'])
        if (len(parts) != 5 or parts[:1] != ['window'] or parts[1] not in TRANSITIONS
                or parts[2] != 'options' or not item.get('inherit', True)
                or fallback is None or fallback['type'] != item['type']
                or not fallback['path'].startswith(f'window.options.{parts[3]}.')
                or 'fallback' in fallback):
            raise ValueError(f'{item["path"]}: fallback must name a same-type shared style setting on an inherited transition option')
    for path in paths:
        parts = path.split('.')
        for depth in range(1, len(parts)):
            if '.'.join(parts[:depth]) in paths:
                raise ValueError(f'{path!r} conflicts with a setting at {".".join(parts[:depth])!r}')
    enums(settings)

def expanded_settings(settings):
    """Derive shared style keys and swarm overrides from the canonical animation settings."""
    if not any(item.get('style_options_inherit') for item in settings):
        return settings
    globals_by_path = {item['path']: item for item in settings if item['path'].startswith('window.options.')}
    generated_globals = []
    for item in settings:
        parts = item['path'].split('.')
        if (len(parts) < 5 or parts[0] != 'window' or parts[1] not in ('open', 'close', 'movement')
                or parts[2] != 'options' or not item.get('inherit', True)):
            continue
        path = '.'.join(('window', 'options', *parts[3:]))
        if path not in globals_by_path:
            shared = dict(item, path=path, member='m_global' + ''.join(pascal(part) for part in parts[3:]),
                          optional=True, description=f'Shared {parts[3]} {" ".join(parts[4:]).replace("_", " ")} setting.')
            shared.pop('fallback', None)
            globals_by_path[path] = shared
            generated_globals.append(shared)
        shared = globals_by_path[path]
        if item['type'] in ('int', 'float'):
            shared['min'] = min(shared['min'], item['min'])
            if 'max' in shared and 'max' in item:
                shared['max'] = max(shared['max'], item['max'])
            else:
                shared.pop('max', None)

    swarm_overrides = []
    for transition in ('movement', 'open', 'close'):
        for item in settings:
            if not item['path'].startswith('window.options.swarm.'):
                continue
            leaf = item['path'].split('.')[-1]
            swarm_overrides.append(dict(item, path=f'window.{transition}.options.swarm.{leaf}',
                                        member='m_' + transition + 'Swarm' + pascal(leaf),
                                        optional=True, inherited=True))

    result = []
    for item in settings:
        parts = item['path'].split('.')
        if (len(parts) >= 5 and parts[0] == 'window' and parts[1] in ('open', 'close', 'movement')
                and parts[2] == 'options' and item.get('inherit', True)):
            item = dict(item, optional=True, inherited=True)
        result.append(item)
    return generated_globals + result + swarm_overrides


class _Node(dict):
    """Interior table of the nested Lua configuration tree; leaves are schema items."""


def tree(settings):
    root = _Node()
    for item in settings:
        *parents, leaf = item['path'].split('.')
        node = root
        for name in parents:
            node = node.setdefault(name, _Node())
        node[leaf] = item
    return root


def lua_fields(node, depth, comment=lambda item: False):
    pad = '    ' * depth
    lines = []
    for name, child in node.items():
        if isinstance(child, _Node):
            lines.append(f'{pad}{name} = {{')
            lines.extend(lua_fields(child, depth + 1, comment))
            lines.append(f'{pad}}},')
        else:
            value = child['default'] if child['type'] == 'color' else literal(child['default'])
            lines.append(f'{pad}{"-- " if comment(child) else ""}{name} = {value},')
    return lines


def lua_config(settings):
    body = lua_fields(tree([item for item in settings if not item.get('optional')]), 3)
    return '\n'.join(['hl.config({', '    decoration = { wobble = { enabled = false } },', '    plugin = {',
                      '        ["hyprimate"] = {', *body, '        },', '    },', '})'])


def config_segments(item):
    """Group window options by Style, and retain other root names."""
    parts = item['path'].split('.')
    if parts[0] != 'window':
        return [part for part in parts if part != 'options']
    parts = [part for part in parts[1:] if part != 'options']
    if len(parts) >= 3 and parts[0] in DIRECTIONS:
        return [parts[1], parts[0], *parts[2:]]
    if len(parts) == 2 and parts[0] not in DIRECTIONS:
        return [parts[0], 'shared', parts[1]]
    return parts


def enum_name(item):
    parts = item['path'].split('.')
    if parts == ['workspace', 'style']:
        return 'WorkspaceStyle'
    if parts == ['window', 'style']:
        return 'Style'
    if 'options' in parts:
        return ''.join(pascal(part) for part in parts[parts.index('options') + 1:])
    return pascal(parts[-1])


def _parse_name(item):
    return 'parse_' + re.sub(r'(?<!^)(?=[A-Z])', '_', enum_name(item)).lower()


def enums(settings):
    found = {}
    for item in settings:
        if item['type'] not in ('string', 'set') or (item['type'] == 'string' and 'choices' not in item):
            continue
        name = enum_name(item)
        if name in found and (found[name]['type'] != item['type'] or found[name]['choices'] != item['choices']
                              or found[name].get('internal_choices') != item.get('internal_choices')
                              or (item['type'] == 'set' and found[name]['all'] != item['all'])):
            raise ValueError(f'{item["path"]}: enum {name} is already declared with other choices or type')
        found.setdefault(name, item)
    return found


def type_name(segments):
    if not segments:
        return 'SConfig'
    if segments[0] in TRANSITIONS:
        return 'STransitionConfig'
    if segments[0] == 'movement':
        return 'SMovement'
    style = 'S' + pascal(segments[0])
    if len(segments) == 1:
        return style + 'Settings'
    # Open and close share one shape per Style.
    return style + ('Transition' if segments[1] in TRANSITIONS else
                    ''.join(pascal(part) for part in segments[1:]))


def struct_types(settings):
    """type name -> ordered {field: (kind, type)}; each Style's open and close merge into one shape."""
    types = {}
    for item in settings:
        segments = config_segments(item)
        for depth in range(len(segments)):
            fields = types.setdefault(type_name(segments[:depth]), {})
            field = segments[depth]
            if depth == len(segments) - 1:
                typ = (enum_name(item) if item['type'] == 'string' and 'choices' in item else
                       'std::string' if item['type'] == 'string' else
                       f'Flags<{enum_name(item)}>' if item['type'] == 'set' else CTYPES[item['type']])
                fields[field] = ('leaf', typ)
            else:
                fields[field] = ('node', type_name(segments[:depth + 1]))
    return types


def emit_struct(types, name, emitted, out):
    if name in emitted:
        return
    emitted.add(name)
    for kind, typ in types[name].values():
        if kind == 'node':
            emit_struct(types, typ, emitted, out)
    out.append(f'struct {name} {{')
    for field, (kind, typ) in types[name].items():
        initializer = '' if typ == 'std::string' else '{}'
        out.append(f'    {typ} {camel(field)}{initializer};')
    # A Style re-prepares its model parameters only when its settings compare unequal.
    out.append(f'    bool operator==(const {name} &) const = default;')
    out.append('};')
    out.append('')


def settings_header(settings):
    out = ['// Generated from config/settings.json; do not edit.', '#pragma once', '',
           '#include <array>', '#include <cstdint>', '#include <string>', '',
           'namespace hyprimate::config {', '']
    enum_items = enums(settings)
    if any(item['type'] == 'set' for item in enum_items.values()):
        out.append('template <class E> struct Flags {')
        out.append('    std::uint8_t bits = 0;')
        out.append('    [[nodiscard]] constexpr bool has(E value) const noexcept { return (bits & static_cast<std::uint8_t>(value)) != 0; }')
        out.append('    constexpr bool operator==(const Flags &) const = default;')
        out.append('};')
        out.append('')
    for name, item in enum_items.items():
        choices = (', '.join(f'{pascal(c)} = {1 << i}' for i, c in enumerate(item['choices']))
                   if item['type'] == 'set' else
                   ', '.join(pascal(c) for c in item['choices'] + item.get('internal_choices', [])))
        out.append(f'enum class {name} : std::uint8_t {{ {choices} }};')
        if item['path'] in ('window.style', 'workspace.style'):
            array_name = item['path'].split('.')[0].upper() + '_STYLES'
            values = ', '.join(f'{name}::{pascal(choice)}' for choice in item['choices'] if choice != NO_STYLE)
            out.append(f'inline constexpr std::array {array_name}{{{values}}};')
    out.append('')
    types = struct_types(settings)
    emitted = set()
    emit_struct(types, 'SConfig', emitted, out)
    out.append('} // namespace hyprimate::config')
    return '\n'.join(out) + '\n'


def parse_header(settings):
    """Generate compositor-independent clamping, enum/set parsing, and schema inheritance resolution."""
    out = ['// Generated from config/settings.json; do not edit.', '#pragma once', '',
           '#include <algorithm>', '#include <array>', '#include <cmath>', '#include <optional>',
           '#include <string>', '#include <string_view>', '#include <utility>', '',
           '#include "config_settings_generated.hpp"', '', 'namespace hyprimate::config {', '']
    enum_items = enums(settings)
    out.append('namespace detail {')
    out.append('template <class Value>')
    out.append('inline decltype(auto) read_value(const Value& entry) {')
    out.append('    if constexpr (requires { entry->value(); }) {')
    out.append('        return entry->value();')
    out.append('    } else if constexpr (requires { entry.value(); }) {')
    out.append('        return entry.value();')
    out.append('    } else {')
    out.append('        return (entry);')
    out.append('    }')
    out.append('}')
    out.append('')
    out.append('template <class Flag>')
    out.append('inline bool was_set(const Flag& flag) {')
    out.append('    if constexpr (requires { flag.setByUser(); }) {')
    out.append('        return flag.setByUser();')
    out.append('    } else {')
    out.append('        return static_cast<bool>(flag);')
    out.append('    }')
    out.append('}')
    out.append('')
    out.append('// Non-finite values read as the schema minimum, which turns a strength or drain off.')
    out.append('inline double clamp_float(float value, double low, double high) noexcept {')
    out.append('    return std::isfinite(value) ? std::clamp(static_cast<double>(value), low, high) : low;')
    out.append('}')
    out.append('')
    out.append('inline double clamp_float(float value, double low) noexcept {')
    out.append('    return std::isfinite(value) ? std::max(static_cast<double>(value), low) : low;')
    out.append('}')
    out.append('')
    out.append('inline int clamp_int(long long value, long long low, long long high) noexcept {')
    out.append('    return static_cast<int>(std::clamp(value, low, high));')
    out.append('}')
    out.append('')
    has_choice_enums = any(item['type'] == 'string' for item in enum_items.values())
    has_set_enums = any(item['type'] == 'set' for item in enum_items.values())
    if has_choice_enums:
        out.extend('''template <class E, std::size_t Size>
inline E parse_choice(const std::string& text, const std::array<std::pair<std::string_view, E>, Size>& choices, E fallback) noexcept {
    for (const auto& [name, value] : choices) {
        if (text == name) {
            return value;
        }
    }
    return fallback;
}
'''.splitlines())
        out.append('')
    if has_set_enums:
        out.extend('''template <class E>
inline std::optional<Flags<E>> parse_set_flags(const std::string& text, std::string_view all_keyword, std::uint8_t all_bits,
    const std::pair<std::string_view, std::uint8_t>* choices, std::size_t count) noexcept {
    Flags<E> result;
    std::size_t start = 0;
    while (true) {
        const auto END = text.find(',', start);
        const auto FIRST = text.find_first_not_of(" \\t", start);
        if (FIRST == std::string::npos || (END != std::string::npos && FIRST >= END)) {
            return std::nullopt;
        }
        const auto LAST = text.find_last_not_of(" \\t", END == std::string::npos ? END : END - 1);
        const auto LENGTH = (LAST - FIRST) + 1;
        const std::string_view token{text.data() + FIRST, LENGTH};
        if (token == all_keyword) {
            result.bits = all_bits;
        } else {
            bool found = false;
            for (std::size_t i = 0; i < count; ++i) {
                if (token == choices[i].first) {
                    result.bits = static_cast<std::uint8_t>(result.bits | choices[i].second);
                    found = true;
                    break;
                }
            }
            if (!found) {
                return std::nullopt;
            }
        }
        if (END == std::string::npos) {
            break;
        }
        start = END + 1;
    }
    return result;
}
'''.splitlines())
        out.append('')
    for name, item in enum_items.items():
        if item['type'] == 'set':
            pairs = ', '.join(f'{{{literal(choice)}, {1 << i}U}}' for i, choice in enumerate(item['choices']))
            out.append(f'inline std::optional<Flags<{name}>> {_parse_name(item)}(const std::string& text) noexcept {{')
            out.append(f'    constexpr std::array<std::pair<std::string_view, std::uint8_t>, {len(item["choices"])}> CHOICES{{' + '{' + pairs + '}};')
            out.append(f'    return parse_set_flags<{name}>(text, {literal(item["all"])}, {(1 << len(item["choices"])) - 1}U, CHOICES.data(), CHOICES.size());')
            out.append('}')
            out.append('')
            continue
        pairs = ', '.join(f'{{{literal(choice)}, {name}::{pascal(choice)}}}' for choice in item['choices'])
        out.append(f'inline {name} {_parse_name(item)}(const std::string& text) noexcept {{')
        out.append(f'    constexpr std::array<std::pair<std::string_view, {name}>, {len(item["choices"])}> CHOICES{{' + '{' + pairs + '}};')
        out.append(f'    return parse_choice(text, CHOICES, {name}::{pascal(item["default"])});')
        out.append('}')
        out.append('')
    out.append('} // namespace detail')
    out.append('')
    out.append('// NOLINTNEXTLINE(readability-function-cognitive-complexity): Schema-generated reads include per-setting inheritance decisions.')
    out.append('template <class Values>')
    out.append('inline SConfig resolveConfig(const Values& values) {')
    out.append('    SConfig config;')
    by_path = {item['path']: item for item in settings}
    for item in settings:
        target = 'config.' + '.'.join(camel(s) for s in config_segments(item))
        source = f'detail::read_value(values.{item["member"]})'
        if item.get('inherited'):
            parts = item['path'].split('.')
            shared = by_path['.'.join(('window', 'options', *parts[3:]))]
            shared_source = f'detail::read_value(values.{shared["member"]})'
            if shared.get('optional'):
                source = (f'(detail::was_set(values.{item["member"]}Set) || '
                          f'!detail::was_set(values.{shared["member"]}Set) ? {source} : {shared_source})')
            else:
                source = f'(detail::was_set(values.{item["member"]}Set) ? {source} : {shared_source})'
            if 'fallback' in item:
                fallback = by_path[item['fallback']]
                # Explicit legacy animation/shared values retain priority. An unset
                # new material key must not change the historical transition default.
                source = (f'(!detail::was_set(values.{item["member"]}Set) && '
                          f'!detail::was_set(values.{shared["member"]}Set) && '
                          f'detail::was_set(values.{fallback["member"]}Set) ? '
                          f'detail::read_value(values.{fallback["member"]}) : {source})')
        if item['type'] == 'int':
            value = f'detail::clamp_int({source}, {item["min"]}, {item["max"]})'
        elif item['type'] == 'set':
            tokens = [token.strip(' \t') for token in item['default'].split(',')]
            bits = ((1 << len(item['choices'])) - 1 if item['all'] in tokens else
                    sum(1 << i for i, choice in enumerate(item['choices']) if choice in tokens))
            value = f'detail::{_parse_name(item)}({source}).value_or(Flags<{enum_name(item)}>{{{bits}}})'
        elif item['type'] == 'float':
            bounds = ', '.join(float_literal(item[bound]) for bound in ('min', 'max') if bound in item)
            value = f'detail::clamp_float({source}, {bounds})'
            if item.get('natural_timing') and item.get('inherited'):
                # Native settings are nonnegative. The model's -1 is only reachable when
                # neither registered key was set, not by entering an out-of-range value.
                value = (f'(detail::was_set(values.{item["member"]}Set) || '
                         f'detail::was_set(values.{shared["member"]}Set) ? {value} : -1.0)')
        elif item['type'] == 'string' and 'choices' in item:
            value = f'detail::{_parse_name(item)}({source})'
        elif item['type'] == 'color':
            value = f'static_cast<std::uint32_t>({source})'
        else:
            value = source
        out.append(f'    {target} = {value};')
    out.append('    return config;')
    out.append('}')
    out.append('')
    out.append('} // namespace hyprimate::config')
    return '\n'.join(out) + '\n'


SET_STORAGE = {'boolean': 'BOOL', 'int': 'INTEGER', 'float': 'FLOAT',
               'string': 'STRING', 'set': 'STRING', 'color': 'INTEGER'}


def tracked_settings(settings):
    fallback_paths = {item['fallback'] for item in settings if 'fallback' in item}
    return {item['member'] for item in settings if item.get('optional') or item['path'] in fallback_paths or '.options.' in item['path']}


def config_header(settings):
    """Generate the Hyprland value handles and configuration API declarations."""
    out = ['// Generated from config/settings.json; do not edit.', '#pragma once', '',
           '#include <cstdint>', '#include <functional>', '#include <string>', '#include <string_view>',
           '#include <variant>', '#include "config_parse_generated.hpp"', '', 'namespace hyprimate::config {', '',
           'struct SConfigValues {']
    tracked = tracked_settings(settings)
    for item in settings:
        member, kind = item['member'], item['type']
        out.append(f'    SP<Config::Values::{KINDS[kind]}> {member};')
        if member in tracked:
            out.append(f'    CConfigValue<Config::{SET_STORAGE[kind]}> {member}Set;')
    out.extend(['};', '', 'void registerConfigValues(HANDLE handle, SConfigValues& values);',
                '', 'inline SConfig readConfig(const SConfigValues& values) {',
                '    return resolveConfig(values);', '}', '',
                'using EffectOptionValue = std::variant<bool, std::int64_t, double, std::string>;',
                '// Calls visit for each effect option the user set, named as in config/settings.json.',
                'void visitEffectOptions(const SConfigValues& values,',
                '    const std::function<void(std::string_view, EffectOptionValue)>& visit);',
                '', '} // namespace hyprimate::config'])
    return '\n'.join(out) + '\n'


def config_implementation(settings, header_name='hyprland_config_generated.hpp'):
    """Generate one ordered registration table and a common factory loop."""
    out = ['// Generated from config/settings.json; do not edit.',
           '#include <algorithm>', '#include <array>', '#include <expected>', '#include <ranges>', '#include <span>',
           '#include <stdexcept>', '#include <string>', '#include <string_view>', '#include <type_traits>',
           '#include <utility>', '#include <variant>', '',
           '#ifndef HYPRIMATE_CONFIG_FAKE_HOST',
           '#include <hyprland/src/config/ConfigValue.hpp>',
           '#include <hyprland/src/config/values/types/BoolValue.hpp>',
           '#include <hyprland/src/config/values/types/ColorValue.hpp>',
           '#include <hyprland/src/config/values/types/FloatValue.hpp>',
           '#include <hyprland/src/config/values/types/IntValue.hpp>',
           '#include <hyprland/src/config/values/types/StringValue.hpp>',
           '#include <hyprland/src/plugins/PluginAPI.hpp>', '#endif', '',
           f'#include "{header_name}"', '', 'namespace hyprimate::config {', 'namespace {']
    out.append('// One validator for every enumerated string and comma-separated set value.')
    out.append('inline std::expected<void, std::string> validate_config_value(const Config::STRING& value, std::string_view key,')
    out.append('    std::span<const std::string_view> choices, bool comma_separated) {')
    out.append('    bool valid = false;')
    out.append('    if (!comma_separated) {')
    out.append('        valid = std::ranges::contains(choices, std::string_view(value));')
    out.append('    } else {')
    out.append('        valid = true;')
    out.append('        std::size_t start = 0;')
    out.append('        while (valid) {')
    out.append("            const auto end = value.find(',', start);")
    out.append('            const auto first = value.find_first_not_of(" \\t", start);')
    out.append('            if (first == std::string::npos || (end != std::string::npos && first >= end)) {')
    out.append('                valid = false;')
    out.append('                break;')
    out.append('            }')
    out.append('            const auto last = value.find_last_not_of(" \\t", end == std::string::npos ? end : end - 1);')
    out.append('            const std::string_view token = std::string_view(value).substr(first, last - first + 1);')
    out.append('            if (!std::ranges::contains(choices, token)) {')
    out.append('                valid = false;')
    out.append('            }')
    out.append('            if (end == std::string::npos) {')
    out.append('                break;')
    out.append('            }')
    out.append('            start = end + 1;')
    out.append('        }')
    out.append('    }')
    out.append('    if (valid) {')
    out.append('        return {};')
    out.append('    }')
    out.append('    std::string error{key};')
    out.append('    error += comma_separated ? " must be a comma-separated list of: " : " must be one of: ";')
    out.append('    for (std::size_t i = 0; i < choices.size(); ++i) {')
    out.append('        if (i != 0) {')
    out.append('            error += ", ";')
    out.append('        }')
    out.append('        error += choices[i];')
    out.append('    }')
    out.append('    return std::unexpected(std::move(error));')
    out.append('}')
    out.append('')
    out.extend('''template <class Value, class Default, class Options = std::monostate>
struct Slot {
    using Type = Value;
    SP<Value> SConfigValues::*member;
    Default initial;
    Options options{};
};

struct StringOptions {
    std::span<const std::string_view> choices;
    bool comma_separated = false;
};

using namespace Config::Values;
using Bool = Slot<CBoolValue, Config::BOOL>;
using Int = Slot<CIntValue, Config::INTEGER, SIntValueOptions>;
using Float = Slot<CFloatValue, Config::FLOAT, SFloatValueOptions>;
using String = Slot<CStringValue, const char*, StringOptions>;
using Color = Slot<CColorValue, std::uint32_t>;

struct Registration {
    const char* key;
    const char* description;
    std::variant<Bool, Int, Float, String, Color> slot;
    std::variant<std::monostate,
        CConfigValue<Config::BOOL> SConfigValues::*,
        CConfigValue<Config::INTEGER> SConfigValues::*,
        CConfigValue<Config::FLOAT> SConfigValues::*,
        CConfigValue<Config::STRING> SConfigValues::*> set_flag{};
};
'''.splitlines())
    choices = {}
    for item in settings:
        if 'choices' not in item:
            continue
        allowed = tuple(item['choices']) + ((item['all'],) if item['type'] == 'set' else ())
        if allowed not in choices:
            name = f'CHOICES_{len(choices)}'
            choices[allowed] = name
            values = ', '.join(literal(choice) for choice in allowed)
            out.append(f'constexpr std::array<std::string_view, {len(allowed)}> {name}{{{values}}};')
    out.extend(['', 'constexpr Registration REGISTRATIONS[]{'])
    tracked = tracked_settings(settings)
    for item in settings:
        member, kind = item['member'], item['type']
        default = item['default']
        value = float_literal(default) if kind == 'float' else (default if kind == 'color' else literal(default))
        slot = {'boolean': 'Bool', 'int': 'Int', 'float': 'Float',
                'string': 'String', 'set': 'String', 'color': 'Color'}[kind]
        options = ''
        if kind == 'float':
            bounds = f'.min = {float_literal(item["min"])}'
            if 'max' in item:
                bounds += f', .max = {float_literal(item["max"])}'
            options = f', {{{bounds}}}'
        elif kind == 'int':
            options = f', {{.min = {item["min"]}, .max = {item["max"]}}}'
        elif 'choices' in item:
            allowed = tuple(item['choices']) + ((item['all'],) if kind == 'set' else ())
            options = f', {{{choices[allowed]}, {literal(kind == "set")}}}'
        set_flag = f', &SConfigValues::{member}Set' if member in tracked else ''
        out.append(f'    {{{literal(key(item))}, {literal(item["description"])}, '
                   f'{slot}{{&SConfigValues::{member}, {value}{options}}}{set_flag}}},')
    out.extend('''};
} // namespace

void registerConfigValues(HANDLE handle, SConfigValues& values) {
    for (const auto& entry : REGISTRATIONS) {
        std::visit([&](const auto& slot) {
            using Spec = std::remove_cvref_t<decltype(slot)>;
            using Value = typename Spec::Type;
            auto& value = values.*slot.member;
            if constexpr (std::is_same_v<Spec, String>) {
                SStringValueOptions options{};
                if (!slot.options.choices.empty()) {
                    options.validator = [key = entry.key, rules = slot.options](const Config::STRING& input) {
                        return validate_config_value(input, key, rules.choices, rules.comma_separated);
                    };
                }
                value = makeShared<Value>(entry.key, entry.description, slot.initial, std::move(options));
            } else if constexpr (std::is_same_v<Spec, Float> || std::is_same_v<Spec, Int>) {
                value = makeShared<Value>(entry.key, entry.description, slot.initial, std::remove_cvref_t<decltype(slot.options)>{slot.options});
            } else {
                value = makeShared<Value>(entry.key, entry.description, slot.initial);
            }
        }, entry.slot);
    }
    for (const auto& entry : REGISTRATIONS) {
        if (!std::visit([&](const auto& slot) {
                return HyprlandAPI::addConfigValueV2(handle, values.*slot.member);
            }, entry.slot)) {
            throw std::runtime_error("[hyprimate] failed to register configuration values");
        }
    }
    for (const auto& entry : REGISTRATIONS) {
        std::visit([&](auto flag) {
            if constexpr (!std::is_same_v<decltype(flag), std::monostate>) {
                (values.*flag).bind(entry.key);
            }
        }, entry.set_flag);
    }
}

void visitEffectOptions(const SConfigValues& values,
    const std::function<void(std::string_view, EffectOptionValue)>& visit) {
    for (const auto& entry : REGISTRATIONS) {
        std::string path{entry.key};
        if (path.find(":options:") == std::string::npos) continue;
        const bool set = std::visit([&](auto flag) {
            if constexpr (std::is_same_v<decltype(flag), std::monostate>) return false;
            else return static_cast<bool>((values.*flag).setByUser());
        }, entry.set_flag);
        if (!set) continue;
        path.erase(0, std::string_view("plugin:hyprimate:").size());
        std::ranges::replace(path, ':', '.');
        std::visit([&](const auto& slot) {
            const auto value = (values.*slot.member)->value();
            using Raw = std::remove_cvref_t<decltype(value)>;
            if constexpr (std::is_same_v<Raw, bool>) visit(path, value);
            else if constexpr (std::is_floating_point_v<Raw>) visit(path, static_cast<double>(value));
            else if constexpr (std::is_integral_v<Raw>) visit(path, static_cast<std::int64_t>(value));
            else visit(path, std::string{value});
        }, entry.slot);
    }
}

} // namespace hyprimate::config'''.splitlines())
    return '\n'.join(out) + '\n'


def _doc_helpers(settings):
    overrides = {}
    style_animations = {}
    for item in settings:
        if item.get('inherited'):
            parts = item['path'].split('.')
            shared = '.'.join(('window', 'options', *parts[3:]))
            overrides.setdefault(shared, []).append((parts[1], item))
            style_animations.setdefault(parts[3], set()).add(parts[1])

    animations = (('movement', 'Moving', 'moving'), ('open', 'Opening', 'opening'),
                  ('close', 'Closing', 'closing'))
    order = {name: index for index, (name, _, _) in enumerate(animations)}
    labels = {name: (title, lower) for name, title, lower in animations}
    for values in overrides.values():
        values.sort(key=lambda value: order[value[0]])

    def defaults(item):
        if item.get('natural_timing'):
            return 'automatic'
        values = overrides.get(item['path'], [])
        def render(value):
            return str(value) if item['type'] == 'color' else literal(value)
        if values and len({value['default'] for _, value in values}) > 1:
            return ', '.join(f'{labels[animation][1]} `{render(value["default"])}`'
                             for animation, value in values)
        return f'`{render(values[0][1]["default"] if values else item["default"])}`'

    def values(item):
        kind = item['type']
        if kind in ('int', 'float'):
            return f'{item["min"]}–{item["max"]}' if 'max' in item else f'≥ {item["min"]}'
        if kind == 'boolean':
            return '`true`, `false`'
        if kind == 'color':
            return '`0xAARRGGBB`'
        if kind == 'set':
            choices = ', '.join(f'`{choice}`' for choice in item['choices'])
            return f'comma-separated list of: {choices}; `{item["all"]}` selects every one'
        if 'choices' in item:
            return ', '.join(f'`{choice}`' for choice in item['choices'])
        return 'text'

    wip = set(work_in_progress_styles(settings))

    def wip_note(style):
        if style not in wip:
            return []
        return ['> [!NOTE]', f'> {style_title(style)} is a work in progress. '
                'Its behavior and settings may change.', '']

    def render_table(lines, items, root):
        lines.extend(['| Setting | Default | Values | What it does |', '|---|---|---|---|'])
        for item in items:
            meaning = item['description']
            descriptions = overrides.get(item['path'], [])
            if descriptions:
                groups = {}
                for name, value in descriptions:
                    groups.setdefault(value['description'], []).append(name)
                style = item['path'].split('.')[2]
                if len(groups) == 1 and set(groups[next(iter(groups))]) == style_animations[style]:
                    meaning = next(iter(groups))
                else:
                    segments = []
                    for text, names in groups.items():
                        words = [labels[name][1] for name in names]
                        label = words[0] if len(words) == 1 else ', '.join(words[:-1]) + ' and ' + words[-1]
                        segments.append(f'**{label.capitalize()}:** {text}')
                    meaning = '<br>'.join(segments)
            cells = (f'`{item["path"][len(root) + 1:]}`', defaults(item), values(item), meaning)
            lines.append('| ' + ' | '.join(cell.replace('|', r'\|') for cell in cells) + ' |')
        lines.append('')

    visible = [item for item in settings if not item.get('inherited')]
    return overrides, style_animations, visible, wip_note, render_table


def style_documentation(settings, kind, style, *, include_wip_note=False):
    """Render the generated options block for a single window or workspace style Wiki page."""
    _, style_animations, visible, wip_note, render_table = _doc_helpers(settings)
    lines = []
    if include_wip_note:
        lines.extend(wip_note(style))
    if kind == 'window':
        root = f'window.options.{style}'
        directions = style_animations.get(style, set())
        targets = [f'`window.{name}.options.{style}`' for name in ('open', 'close', 'movement')
                   if name in directions]
        lead = f'Shared by moving, opening and closing: `{root}`.'
        if targets:
            target_text = targets[0] if len(targets) == 1 else ', '.join(targets[:-1]) + ' or ' + targets[-1]
            lead += f' To change a value for one animation only, set it under {target_text}.'
        lines.extend([lead, ''])
        render_table(lines, [item for item in visible if item['path'].startswith(root + '.')], root)
        for name, title in (('open', 'Opening only'), ('close', 'Closing only'),
                            ('movement', 'While moving only')):
            subroot = f'window.{name}.options.{style}'
            items = [item for item in visible if item['path'].startswith(subroot + '.')]
            if items:
                lines.extend([f'**{title}** (`{subroot}`)', ''])
                render_table(lines, items, subroot)
    elif kind == 'workspace':
        root = f'workspace.options.{style}'
        lines.extend([f'Lua table: `{root}`.', ''])
        render_table(lines, [item for item in visible if item['path'].startswith(root + '.')], root)
    else:
        raise ValueError(f'unsupported style kind {kind!r}')
    return '\n'.join(lines).rstrip('\n')


def documentation(settings):
    overrides, style_animations, visible, wip_note, render_table = _doc_helpers(settings)

    def example_comment(child):
        values = overrides.get(child['path'], [])
        return bool(child.get('optional')) and (
            len({v['default'] for _, v in values}) > 1
            or bool(child.get('natural_timing')) or any('fallback' in v for _, v in values))

    example = tree(visible)
    example_lua = '\n'.join(['hl.config({', '    decoration = { wobble = { enabled = false } },',
                             '    plugin = {', '        ["hyprimate"] = {',
                             *lua_fields(example, 3, comment=example_comment), '        },', '    },', '})'])
    window_styles = derived_styles(settings, 'window')
    workspace_styles = derived_styles(settings, 'workspace')
    sections = ['Window animations', 'Custom shader effects',
                *(style_title(style) for style in window_styles),
                'Workspace transitions', *(style_title(style) for style in workspace_styles),
                'Wallpaper effects', 'Complete default configuration']
    lines = ['## Reference', '', '**Jump to:** ' + ' | '.join(
        f'[{title}](#{title.lower().replace(" ", "-")})' for title in sections), '']

    general = {'window.enabled', 'window.during_workspace_switch', 'window.style',
               'window.movement.enabled', 'window.movement.workspace_movement',
               'window.open.enabled', 'window.close.enabled'}
    lines.extend(['### Window animations', '', 'Lua table: `window`.', ''])
    render_table(lines, [item for item in visible if item['path'] in general], 'window')
    lines.extend(['### Custom shader effects', '', 'Lua table: `window`.', ''])
    render_table(lines, [item for item in visible if re.fullmatch(
        r'window\.(open|close|move|resize)\.(effect|effect_parameters|effect_duration)', item['path'])], 'window')
    for style in window_styles:
        lines.extend([f'### {style_title(style)}', ''])
        lines.append(style_documentation(settings, 'window', style, include_wip_note=True))
        lines.append('')
    lines.extend(['### Workspace transitions', '', 'Lua table: `workspace`.', ''])
    render_table(lines, [item for item in visible if item['path'].startswith('workspace.')
                         and not item['path'].startswith('workspace.options.')], 'workspace')
    for style in workspace_styles:
        lines.extend([f'### {style_title(style)}', ''])
        lines.append(style_documentation(settings, 'workspace', style, include_wip_note=True))
        lines.append('')
    lines.extend(['### Wallpaper effects', '', 'Lua table: `wallpaper`.', ''])
    render_table(lines, [item for item in visible if item['path'].startswith('wallpaper.')], 'wallpaper')
    lines.extend(['### Complete default configuration', '', '<details>',
                  '<summary>Show the complete default configuration</summary>', '',
                  '```lua', example_lua, '```', '', '</details>'])
    return '\n'.join(lines)


def lua_file_block(settings):
    return '\n'.join(('-- ' + line).rstrip() for line in lua_config(settings).split('\n'))


def replace_region(text, begin, end, body, label):
    if text.count(begin) != 1 or text.count(end) != 1 or text.index(begin) >= text.index(end):
        raise ValueError(f'{label} must contain exactly one ordered pair of configuration markers')
    start = text.index(begin) + len(begin)
    return text[:start] + '\n' + body + '\n' + text[text.index(end):]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--schema', type=Path, default=ROOT / 'config/settings.json')
    parser.add_argument('--docs', type=Path, help='single configuration reference markdown file')
    parser.add_argument('--wiki', type=Path, help='GitHub Wiki checkout directory containing Configuration-Reference.md and per-style pages')
    parser.add_argument('--lua', type=Path, help='file containing a commented generated plugin block between markers')
    parser.add_argument('--header', type=Path, help='generated Hyprland configuration adapter header')
    parser.add_argument('--implementation', type=Path, help='generated Hyprland registration source (defaults beside --header)')
    parser.add_argument('--parse-header', type=Path, help='generated compositor-independent parse/resolve header')
    parser.add_argument('--settings-header', type=Path, help='generated standalone settings header')
    parser.add_argument('--check', action='store_true')
    args = parser.parse_args()
    if args.implementation and not args.header:
        args.header = args.implementation.with_name('hyprland_config_generated.hpp')
    if not (args.docs or args.wiki or args.lua or args.header or args.parse_header or args.settings_header):
        parser.error('specify --docs, --wiki, --lua, --header, --implementation, --parse-header, or --settings-header')
    settings = json.loads(args.schema.read_text())
    validate(settings)
    settings = expanded_settings(settings)
    validate(settings)
    outputs = []
    if args.header:
        outputs.append((args.header, config_header(settings)))
        implementation = args.implementation or args.header.with_name("hyprland_config_generated.cpp")
        outputs.append((implementation, config_implementation(settings, args.header.name)))
    if args.parse_header or args.header:
        parse_path = args.parse_header or args.header.with_name('config_parse_generated.hpp')
        outputs.append((parse_path, parse_header(settings)))
    if args.settings_header or args.parse_header or args.header:
        base = args.parse_header or args.header
        settings_path = args.settings_header or base.with_name('config_settings_generated.hpp')
        outputs.append((settings_path, settings_header(settings)))
    if args.docs:
        text = args.docs.read_text()
        outputs.append((args.docs, replace_region(text, BEGIN, END, documentation(settings), 'configuration reference')))
    if args.wiki:
        ref_path = args.wiki / 'Configuration-Reference.md'
        outputs.append((ref_path, replace_region(ref_path.read_text(), BEGIN, END,
                                                 documentation(settings), str(ref_path))))
        for page_name, (kind, style) in wiki_style_pages(settings).items():
            page_path = args.wiki / page_name
            outputs.append((page_path, replace_region(page_path.read_text(), STYLE_BEGIN, STYLE_END,
                                                      style_documentation(settings, kind, style), str(page_path))))
    if args.lua:
        text = args.lua.read_text()
        outputs.append((args.lua, replace_region(text, LUA_BEGIN, LUA_END, lua_file_block(settings), str(args.lua))))
    stale = False
    for path, content in outputs:
        if not path.exists() or path.read_text() != content:
            if args.check:
                print(f'{path} is stale; run the update-config target', file=sys.stderr)
                stale = True
            else:
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(content)
    return int(stale)


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (OSError, ValueError, KeyError, TypeError, StopIteration) as error:
        print(f'configuration generation failed: {error}', file=sys.stderr)
        sys.exit(1)
