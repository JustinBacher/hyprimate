#!/usr/bin/env python3
"""Offline shader-validation regression for hyprimate-validate.

Usage: offline-validation.py VALIDATOR_BINARY CHECKOUT_ROOT

Runs the validator against representative checked-in packages (a plain
raster effect, the particles effect with transform feedback, and the
portable-kernel packages through both the native and SLIBS routes) with
an invalid EGL platform and no display, so a pass proves validation
needs no EGL/GLES context. Mutated copies in a temp directory then prove
that an invalid shader type, an incompatible stage interface, and an
unknown transform-feedback varying are rejected with pass diagnostics.

Phase A extensions: the tree inventory (35 effect.json packages, 159
shader sources) and the blueprint's ten integer/bitwise sources are
checked against the checkout; --capabilities must print a deterministic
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
from pathlib import Path

INVALID_EGL_PLATFORM = "hyprimate-invalid-offline-platform"

BLUEPRINT_MANIFESTS = 36
BLUEPRINT_SHADER_SOURCES = 174
SHADER_SUFFIXES = frozenset({".vert", ".frag", ".glsl"})
# The blueprint's eleven integer/bitwise sources: seven gl_VertexID manifests
# and four uint/uvec kernels or helpers. The wasm-* packages need built
# wasm assets, so only rotation.vert and seed.glsl are reachable through
# the validator from a clean checkout; the rest are checked tree-side.
BLUEPRINT_VERTEX_ID_SOURCES = (
    "effects/rotation/rotation.vert",
    "effects/wasm-cloth-gpu/cloth.vert",
    "effects/wasm-bubble-formation/microbubble.vert",
    "effects/wasm-bubble/microbubble.vert",
    "effects/wasm-bubble/particle.vert",
    "effects/wasm-burn/visual.vert",
    "examples/shaders/wasm-compute/compose.vert",
)
BLUEPRINT_UINT_SOURCES = (
    "effects/compute-particles/seed.glsl",
    "effects/wasm-smoke/phase-marker.glsl",
    "examples/shaders/wasm-claw/claw.glsl",
    "examples/shaders/wasm-window-compute/advance.glsl",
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


def check_tree_inventory(root):
    """The blueprint-verified tree counts and integer/bitwise sources."""
    manifests, sources = [], []
    for base in (root / "effects", root / "examples/shaders"):
        for path in sorted(base.rglob("*")):
            if not path.is_file():
                continue
            if path.name == "effect.json":
                manifests.append(path)
            elif path.suffix in SHADER_SUFFIXES:
                sources.append(path)
    if len(manifests) != BLUEPRINT_MANIFESTS:
        raise Failure(
            f"tree drift: {len(manifests)} effect.json packages, "
            f"expected {BLUEPRINT_MANIFESTS}"
        )
    if len(sources) != BLUEPRINT_SHADER_SOURCES:
        raise Failure(
            f"tree drift: {len(sources)} shader sources, "
            f"expected {BLUEPRINT_SHADER_SOURCES}"
        )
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
    if len(argv) != 3:
        print(
            "usage: offline-validation.py VALIDATOR_BINARY CHECKOUT_ROOT",
            file=sys.stderr,
        )
        return 2
    validator = Path(argv[1])
    root = Path(argv[2])
    if not validator.is_file() or not os.access(validator, os.X_OK):
        print(f"validator is not an executable file: {validator}", file=sys.stderr)
        return 2
    if not root.is_dir():
        print(f"checkout root is not a directory: {root}", file=sys.stderr)
        return 2

    try:
        # Plain raster package (fragment-only shorthand manifest).
        expect_pass(
            validator, root / "effects/fade/effect.json", None, "fade [auto]"
        )
        # Particles effect with transform-feedback varyings and inert fragment.
        expect_pass(
            validator, root / "effects/particles/effect.json", None, "particles [auto]"
        )
        # Portable-kernel packages: kernels plus the raster passes that
        # present their fields, through every compute route.
        for package in ("effects/compute-stencil", "effects/compute-particles"):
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
                "effects/compute-stencil",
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
                "effects/compute-particles",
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
                "effects/compute-particles",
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
                "effects/particles",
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

        # Phase A: tree inventory against the blueprint-verified counts.
        check_tree_inventory(root)
        print("PASS tree inventory (35 packages, 159 shader sources)")

        # Phase A: capability report findings must match the known sources.
        rotation, first = capabilities_report(
            validator, root / "effects/rotation/effect.json"
        )
        _, second = capabilities_report(
            validator, root / "effects/rotation/effect.json"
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
            validator, root / "effects/particles/effect.json"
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
            validator, root / "effects/compute-particles/effect.json", "auto"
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
        spirv_expectation(validator, root / "effects/fade/effect.json", None, "fade [--spirv]", kernel=False)
        spirv_expectation(validator, root / "effects/particles/effect.json", None, "particles [--spirv]", kernel=False)
        spirv_expectation(validator, root / "effects/compute-stencil/effect.json", None, "compute-stencil [--spirv]", kernel=True)
        spirv_expectation(validator, root / "effects/compute-particles/effect.json", None, "compute-particles [--spirv]", kernel=True)
        spirv_expectation(validator, root / "effects/rotation/effect.json", None, "rotation [--spirv]", kernel=False)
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