import re
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
INCLUDE = re.compile(r'^\s*#\s*include\s*(["<])([^">]+)[">]', re.MULTILINE)
SOURCE_EXTENSIONS = {'.h', '.hh', '.hpp', '.hxx', '.c', '.cc', '.cpp', '.cxx', '.tpp'}

# Compositor SDK header prefixes that must never be included outside src/compositors/<name>/.
COMPOSITOR_HEADER_PREFIXES = (
    'hyprland/',
    'hyprutils/',
    'aquamarine/',
    'hyprgraphics/',
    'kwin/',
)

# Hyprland-only generated config headers that must never be included outside src/compositors/hyprland/.
HYPRLAND_GENERATED_HEADERS = (
    'config_generated.hpp',
    'hyprland_config_generated.hpp',
)

# Forbidden CMake references in shared (non-compositor) build modules.
FORBIDDEN_SHARED_CMAKE = re.compile(
    r'PkgConfig::HYPRLAND\b'
    r'|PkgConfig::HYPRLAND_LUA\b'
    r'|HYPRLAND_EXECUTABLE\b'
    r'|\bhyprutils\b'
    r'|\b(?:target_sources|target_link_libraries|target_compile_definitions|add_dependencies)\s*\(\s*hyprimate(?:\s|\))'
    r'|cmake_language\s*\(\s*DEFER\b'
)


def compositor_header_violations(source_root: Path):
    """Ensure core sources never include compositor SDKs or compositor subtree headers,
    and compositor subtrees never include another compositor's subtree."""
    compositors_dir = source_root / 'compositors'
    violations = []

    for source in sorted(source_root.rglob('*')):
        if not source.is_file() or source.suffix not in SOURCE_EXTENSIONS:
            continue
        rel = source.relative_to(source_root)
        parts = rel.parts
        owner = parts[1] if len(parts) >= 2 and parts[0] == 'compositors' else None

        text = source.read_text(encoding='utf-8')
        for match in INCLUDE.finditer(text):
            delimiter, name = match.groups()
            line = text.count('\n', 0, match.start()) + 1

            # 1. Core code must never include compositor SDK headers or Hyprland config bindings.
            if owner is None:
                if name.startswith(COMPOSITOR_HEADER_PREFIXES):
                    violations.append(f'{rel}:{line}: {name} (compositor SDK header in core)')
                    continue
                if name in HYPRLAND_GENERATED_HEADERS:
                    violations.append(f'{rel}:{line}: {name} (compositor config header in core)')
                    continue
            elif owner != 'hyprland':
                if name.startswith(('hyprland/', 'hyprutils/', 'aquamarine/', 'hyprgraphics/')):
                    violations.append(f'{rel}:{line}: {name} (Hyprland header in compositors/{owner})')
                    continue
                if name in HYPRLAND_GENERATED_HEADERS:
                    violations.append(f'{rel}:{line}: {name} (Hyprland config header in compositors/{owner})')
                    continue

            # 2. Resolve local/source-root includes to catch core -> compositor or compositor A -> B.
            candidates = ([source.parent / name] if delimiter == '"' else []) + [source_root / name]
            resolved = next((path.resolve() for path in candidates if path.is_file()), None)
            if resolved is None:
                if name.startswith('compositors/'):
                    target_parts = Path(name).parts
                    target_comp = target_parts[1] if len(target_parts) >= 2 else None
                else:
                    continue
            else:
                try:
                    resolved_rel = resolved.relative_to(source_root.resolve())
                except ValueError:
                    continue
                target_parts = resolved_rel.parts
                target_comp = target_parts[1] if len(target_parts) >= 2 and target_parts[0] == 'compositors' else None

            if target_comp is None:
                continue
            if owner is None:
                violations.append(f'{rel}:{line}: {name} (core -> compositors/{target_comp})')
            elif target_comp != owner:
                violations.append(f'{rel}:{line}: {name} (compositors/{owner} -> compositors/{target_comp})')

    return violations


def shared_cmake_violations(source_root: Path):
    """Ensure shared CMake modules under src/ (outside src/compositors/) and effects/ never bind to a compositor."""
    violations = []
    cmake_files = [(f'src/{cmake_file.relative_to(source_root)}', cmake_file)
                   for cmake_file in sorted(source_root.rglob('*.cmake'))
                   if not (cmake_file.relative_to(source_root).parts and
                           cmake_file.relative_to(source_root).parts[0] == 'compositors')]
    effects_root = source_root.parent / 'effects'
    if effects_root.is_dir():
        for cmake_file in sorted(effects_root.rglob('*.cmake')):
            cmake_files.append((f'effects/{cmake_file.relative_to(effects_root)}', cmake_file))
    for display, cmake_file in cmake_files:
        for line_number, line in enumerate(cmake_file.read_text(encoding='utf-8').splitlines(), 1):
            stripped = line.lstrip()
            if stripped.startswith('#'):
                continue
            for match in FORBIDDEN_SHARED_CMAKE.finditer(line):
                violations.append(f'{display}:{line_number}: {match.group()}')
    return violations


class CompositorIndependenceTests(unittest.TestCase):
    def test_repository_core_is_compositor_independent(self):
        violations = compositor_header_violations(ROOT / 'src')
        self.assertFalse(violations, '\n' + '\n'.join(violations))

    def test_repository_shared_cmake_is_compositor_independent(self):
        violations = shared_cmake_violations(ROOT / 'src')
        self.assertFalse(violations, '\n' + '\n'.join(violations))

    def test_detects_compositor_sdk_and_cross_compositor_includes(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'src'
            (src / 'window').mkdir(parents=True)
            (src / 'compositors' / 'hyprland').mkdir(parents=True)
            (src / 'compositors' / 'kwin').mkdir(parents=True)

            (src / 'compositors' / 'hyprland' / 'Bridge.hpp').write_text('#pragma once\n')
            (src / 'window' / 'Core.cpp').write_text(
                '#include <hyprland/src/render/Renderer.hpp>\n'
                '#include "compositors/hyprland/Bridge.hpp"\n'
                '#include "config_generated.hpp"\n'
            )
            (src / 'compositors' / 'kwin' / 'KWinPort.cpp').write_text(
                '#include "compositors/hyprland/Bridge.hpp"\n'
            )

            violations = compositor_header_violations(src)
            self.assertEqual(len(violations), 4, violations)
            self.assertTrue(any('compositor SDK header in core' in v for v in violations))
            self.assertTrue(any('core -> compositors/hyprland' in v for v in violations))
            self.assertTrue(any('compositor config header in core' in v for v in violations))
            self.assertTrue(any('compositors/kwin -> compositors/hyprland' in v for v in violations))

    def test_allows_compositor_including_core_and_own_headers(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'src'
            (src / 'window').mkdir(parents=True)
            (src / 'compositors' / 'hyprland').mkdir(parents=True)
            (src / 'window' / 'Core.hpp').write_text('#pragma once\n')
            (src / 'compositors' / 'hyprland' / 'Own.hpp').write_text('#pragma once\n')
            (src / 'compositors' / 'hyprland' / 'Port.cpp').write_text(
                '#include <hyprland/src/plugins/PluginAPI.hpp>\n'
                '#include "window/Core.hpp"\n'
                '#include "Own.hpp"\n'
                '#include "config_generated.hpp"\n'
            )
            self.assertEqual(compositor_header_violations(src), [])

    def test_detects_compositor_coupling_in_shared_cmake(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'src'
            (src / 'window' / 'demo').mkdir(parents=True)
            (src / 'window' / 'demo' / 'Style.cmake').write_text(
                'target_sources(hyprimate PRIVATE Foo.cpp)\n'
                'target_link_libraries(demo PRIVATE PkgConfig::HYPRLAND)\n'
                'cmake_language(DEFER CALL target_link_libraries demo PRIVATE foo)\n'
            )
            violations = shared_cmake_violations(src)
            self.assertEqual(len(violations), 3, violations)


if __name__ == '__main__':
    unittest.main()
