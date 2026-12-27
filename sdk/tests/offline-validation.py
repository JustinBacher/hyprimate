#!/usr/bin/env python3
"""Offline shader-validation regression for hyprimate-validate.

Usage: offline-validation.py VALIDATOR_BINARY CHECKOUT_ROOT [PACKAGE=BUILT_DIR...]

Validates every package manifest under effects, sdk/examples/shaders, and
src/shader/tests/fixtures, plus
every built package passed by the build. Packages with a WASM module are
validated from their built copies; a package that has none fails by name.
Shader files that no validated manifest uses also fail by name.

Representative packages also run through the native and SLIBS routes. An
invalid EGL platform and no display prove that validation needs no EGL/GLES
context. Mutated copies in a temp directory then prove that an invalid shader
type, an incompatible stage interface, and an unknown transform-feedback
varying are rejected with pass diagnostics.

Phase A extensions: the blueprint's integer/bitwise sources are checked
against the checkout; --capabilities must print a deterministic
machine-readable report whose findings match those known sources
(gl_VertexID and bitwise operators in rotation, transform feedback in
particles, uint in the compute-particles kernel); --spirv must emit SPIR-V for the
supported stages only -- the pinned glslang targets SPIR-V from ESSL 310, so the
native compute stages emit and the ESSL 300 stages are reported unsupported with
that rule -- and still diagnose an intentionally invalid shader with its pass name.
"""

import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

INVALID_EGL_PLATFORM = "hyprimate-invalid-offline-platform"

SHADER_SUFFIXES = frozenset({".vert", ".frag", ".glsl"})
PACKAGE_ROOTS = ("effects", "sdk/examples/shaders", "src/shader/tests/fixtures")
# Shader files that no built package uses, with the reason. They are reported by
# name on every run; an entry fails once its file is gone.
UNUSED_SHADERS = {
    "effects/smoke/smoke/phase-marker.glsl": "only built with HYPRIMATE_SMOKE_PRIVATE_PHASE_MARKER",
}
# The blueprint's ten integer/bitwise sources: six gl_VertexID manifests
# and four uint/uvec kernels or helpers.
BLUEPRINT_VERTEX_ID_SOURCES = (
    "effects/rotation/rotation/rotation.vert",
    "effects/cloth/cloth-gpu/cloth.vert",
    "effects/bubble/bubble/microbubble.vert",
    "effects/bubble/bubble/particle.vert",
    "effects/burn/burn/visual.vert",
    "src/shader/tests/fixtures/compute/compose.vert",
)
BLUEPRINT_UINT_SOURCES = (
    "sdk/examples/shaders/compute-particles/seed.glsl",
    "effects/smoke/smoke/phase-marker.glsl",
    "sdk/examples/shaders/claw/claw.glsl",
    "sdk/examples/shaders/window-compute/advance.glsl",
)


class Failure(Exception):
    pass


def offline_env():
    env = dict(os.environ)
    env["EGL_PLATFORM"] = INVALID_EGL_PLATFORM
    for name in (
        "DISPLAY",
        "WAYLAND_DISPLAY",
        "LIBGL_ALWAYS_SOFTWARE",
        "MESA_GLES_VERSION_OVERRIDE",
        "__EGL_VENDOR_LIBRARY_FILENAMES",
    ):
        env.pop(name, None)
    return env


def run_validator(validator, manifest, route=None, flags=()):
    command = [str(validator), *flags, str(manifest)]
    if route is not None:
        command.append(route)
    result = subprocess.run(
        command,
        capture_output=True,
        text=True,
        env=offline_env(),
        timeout=120,
    )
    return result.returncode, result.stdout + result.stderr


def expect_pass(validator, manifest, route, label):
    code, output = run_validator(validator, manifest, route)
    if code != 0 or "PASS" not in output:
        raise Failure(
            f"{label}: expected offline validation to pass, "
            f"exit {code}, output:\n{output}"
        )
    print(f"PASS {label}")


def expect_fail(validator, manifest, route, label, pass_name):
    code, output = run_validator(validator, manifest, route)
    lowered = output.lower()
    if code == 0:
        raise Failure(f"{label}: expected rejection, validator passed:\n{output}")
    if "error" not in lowered:
        raise Failure(f"{label}: rejection without an error diagnostic:\n{output}")
    if pass_name.lower() not in lowered:
        raise Failure(
            f"{label}: rejection diagnostic does not name pass "
            f"'{pass_name}':\n{output}"
        )
    print(f"PASS {label} (rejected with pass diagnostics)")


def strings(value):
    if isinstance(value, str):
        yield value
    elif isinstance(value, dict):
        for item in value.values():
            yield from strings(item)
    elif isinstance(value, list):
        for item in value:
            yield from strings(item)


def load_manifest(path):
    """The parsed JSON when path is a package manifest, otherwise None."""
    try:
        data = json.loads(path.read_text())
    except ValueError as error:
        raise Failure(f"{path}: invalid JSON: {error}") from error
    if path.name == "effect.json" or (isinstance(data, dict) and "passes" in data):
        return data
    return None


def find_manifests(root, built):
    """Map each label to the manifest to validate, plus unvalidatable packages."""
    manifests, problems = {}, []
    for base in PACKAGE_ROOTS:
        for path in sorted((root / base).rglob("*.json")):
            data = load_manifest(path)
            if data is None:
                continue
            label = str(path.relative_to(root))
            if not (isinstance(data, dict) and "wasm" in data):
                manifests[label] = path
            elif path.parent.name not in built:
                problems.append(f"{label}: needs a WASM module, but the build has no such package")
            elif not (built[path.parent.name] / path.name).is_file():
                problems.append(f"{label}: no built copy in {built[path.parent.name]}")
            else:
                manifests[label] = built[path.parent.name] / path.name
    # Some manifests, such as Smoke's, exist only in the build.
    covered = {path.parent for path in manifests.values()}
    for name, directory in sorted(built.items()):
        if directory in covered:
            continue
        if (directory / "effect.json").is_file():
            manifests[f"{name} (built)"] = directory / "effect.json"
        else:
            problems.append(f"{name}: no built effect.json in {directory}")
    return manifests, problems


def check_packages(validator, manifests):
    """Validate every manifest and return the failures."""

    def validate(item):
        label, path = item
        code, output = run_validator(validator, path)
        if code != 0 or "PASS" not in output:
            return f"{label}: offline validation failed, exit {code}:\n{output}"
        return None

    with ThreadPoolExecutor(max_workers=min(8, os.cpu_count() or 1)) as pool:
        return [problem for problem in pool.map(validate, manifests.items()) if problem]


def check_shader_use(root, manifests):
    """Return shader sources that no manifest uses.

    Checked-in packages use files by path. Built packages hold copies or
    concatenations, so a source counts as used when a shader the manifest names
    contains its text. This also catches built copies that are out of date.
    """
    sources = {
        path: path.read_text().strip()
        for base in PACKAGE_ROOTS
        for path in sorted((root / base).rglob("*"))
        if path.is_file() and path.suffix in SHADER_SUFFIXES
    }
    used, copies = set(), set()
    for manifest in manifests.values():
        for name in strings(json.loads(manifest.read_text())):
            path = manifest.parent / name
            if path.suffix in SHADER_SUFFIXES and path.is_file():
                (used if path in sources else copies).add(path)
    for copy in copies:
        text = copy.read_text()
        matches = {}
        for path, source in sources.items():
            if source and source in text:
                matches.setdefault(source, []).append(path)
        # Identical files: credit the package's own, so a stray duplicate is found.
        for paths in matches.values():
            own = [path for path in paths if path.parent.name == copy.parent.name]
            named = [path for path in own or paths if path.name == copy.name]
            used.update(named or own or paths)

    unused = {str(path.relative_to(root)) for path in sources.keys() - used}
    for relative in sorted(unused & UNUSED_SHADERS.keys()):
        print(f"NOTE {relative}: {UNUSED_SHADERS[relative]}")
    problems = [
        f"{relative}: no package uses this shader, or its built copy is out of date"
        for relative in sorted(unused - UNUSED_SHADERS.keys())
    ]
    problems += [
        f"{relative}: listed in UNUSED_SHADERS, but the file is gone"
        for relative in sorted(UNUSED_SHADERS)
        if not (root / relative).is_file()
    ]
    return problems


def check_integer_sources(root):
    """The blueprint-verified integer/bitwise sources."""
    for relative in BLUEPRINT_VERTEX_ID_SOURCES:
        path = root / relative
        if not path.is_file() or "gl_VertexID" not in path.read_text():
            raise Failure(
                f"blueprint drift: {relative} is missing or no longer uses gl_VertexID"
            )
    for relative in BLUEPRINT_UINT_SOURCES:
        path = root / relative
        if not path.is_file() or "uint" not in path.read_text():
            raise Failure(
                f"blueprint drift: {relative} is missing or no longer uses uint/uvec"
            )


def capabilities_report(validator, manifest, route=None):
    """Run --capabilities and parse the leading JSON document."""
    code, output = run_validator(validator, manifest, route, flags=("--capabilities",))
    if code != 0:
        raise Failure(
            f"capability report failed for {manifest}, exit {code}, output:\n{output}"
        )
    report, _ = json.JSONDecoder().raw_decode(output)
    return report, output


def pick_stages(report, **fields):
    """Filter a report's stages; accepts the report or an extracted stages list."""
    stages = report["stages"] if isinstance(report, dict) else report
    return [
        stage
        for stage in stages
        if all(stage[key] == value for key, value in fields.items())
    ]


def expect_capabilities(label, report, output, checks):
    """checks: list of (predicate, description); all must hold."""
    stages = report.get("stages")
    if not isinstance(stages, list) or not stages:
        raise Failure(f"{label}: report carries no stages:\n{output}")
    counts = report.get("counts", {})
    if counts.get("stages") != len(stages):
        raise Failure(
            f"{label}: counts.stages {counts.get('stages')} != {len(stages)} reported stages"
        )
    for predicate, description in checks:
        if not predicate(stages):
            raise Failure(f"{label}: {description}:\n{output}")
    print(f"PASS {label}")


def spirv_expectation(validator, manifest, route, label, kernel):
    """Run --spirv and verify emission/unsupported counts and ESSL 310 rule."""
    code, output = run_validator(validator, manifest, route, flags=("--spirv",))
    if code != 0 or "PASS" not in output:
        raise Failure(f"{label}: expected SPIR-V run to pass, exit {code}, output:\n{output}")
    match = re.search(
        r"spirv: stages=(\d+) emitted=(\d+) unsupported=(\d+) words=(\d+)", output
    )
    if not match:
        raise Failure(f"{label}: no SPIR-V summary line:\n{output}")
    stages, emitted, unsupported, words = (int(group) for group in match.groups())
    if stages < 2:
        raise Failure(f"{label}: stages={stages} < 2:\n{output}")
    if emitted + unsupported != stages:
        raise Failure(
            f"{label}: emitted({emitted}) + unsupported({unsupported}) != stages({stages}):\n{output}"
        )
    emitted_lines = re.findall(
        r"spirv: (\w+)/(\S+) pass '([^']+)' #\d+ emitted (\d+) words", output
    )
    unsupported_lines = re.findall(
        r"spirv: (\w+)/(\S+) pass '([^']+)' #\d+ unsupported: (.+)", output
    )
    if len(emitted_lines) != emitted:
        raise Failure(
            f"{label}: emitted line count {len(emitted_lines)} != summary emitted {emitted}:\n{output}"
        )
    if len(unsupported_lines) != unsupported:
        raise Failure(
            f"{label}: unsupported line count {len(unsupported_lines)} != summary unsupported {unsupported}:\n{output}"
        )
    if kernel:
        if len(emitted_lines) < 1:
            raise Failure(f"{label}: expected at least one emitted line for kernel:\n{output}")
        for route_name, stage_name, pass_name, word_count in emitted_lines:
            if route_name != "compute" or stage_name != "native":
                raise Failure(
                    f"{label}: emitted line is not compute/native: {route_name}/{stage_name}:\n{output}"
                )
        total_words = sum(int(wc) for _, _, _, wc in emitted_lines)
        if total_words != words:
            raise Failure(
                f"{label}: emitted word sum {total_words} != summary words {words}:\n{output}"
            )
    else:
        if len(emitted_lines) != 0:
            raise Failure(f"{label}: expected zero emitted lines for non-kernel:\n{output}")
    for route_name, stage_name, pass_name, reason in unsupported_lines:
        if "ESSL 310" not in reason:
            raise Failure(
                f"{label}: unsupported reason does not contain 'ESSL 310': {reason}:\n{output}"
            )
    print(f"PASS {label} (emitted={emitted}, unsupported={unsupported}, words={words})")


def mutated_manifest(root, relative, destination, replacements):
    """Copy a checked-in package and apply exact source replacements."""
    shutil.copytree(root / relative, destination)
    for filename, old, new in replacements:
        path = destination / filename
        text = path.read_text()
        if old not in text:
            raise Failure(
                f"fixture {relative}/{filename} no longer contains the "
                f"expected source: {old!r}"
            )
        path.write_text(text.replace(old, new, 1))
    return destination / "effect.json"


def mutated_manifest_varying(root, relative, destination, new_varying):
    """Copy a checked-in package and replace the first nonempty feedback varying.

    Scans data["passes"] in order, finds the first pass_data["feedback"]["varyings"]
    that exists and is nonempty, changes index 0 to new_varying, and remembers
    pass_data["name"]. Returns (effect_path, pass_name). Raises Failure if none found.
    """
    shutil.copytree(root / relative, destination)
    effect_path = destination / "effect.json"
    with effect_path.open() as f:
        data = json.load(f)

    pass_name = None
    for pass_data in data["passes"]:
        if "feedback" in pass_data and "varyings" in pass_data["feedback"]:
            varyings = pass_data["feedback"]["varyings"]
            if isinstance(varyings, list) and len(varyings) > 0:
                varyings[0] = new_varying
                pass_name = pass_data["name"]
                break

    if pass_name is None:
        raise Failure(f"No nonempty feedback varyings found in {relative}/effect.json")

    with effect_path.open("w") as f:
        json.dump(data, f, indent=2)

    return effect_path, pass_name


def main(argv):
    if len(argv) < 3 or not all("=" in package for package in argv[3:]):
        print(
            "usage: offline-validation.py VALIDATOR_BINARY CHECKOUT_ROOT [PACKAGE=BUILT_DIR...]",
            file=sys.stderr,
        )
        return 2
    validator = Path(argv[1])
    root = Path(argv[2])
    built = {
        name: Path(directory)
        for name, directory in (package.split("=", 1) for package in argv[3:])
    }
    if not validator.is_file() or not os.access(validator, os.X_OK):
        print(f"validator is not an executable file: {validator}", file=sys.stderr)
        return 2
    if not root.is_dir():
        print(f"checkout root is not a directory: {root}", file=sys.stderr)
        return 2

    try:
        manifests, problems = find_manifests(root, built)
        problems += check_packages(validator, manifests)
        problems += check_shader_use(root, manifests)
        if problems:
            raise Failure("\n".join(problems))
        print(f"PASS {len(manifests)} package manifests, every shader accounted for")

        # Portable-kernel packages: kernels plus the raster passes that
        # present their fields, through every compute route.
        for package in ("sdk/examples/shaders/compute-stencil", "sdk/examples/shaders/compute-particles"):
            for route in ("auto", "native", "slibs"):
                expect_pass(
                    validator,
                    root / package / "effect.json",
                    route,
                    f"{package} [{route}]",
                )

        with tempfile.TemporaryDirectory(prefix="offline-validation-") as tmp:
            tmp = Path(tmp)
            # Invalid shader type inside a portable kernel body: the
            # generated compute and SLIBS shaders both embed this source,
            # so the native route must reject it naming the step pass.
            manifest = mutated_manifest(
                root,
                "sdk/examples/shaders/compute-stencil",
                tmp / "kernel-type",
                [
                    (
                        "step.glsl",
                        "    energy = c + diffusion * "
                        "(left + right + down + up - 4.0 * c);",
                        "    energy = c + diffusion * "
                        "(left + right + down + up - 4.0 * c);\n"
                        "    energy = vec3(1.0);",
                    )
                ],
            )
            expect_fail(
                validator, manifest, "native", "kernel type error", "step"
            )
            # The same invalid kernel must still diagnose through the
            # --spirv route: rejection happens before emission and the
            # diagnostic names the failing pass.
            code, output = run_validator(
                validator, manifest, "native", flags=("--spirv",)
            )
            if code == 0 or "step" not in output:
                raise Failure(
                    "--spirv run of the invalid kernel did not diagnose "
                    f"pass 'step':\n{output}"
                )
            print("PASS --spirv invalid kernel (rejected with pass diagnostics)")

            # Invalid shader type in a raster fragment stage.
            manifest = mutated_manifest(
                root,
                "sdk/examples/shaders/compute-particles",
                tmp / "raster-type",
                [
                    (
                        "particles.frag",
                        "    color = vec4(rgb * opacity, opacity);",
                        "    color = vec3(rgb);",
                    )
                ],
            )
            expect_fail(
                validator, manifest, None, "raster type error", "particles"
            )

            # Incompatible stage interface: the fragment consumes
            # 'glitter' as vec3 while the vertex stage writes float.
            # Also replace both `, glitter);` uses with `, glitter.x);` so the
            # shaders are individually valid but the link fails.
            manifest = mutated_manifest(
                root,
                "sdk/examples/shaders/compute-particles",
                tmp / "stage-interface",
                [
                    ("particles.frag", "in float glitter;", "in vec3 glitter;"),
                    ("particles.frag", "mix(0.26, 0.72, glitter)", "mix(0.26, 0.72, glitter.x)"),
                    ("particles.frag", "mix(vec3(0.16, 0.72, 0.98), vec3(1.0, 0.84, 0.18), glitter)", "mix(vec3(0.16, 0.72, 0.98), vec3(1.0, 0.84, 0.18), glitter.x)"),
                ],
            )
            expect_fail(
                validator,
                manifest,
                None,
                "incompatible stage interface",
                "particles",
            )

            # Transform-feedback varying not present in vertex outputs.
            # The particles effect has passes 'seed' and 'integrate' with
            # varying 'nextState'. Change the 'seed' pass varying to a name
            # no vertex stage writes.
            manifest, pass_name = mutated_manifest_varying(
                root,
                "sdk/examples/shaders/particles",
                tmp / "feedback-missing",
                "notAVertexOutput",
            )
            expect_fail(
                validator,
                manifest,
                None,
                "unknown transform-feedback varying",
                pass_name,
            )

        # Phase A: the blueprint's integer/bitwise sources.
        check_integer_sources(root)
        print("PASS integer and bitwise sources")

        # Phase A: capability report findings must match the known sources.
        rotation, first = capabilities_report(
            validator, root / "effects/rotation/rotation/effect.json"
        )
        _, second = capabilities_report(
            validator, root / "effects/rotation/rotation/effect.json"
        )
        if first != second:
            raise Failure("capability report is not deterministic for effects/rotation")
        expect_capabilities(
            "rotation capabilities",
            rotation,
            first,
            [
                (
                    lambda stages: any(
                        "gl_vertex_id" in stage["features"]
                        and "bitwise" in stage["features"]
                        for stage in pick_stages(stages, route="raster", stage="vertex")
                    ),
                    "no raster vertex stage reports gl_VertexID and bitwise operators",
                ),
                (
                    lambda stages: any(
                        stage["origin"] == "manifest vertex body"
                        for stage in pick_stages(stages, route="raster", stage="vertex")
                    ),
                    "no raster vertex stage is labelled as the manifest vertex body",
                ),
            ],
        )
        particles, _ = capabilities_report(
            validator, root / "sdk/examples/shaders/particles/effect.json"
        )
        expect_capabilities(
            "particles capabilities",
            particles,
            "",
            [
                (
                    lambda stages: any(
                        "transform_feedback" in stage["features"]
                        for stage in pick_stages(stages, route="raster")
                    ),
                    "no raster stage reports transform feedback",
                ),
            ],
        )
        compute, _ = capabilities_report(
            validator, root / "sdk/examples/shaders/compute-particles/effect.json", "auto"
        )
        expect_capabilities(
            "compute-particles capabilities",
            compute,
            "",
            [
                (
                    lambda stages: any(
                        stage["route"] == "native"
                        and stage["stage"] == "compute"
                        and "uint" in stage["features"]
                        and "compute" in stage["features"]
                        for stage in stages
                    ),
                    "the native kernel stage does not report uint and compute",
                ),
                (
                    lambda stages: any(
                        "uint" in stage["features"]
                        for stage in pick_stages(stages, route="slibs")
                    ),
                    "no slibs kernel stage reports uint",
                ),
            ],
        )

        # Phase A: SPIR-V emission across the supported stages.
        spirv_expectation(validator, root / "sdk/examples/shaders/fade/effect.json", None, "fade [--spirv]", kernel=False)
        spirv_expectation(validator, root / "sdk/examples/shaders/particles/effect.json", None, "particles [--spirv]", kernel=False)
        spirv_expectation(validator, root / "sdk/examples/shaders/compute-stencil/effect.json", None, "compute-stencil [--spirv]", kernel=True)
        spirv_expectation(validator, root / "sdk/examples/shaders/compute-particles/effect.json", None, "compute-particles [--spirv]", kernel=True)
        spirv_expectation(validator, root / "effects/rotation/rotation/effect.json", None, "rotation [--spirv]", kernel=False)
    except Failure as failure:
        print(f"FAIL: {failure}", file=sys.stderr)
        return 1
    except (OSError, subprocess.SubprocessError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        return 1

    print("PASS: offline shader validation")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))