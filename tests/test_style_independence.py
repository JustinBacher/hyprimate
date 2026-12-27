import re
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
INCLUDE = re.compile(r'^\s*#\s*include\s*(["<])([^">]+)[">]', re.MULTILINE)
SOURCE_EXTENSIONS = {'.h', '.hh', '.hpp', '.hxx', '.c', '.cc', '.cpp', '.cxx'}


def discover_effect_models(source_root, category):
    if category != 'window':
        return {}
    effects_root = source_root.parent / 'effects'
    if not effects_root.is_dir():
        return {}
    models = {}
    for effect in effects_root.iterdir():
        if not effect.is_dir() or not (effect / 'Style.cmake').is_file():
            continue
        model_dir = effect / 'model'
        if model_dir.is_dir():
            models[effect.name.replace('-', '_')] = model_dir
    return models


def discover_styles(source_root, category):
    directory = source_root / category
    if not directory.is_dir():
        return set()
    styles = {path.name for path in directory.iterdir()
              if path.is_dir() and (path / 'Style.cmake').is_file()}
    effects_root = source_root.parent / 'effects'
    if effects_root.is_dir():
        for effect in effects_root.iterdir():
            if not effect.is_dir() or not (effect / 'Style.cmake').is_file():
                continue
            style_name = effect.name.replace('-', '_')
            if (directory / style_name).is_dir() or (category == 'window' and (effect / 'model').is_dir()):
                styles.add(style_name)
    return styles


def _owner_directories(source_root, category, styles, effect_models):
    window = source_root / category
    result = []
    for owner in sorted(styles | {'shared'}):
        directories = []
        src_dir = window / owner
        if src_dir.is_dir():
            directories.append(src_dir)
        model_dir = effect_models.get(owner)
        if model_dir is not None and model_dir.is_dir():
            directories.append(model_dir)
        if directories:
            result.append((owner, directories))
    return result


def _display_source_path(source, source_root):
    try:
        return source.relative_to(source_root)
    except ValueError:
        return source.relative_to(source_root.parent)


def include_violations(source_root, category='window'):
    window = source_root / category
    effects_root = source_root.parent / 'effects'
    styles = discover_styles(source_root, category)
    effect_models = discover_effect_models(source_root, category)
    window_resolved = window.resolve()
    effects_resolved = effects_root.resolve() if effects_root.is_dir() else None
    violations = []
    for owner, directories in _owner_directories(source_root, category, styles, effect_models):
        for directory in directories:
            for source in sorted(directory.rglob('*')):
                if not source.is_file() or source.suffix not in SOURCE_EXTENSIONS:
                    continue
                text = source.read_text(encoding='utf-8')
                for match in INCLUDE.finditer(text):
                    delimiter, name = match.groups()
                    candidates = ([source.parent / name] if delimiter == '"' else []) + [source_root / name]
                    if effects_resolved is not None:
                        candidates.append(effects_root / name)
                    # Match the compiler's quoted-include search order when a file exists.
                    resolved = next((path.resolve() for path in candidates if path.is_file()), None)
                    if resolved is None:
                        first_part = name.split('/', 1)[0].replace('-', '_')
                        if effects_resolved is not None and first_part in effect_models:
                            resolved = (effects_root / name).resolve()
                        else:
                            resolved = (source_root / name).resolve()
                    target_owner = None
                    try:
                        parts = resolved.relative_to(window_resolved).parts
                        if len(parts) >= 2 and parts[0] in styles:
                            target_owner = parts[0]
                    except ValueError:
                        pass
                    if target_owner is None and effects_resolved is not None:
                        try:
                            parts = resolved.relative_to(effects_resolved).parts
                            effect_style = parts[0].replace('-', '_') if parts else ''
                            if len(parts) >= 3 and parts[1] == 'model' and effect_style in effect_models:
                                target_owner = effect_style
                        except ValueError:
                            pass
                    if target_owner is not None and target_owner != owner:
                        line = text.count('\n', 0, match.start()) + 1
                        violations.append(
                            f'{_display_source_path(source, source_root)}:{line}: '
                            f'{name} ({owner} -> {target_owner})')
    return violations

def configuration_violations(source_root, category='window'):
    styles = discover_styles(source_root, category)
    effect_models = discover_effect_models(source_root, category)
    forbidden = re.compile(rb'SConfig|m_config')
    violations = []
    for _owner, directories in _owner_directories(source_root, category, styles, effect_models):
        for directory in directories:
            for source in sorted(directory.rglob('*')):
                if not source.is_file():
                    continue
                content = source.read_bytes()
                for match in forbidden.finditer(content):
                    line = content.count(b'\n', 0, match.start()) + 1
                    violations.append(f'{_display_source_path(source, source_root)}:{line}: '
                                      f'{match.group().decode()}')
    return violations

def style_name_pattern(styles):
    # Accept either spelling as a style reference: "planet_hop" and "PlanetHopStyle".
    return '|'.join('_?'.join(map(re.escape, name.split('_'))) for name in styles)

def runtime_style_violations(source_root):
    styles = sorted(discover_styles(source_root, 'window'))
    names = '|'.join(re.escape(name.capitalize()) for name in styles)
    directories = '|'.join(re.escape(name) for name in styles)
    patterns = [
        rf'window/(?:{directories})/',
        rf'(?:{directories})/model/',
        rf'\bS(?:{names})(?:Style|Module)\b',
        rf'\bC(?:{names})\w*\b',
        rf'\bStyle\s*::\s*(?:{names})\b',
    ]
    # Workspace styles are reached only through the workspace style list as well.
    workspace_styles = sorted(discover_styles(source_root, 'workspace'))
    if workspace_styles:
        workspace_names = style_name_pattern(workspace_styles)
        patterns.append(rf'(?i:workspace/(?:{workspace_names})/|\b\w*(?:{workspace_names})\w*\b)')
    forbidden = re.compile('|'.join(f'(?:{pattern})' for pattern in patterns))
    violations = []
    for source in (source_root / 'compositors/hyprland/PluginRuntime.cpp',
                   source_root / 'compositors/hyprland/PluginRuntime.hpp'):
        generated_macro = False
        for line_number, line in enumerate(source.read_text(encoding='utf-8').splitlines(), 1):
            if re.match(r'\s*#\s*define\s+HYPRIMATE_\w+', line):
                generated_macro = True
            if generated_macro:
                generated_macro = line.rstrip().endswith('\\')
                continue
            for match in forbidden.finditer(line):
                violations.append(f'{source.relative_to(source_root)}:{line_number}: {match.group()}')
    return violations


def generic_window_style_violations(source_root):
    """Style names belong in the style list, not shared window animation code."""
    window = source_root / 'window'
    if not window.is_dir():
        return []
    styles = sorted(discover_styles(source_root, 'window'))
    if not styles:
        return []
    names = '|'.join(re.escape(name.capitalize()) for name in styles)
    directories = '|'.join(re.escape(name) for name in styles)
    patterns = [
        rf'window/(?:{directories})/',
        rf'(?:{directories})/model/',
        rf'\bS(?:{names})(?:Style|Module)\b',
        rf'\bC(?:{names})\w*\b',
        rf'\bStyle\s*::\s*(?:{names})\b',
    ]
    forbidden = re.compile('|'.join(f'(?:{pattern})' for pattern in patterns))
    violations = []
    for source in sorted(window.glob('WindowAnimation*')):
        if not source.is_file() or source.suffix not in SOURCE_EXTENSIONS | {'.tpp'}:
            continue
        generated_macro = False
        for line_number, line in enumerate(source.read_text(encoding='utf-8').splitlines(), 1):
            if re.match(r'\s*#\s*define\s+HYPRIMATE_\w+', line):
                generated_macro = True
            if generated_macro:
                generated_macro = line.rstrip().endswith('\\')
                continue
            for match in forbidden.finditer(line):
                violations.append(f'{source.relative_to(source_root)}:{line_number}: {match.group()}')
    return violations


def workspace_orchestration_style_violations(source_root):
    workspace = source_root / 'workspace'
    styles = sorted(discover_styles(source_root, 'workspace'))
    if not styles:
        return []
    names = style_name_pattern(styles)
    # The list is the one composition root where concrete styles must be named.
    forbidden = re.compile(rf'(?i)(?:workspace/(?:{names})/[\w./]*|\b\w*(?:{names})\w*\b)')
    violations = []
    roots = [workspace]
    compositors = source_root / 'compositors'
    if compositors.is_dir():
        for comp in sorted(compositors.iterdir()):
            if (comp / 'workspace').is_dir():
                roots.append(comp / 'workspace')
    for ws_root in roots:
        for source in sorted(ws_root.rglob('*')):
            if (source.relative_to(ws_root).parts[0] in {*styles, 'tests'} or
                    source == workspace / 'WorkspaceStyleList.hpp' or
                    not source.is_file() or source.suffix not in SOURCE_EXTENSIONS):
                continue
            for line_number, line in enumerate(source.read_text(encoding='utf-8').splitlines(), 1):
                for match in forbidden.finditer(line):
                    violations.append(f'{source.relative_to(source_root)}:{line_number}: {match.group()}')
    return violations





class StyleIndependenceTests(unittest.TestCase):
    def test_repository_style_dependencies(self):
        violations = include_violations(ROOT / 'src')
        self.assertFalse(violations, '\n' + '\n'.join(violations))

    def test_workspace_capture_scope_is_style_neutral(self):
        source = (ROOT / 'src/compositors/hyprland/CaptureScope.hpp').read_text(encoding='utf-8')
        self.assertNotRegex(source, r'window/(?:bubble|swarm)/|\b[CS]Bubble\w*|\b[CS]Swarm\w*')

    def test_legacy_state_and_runtime_friendship_are_absent(self):
        source_root = ROOT / 'src'
        paths = [source_root / 'compositors/hyprland/PluginRuntime.cpp',
                 source_root / 'compositors/hyprland/PluginRuntime.hpp',
                 source_root / 'compositors/hyprland/window/AnimationTransformer.hpp',
                 source_root / 'compositors/hyprland/window/StyleTypes.hpp']
        forbidden = re.compile(
            r'\b(?:SStyleState|SCloseStyleData|built_for|builtFor|cancelOpening|cancelMovement)\b'
            r'|friend\s+struct')
        for path in paths:
            with self.subTest(path=path.name):
                self.assertNotRegex(path.read_text(encoding='utf-8'), forbidden)

    def test_repository_style_configuration_is_independent(self):
        violations = configuration_violations(ROOT / 'src')
        self.assertFalse(violations, '\n' + '\n'.join(violations))

    def test_workspace_style_dependencies_and_configuration(self):
        source_root = ROOT / 'src'
        violations = (include_violations(source_root, 'workspace') +
                      configuration_violations(source_root, 'workspace'))
        self.assertFalse(violations, '\n' + '\n'.join(violations))

    def test_workspace_orchestration_does_not_name_styles(self):
        violations = workspace_orchestration_style_violations(ROOT / 'src')
        self.assertFalse(violations, '\n' + '\n'.join(violations))

    def test_workspace_orchestration_rule_detects_names_and_allows_list(self):
        with tempfile.TemporaryDirectory() as tmp:
            source_root = Path(tmp) / 'src'
            workspace = source_root / 'workspace'
            (workspace / 'rotation').mkdir(parents=True)
            (workspace / 'rotation' / 'Style.cmake').touch()
            (workspace / 'test_style').mkdir()
            (workspace / 'test_style' / 'Style.cmake').touch()
            (workspace / 'core').mkdir()
            (workspace / 'core' / 'Scheduling.hpp').write_text('using Timing = TestStyleTiming;\n')
            (workspace / 'WorkspaceStyleList.hpp').write_text('using Styles = RotationStyle;\n')
            bridge = source_root / 'compositors' / 'hyprland' / 'workspace'
            bridge.mkdir(parents=True)
            (bridge / 'WorkspaceStyleList.hpp').write_text('using Styles = RotationStyle;\n')
            (workspace / 'WorkspaceTurn.cpp').write_text(
                '#include "workspace/rotation/RotationStyle.hpp"\n'
                'auto style = RotationStyle{};\n')
            violations = workspace_orchestration_style_violations(source_root)
            self.assertEqual(len(violations), 4, violations)

    def test_workspace_independence_rules_detect_violations(self):
        with tempfile.TemporaryDirectory() as tmp:
            source_root = Path(tmp) / 'src'
            workspace = source_root / 'workspace'
            for name in ('rotation', 'other'):
                (workspace / name).mkdir(parents=True)
                (workspace / name / 'Style.cmake').touch()
            (workspace / 'rotation' / 'Style.hpp').touch()
            (workspace / 'other' / 'Style.hpp').write_text(
                '#include "../rotation/Style.hpp"\nSConfig config;\n')
            self.assertEqual(len(include_violations(source_root, 'workspace')), 1)
            self.assertEqual(len(configuration_violations(source_root, 'workspace')), 1)


    def test_generic_window_animations_do_not_name_styles(self):
        violations = generic_window_style_violations(ROOT / 'src')
        self.assertFalse(violations, '\n' + '\n'.join(violations))

    def test_generic_window_animations_rule_detects_compiled_style_names(self):
        with tempfile.TemporaryDirectory() as tmp:
            source_root = Path(tmp) / 'src'
            window = source_root / 'window'
            for name in ('liquid', 'paper'):
                (window / name).mkdir(parents=True)
                (window / name / 'Style.cmake').touch()
            (window / 'WindowAnimationRuntime.hpp').write_text('auto kind = Style::KIND;\n')
            (window / 'WindowAnimationRuntime.cpp').write_text(
                '#include "window/liquid/Liquid.hpp"\n'
                'auto paper = config::Style::Paper;\n')
            (window / 'WindowAnimationsClose.cpp').write_text(
                'using LiquidStyle = SLiquidStyle;\n')
            (window / 'Other.hpp').write_text('auto paper = config::Style::Paper;\n')
            violations = generic_window_style_violations(source_root)
            self.assertEqual(len(violations), 3, violations)
            self.assertTrue(any('WindowAnimationRuntime.cpp' in violation for violation in violations))
            self.assertTrue(any('WindowAnimationsClose.cpp' in violation for violation in violations))

    def test_window_animation_orchestration_is_compiled_in_core(self):
        cmake = (ROOT / 'CMakeLists.txt').read_text(encoding='utf-8')
        sources = re.search(r'\bset\(WINDOW_ANIMATION_RUNTIME_SOURCES\s+([^)]*)\)', cmake)
        core = re.search(r'\badd_library\(hyprimate-core\s+STATIC\s+([^)]*)\)', cmake)
        self.assertIsNotNone(sources, 'Missing window animation runtime sources')
        self.assertIsNotNone(core, 'Missing hyprimate-core source list')
        self.assertIn('${WINDOW_ANIMATION_RUNTIME_SOURCES}', core[1].split())
        window = ROOT / 'src/window'
        for name, entry in (
            ('WindowAnimationRuntime.cpp', 'configure'),
            ('WindowAnimationsMapped.cpp', 'begin_mapped'),
            ('WindowAnimationsClose.cpp', 'close'),
            ('WindowAnimationsDraw.cpp', 'draw'),
        ):
            with self.subTest(source=name):
                self.assertIn(f'src/window/{name}', sources[1].split())
                self.assertRegex((window / name).read_text(encoding='utf-8'),
                                 rf'\bWindowAnimationRuntime::\s*{entry}\s*\(')

        runtime = (window / 'WindowAnimationRuntime.hpp').read_text(encoding='utf-8')
        self.assertRegex(runtime, r'\bclass\s+WindowAnimationRuntime\s*(?:final\s*)?\{')
        self.assertNotRegex(runtime, r'\btemplate\s*<[^;{}]*>\s*class\s+WindowAnimationRuntime\b')
        binding = (window / 'WindowAnimationBinding.hpp').read_text(encoding='utf-8')
        self.assertRegex(binding, r'\bclass\s+WindowAnimationBinding\s*<[^;{}]*\bpublic\s+WindowAnimationRuntime\b')

        native = ROOT / 'src/compositors/hyprland/window/HyprWindowAnimationBinding.hpp'
        self.assertRegex(native.read_text(encoding='utf-8'),
                         r'\bclass\s+HyprWindowAnimations\b[^;{}]*'
                         r'\bWindowAnimationBinding\s*<\s*CHyprWindowPort\s*,\s*ProductionStyles\s*>')
        full_tests = (ROOT / 'src/window/tests/WindowAnimationsTests.cpp').read_text(encoding='utf-8')
        self.assertRegex(full_tests, r'\bWindowAnimationBinding\s*<\s*FakeWindowPort\s*,')
        self.assertIn('${CMAKE_CURRENT_SOURCE_DIR}/src/window/tests/Tests.cmake', cmake)
        for target, build in (
            ('hyprimate', (ROOT / 'tools/compositors/hyprland.cmake').read_text(encoding='utf-8')),
            ('window-animations-tests', (ROOT / 'src/window/tests/Tests.cmake').read_text(encoding='utf-8')),
        ):
            with self.subTest(target=target):
                self.assertRegex(build, rf'\btarget_link_libraries\({target}\s+[^)]*\bhyprimate-core\b')

    def test_retired_window_animation_templates_are_absent(self):
        retired_file = re.compile(
            r'WindowAnimations(?:Implementation)?\.hpp|(?:Hypr)?WindowAnimation\w*\.tpp')
        retired_code = re.compile(
            r'\bCWindowAnimations\b|\bextern\s+template\b[^;]*\b'
            r'(?:HyprWindowAnimations|WindowAnimationBinding|WindowAnimationRuntime)\b')
        violations = []
        for root in (ROOT / 'src', ROOT / 'tests'):
            for source in sorted(root.rglob('*')):
                if not source.is_file() or source.suffix not in SOURCE_EXTENSIONS | {'.tpp'}:
                    continue
                path = source.relative_to(ROOT)
                if retired_file.fullmatch(source.name):
                    violations.append(f'{path}: retired orchestration file')
                    continue
                text = source.read_text(encoding='utf-8')
                for match in INCLUDE.finditer(text):
                    if retired_file.fullmatch(Path(match[2]).name):
                        violations.append(f'{path}: includes {match[2]}')
                for match in retired_code.finditer(text):
                    line = text.count('\n', 0, match.start()) + 1
                    violations.append(f'{path}:{line}: retired orchestration template')
        self.assertFalse(violations, '\n' + '\n'.join(violations))

    def test_runtime_does_not_name_styles(self):
        violations = runtime_style_violations(ROOT / 'src')
        self.assertFalse(violations, '\n' + '\n'.join(violations))

    def test_configuration_check_covers_styles_and_shared(self):
        with tempfile.TemporaryDirectory() as tmp:
            source_root = Path(tmp) / 'src'
            window = source_root / 'window'
            for name in ('liquid', 'shared'):
                (window / name).mkdir(parents=True)
            (window / 'liquid' / 'Style.cmake').touch()
            (window / 'liquid' / 'Liquid.hpp').write_text('SConfigValues config;\n')
            (window / 'shared' / 'Common.hpp').write_text('auto value = m_config;\n')
            violations = configuration_violations(source_root)
            self.assertEqual(len(violations), 2, violations)
            self.assertTrue(any('SConfig' in violation for violation in violations))
            self.assertTrue(any('m_config' in violation for violation in violations))

    def test_resolves_relative_and_source_root_includes(self):
        with tempfile.TemporaryDirectory() as tmp:
            source_root = Path(tmp) / 'src'
            window = source_root / 'window'
            for name in ('liquid', 'paper', 'shared'):
                (window / name).mkdir(parents=True)
                if name != 'shared':
                    (window / name / 'Style.cmake').touch()
            (window / 'liquid' / 'Liquid.hpp').touch()
            (window / 'paper' / 'Paper.hpp').write_text(
                '#include "../liquid/Liquid.hpp"\n'
                '#include "window/liquid/Liquid.hpp"\n'
                '#include "../shared/Common.hpp"\n')
            (window / 'shared' / 'Common.hpp').write_text(
                '#include "window/liquid/Liquid.hpp"\n')
            violations = include_violations(source_root)
            self.assertEqual(len(violations), 3, violations)
            self.assertTrue(any('paper -> liquid' in violation for violation in violations))
            self.assertTrue(any('shared -> liquid' in violation for violation in violations))

    def test_same_style_and_shared_includes_are_allowed(self):
        with tempfile.TemporaryDirectory() as tmp:
            source_root = Path(tmp) / 'src'
            liquid = source_root / 'window' / 'liquid'
            shared = source_root / 'window' / 'shared'
            liquid.mkdir(parents=True)
            shared.mkdir()
            (liquid / 'Style.cmake').touch()
            (liquid / 'Own.hpp').write_text('#include "Own.hpp"\n#include "../shared/Common.hpp"\n')
            (shared / 'Common.hpp').write_text('#include "Common.hpp"\n')
            self.assertEqual(include_violations(source_root), [])

    def test_effect_model_isolation_rules_detect_violations(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source_root = root / 'src'
            shared = source_root / 'window' / 'shared'
            shared.mkdir(parents=True)
            for name in ('bubble', 'paper'):
                model_dir = root / 'effects' / name / 'model'
                model_dir.mkdir(parents=True)
                (root / 'effects' / name / 'Style.cmake').touch()
            (root / 'effects' / 'bubble' / 'model' / 'Bubble.hpp').write_text(
                '#include "bubble/model/Own.hpp"\n'
                '#include "window/shared/Common.hpp"\n'
                'SConfigValues config;\n')
            (root / 'effects' / 'bubble' / 'model' / 'Own.hpp').touch()
            (root / 'effects' / 'paper' / 'model' / 'Paper.hpp').write_text(
                '#include "bubble/model/Bubble.hpp"\n'
                '#include "../../bubble/model/Own.hpp"\n')
            (shared / 'Common.hpp').write_text(
                '#include "bubble/model/Bubble.hpp"\n')
            inc = include_violations(source_root)
            self.assertEqual(len(inc), 3, inc)
            self.assertTrue(any('paper -> bubble' in v for v in inc))
            self.assertTrue(any('shared -> bubble' in v for v in inc))
            cfg = configuration_violations(source_root)
            self.assertEqual(len(cfg), 1, cfg)
            self.assertTrue(any('effects/bubble/model/Bubble.hpp' in v for v in cfg))


if __name__ == '__main__':
    unittest.main()
