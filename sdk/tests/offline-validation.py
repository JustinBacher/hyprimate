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
"""

import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

INVALID_EGL_PLATFORM = "hyprimate-invalid-offline-platform"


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


def run_validator(validator, manifest, route=None):
    command = [str(validator), str(manifest)]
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