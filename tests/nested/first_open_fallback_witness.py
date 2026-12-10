#!/usr/bin/env python3
"""Witness first-Open package-fault fallback to the built-in style on stock.

Contract under test (per style: Liquid, Construction, Bubble): a valid
selected package whose guest traps during the first Open must hand that
same window to the built-in style (built-in draws positive, shader zero);
later windows stay latched to the built-in style without a second
fallback warning; a missing bundle already routes the same way; healthy
bundles (same style and cross-style) still draw as shader with zero
built-in frames and no fallback warning.

On unfixed stock code the first Open fault shows no built-in draws (the
window is left plain), so this fails with the exact observed counts. The
missing-bundle case is the positive control and already passes on stock.

Manifests supplied as arguments must point at built package directories.
Trap copies are private per session; supplied manifests are never mutated.

Invocation::

    python3 tests/nested/first_open_fallback_witness.py OUT \
        --plugin build/hyprimate.so \
        --liquid-package BUILT/liquid/effect.json \
        --construction-package BUILT/construction/effect.json \
        --bubble-package BUILT/bubble/effect.json \
        [--render-node /dev/dri/renderD128]

Prerequisites: stock nested-wayland backend (default), Hyprland/hyprctl/
grim on PATH, plugin built, and the existing stock render-node contract
(/dev/dri/renderD128, or pass --render-node explicitly). No HDMI or
drm-hardware changes.
"""
import argparse
import json
import shutil
import time
from pathlib import Path

import compute_evidence as evidence
from cube_package_evidence import configure
from swarm_open_evidence import trap_observe_module

STYLES = ("liquid", "construction", "bubble")
DURATIONS = {"liquid": 880, "construction": 1400, "bubble": 1400}


def require(condition, detail):
    if not condition:
        raise RuntimeError(detail)


def draw_counts(report, builtin):
    def total(style):
        return sum(int(row.get("drawn_frames", 0))
                   for row in report.get("styles", [])
                   if row.get("domain") == "window"
                   and row.get("style") == style
                   and row.get("operation") in ("shared", "open"))
    return {"builtin": total(builtin), "shader": total("shader")}


def configure_open(session, style, effect_path):
    duration = DURATIONS[style]
    edge = ',default_animation_edge="bottom"' if style == "liquid" else ""
    configure(session, f'workspace={{enabled=false}},window={{enabled=true,style="{style}",'
              f'movement={{enabled=false}},open={{enabled=true,options={{{style}={{duration={duration}{edge}}}}},'
              f'effect={json.dumps(str(effect_path))},effect_duration={duration}}},'
              'close={enabled=false,effect=""},move={effect=""},resize={effect=""}}')


def require_open_event(manifest, style):
    events = json.loads(Path(manifest).read_text()).get("events", [])
    require("open" in events,
            (style, "manifest declares no open event", str(manifest), events))


def make_trap_package(session, style, manifest):
    """Copy a built package privately and trap its observe export."""
    source = Path(manifest).resolve(strict=True)
    require_open_event(source, style)
    destination = session.out / (style + "-trap-package")
    shutil.copytree(source.parent, destination)
    manifest_copy = destination / source.name
    description = json.loads(manifest_copy.read_text())
    wasm_relative = description.get("wasm", {}).get("path")
    require(wasm_relative, (style, "manifest has no wasm.path",
                            str(manifest_copy)))
    wasm_path = (destination / wasm_relative).resolve()
    require(wasm_path.is_relative_to(destination.resolve()),
            (style, "wasm path escapes trap package", str(wasm_path)))
    require(wasm_path.is_file(),
            (style, "built wasm missing in trap copy", str(wasm_path)))
    original = wasm_path.read_bytes()
    trapped = trap_observe_module(original)
    require(trapped != original,
            (style, "trap helper did not change guest bytes"))
    wasm_path.write_bytes(trapped)
    return manifest_copy


def poll_profile(session, style, timeout):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if session.hypr.poll() is not None:
            raise RuntimeError("private compositor exited during profile poll")
        report = json.loads(session.hc("hyprimate:profile", "report"))
        if any(draw_counts(report, style).values()):
            return
        time.sleep(0.25)


def open_once(session, style, ident, effect_path, label, timeout):
    configure_open(session, style, effect_path)
    session.hc("hyprimate:profile", "start")
    client = session.open(ident)
    require(client is not None,
            (style, label, "fixture window did not map"))
    poll_profile(session, style, timeout)
    time.sleep(0.5)
    report = json.loads(session.hc("hyprimate:profile", "stop"))
    evidence.save(session.out / (style + "-" + label + "-profile.json"), report)
    session.snap(style + "-" + label)
    counts = draw_counts(report, style)
    session.close(ident)
    return {
        "style": style,
        "label": label,
        "effect": str(effect_path),
        "counts": counts,
        "profile": style + "-" + label + "-profile.json",
    }


def verify_style(session, style, manifests, timeout):
    healthy = Path(manifests[style]).resolve(strict=True)
    require_open_event(healthy, style)
    trap = make_trap_package(session, style, healthy)
    missing = session.out / (style + "-missing-effect.json")
    require(not missing.exists(),
            (style, "missing path must not exist", str(missing)))
    session.hc("eval", "hl.config({decoration={blur={enabled=false}}})")
    base = "first-open-" + style
    results = {}

    first = open_once(session, style, base + "-first", trap,
                      "first-bad", timeout)
    require(first["counts"]["builtin"] > 0
            and first["counts"]["shader"] == 0,
            (style, "first Open trap did not hand window to built-in "
             "style; stock fallback missing", first))
    results["first_bad_trap"] = first

    second = open_once(session, style, base + "-second", trap,
                       "second-latched", timeout)
    require(second["counts"]["builtin"] > 0
            and second["counts"]["shader"] == 0,
            (style, "latched second Open did not stay built-in", second))
    results["second_latched"] = second

    missed = open_once(session, style, base + "-missing", missing,
                       "missing", timeout)
    require(missed["counts"]["builtin"] > 0
            and missed["counts"]["shader"] == 0,
            (style, "missing bundle did not route to built-in style",
             missed))
    results["missing_bundle"] = missed

    good = open_once(session, style, base + "-healthy", healthy,
                     "healthy", timeout)
    require(good["counts"]["shader"] > 0 and good["counts"]["builtin"] == 0,
            (style, "healthy bundle did not stay package-owned after "
             "fault", good))
    results["healthy_same_style"] = good

    cross_style = STYLES[(STYLES.index(style) + 1) % len(STYLES)]
    cross_manifest = Path(manifests[cross_style]).resolve(strict=True)
    require_open_event(cross_manifest, cross_style)
    cross = open_once(session, cross_style, base + "-cross-healthy",
                      cross_manifest, "cross-healthy", timeout)
    require(cross["counts"]["shader"] > 0 and cross["counts"]["builtin"] == 0,
            (style, "fault poisoned healthy cross-style package",
             cross_style, cross))
    results["healthy_cross_style"] = cross
    results["cross_style_checked"] = cross_style
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--plugin", required=True, type=Path)
    parser.add_argument("--render-node", type=Path,
                        help="DRM render node (default: stock contract, "
                             "e.g. /dev/dri/renderD128)")
    parser.add_argument("--liquid-package", required=True, type=Path)
    parser.add_argument("--construction-package", required=True, type=Path)
    parser.add_argument("--bubble-package", required=True, type=Path)
    parser.add_argument("--runtime-root", type=Path,
                        default=Path("/var/tmp"))
    parser.add_argument("--poll-seconds", type=float, default=12.0)
    args = parser.parse_args()

    plugin = args.plugin.resolve(strict=True)
    manifests = {
        "liquid": args.liquid_package.resolve(strict=True),
        "construction": args.construction_package.resolve(strict=True),
        "bubble": args.bubble_package.resolve(strict=True),
    }
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    observations = {
        "plugin_sha256": evidence.construction.digest(plugin),
        "contract": "first-bad/latched/missing: builtin>0, shader==0; "
                    "healthy/cross-healthy: shader>0, builtin==0; "
                    "fallback warning scoped once per faulted bundle",
        "styles": {},
    }
    failures = {}
    for style in STYLES:
        style_out = out / style
        try:
            result = evidence.session_run(
                style_out, plugin, args.render_node, "native",
                lambda session, s=style: verify_style(
                    session, s, manifests, args.poll_seconds),
                runtime_root=args.runtime_root.resolve(strict=True))
            # Validate the flushed compositor log after shutdown, not buffered offsets.
            log = (style_out / "private-hyprland.log").read_text(errors="replace")
            require(log.count("shader open package backend faulted; falling back to the native renderer") == 1,
                    (style, "expected one Open fault-latch warning"))
            missing_line = "package backend for open:  unavailable, using the native renderer:"
            require(sum(missing_line in line and f"{style}-missing-effect.json" in line
                        for line in log.splitlines()) == 1,
                    (style, "expected one missing-package warning"))
        except RuntimeError as error:
            failures[style] = str(error)
            evidence.save(style_out / "failure.json",
                          {"style": style, "error": str(error)})
            continue
        observations["styles"][style] = result
    evidence.save(out / "observations.json", observations)
    require(not failures,
            ("first Open fallback witness failed", failures))
    print("First Open fallback witness written to %s" % out)


if __name__ == "__main__":
    main()
