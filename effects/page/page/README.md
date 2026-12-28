# Page Turn workspace effect

Turns between workspaces like flipping a page in a book (inspired by Funtouch OS
page/book slide transitions). Uses the two full workspace composite captures and
the travel direction supplied by the standard shader ABI; no WASM runtime is
required.

This package is standalone: it has no built-in `workspace.style` entry and no
installed bundled selector. Select it explicitly with an absolute path to its
manifest, `effects/page/page/effect.json`:

```lua
-- Requires workspace.enabled. Absolute, relative and ~/ paths are accepted.
-- workspace.effect = "/absolute/path/to/effects/page/page/effect.json"
-- workspace.effect_duration = 650 -- milliseconds; zero uses the native path
-- workspace.effect_parameters = '{"variant":1,"curl":0.55,"shadow":0.65,"tilt":0.25}'
```

A custom `workspace.effect` with a positive `effect_duration` takes precedence over
`workspace.style`. Leave `workspace.effect_parameters` unset (or `"{}"`) to use the
defaults below.

Parameters (`workspace.effect_parameters` JSON object keys):

- `variant`: integer `0` (`curl`, default) peels the page across the screen
  with a cylindrical roll, paper backing, and subtle ink bleed-through; `1`
  (`flip`) turns the page over a center spine like an open book spread.
- `curl`: float `0..1` (default `0.55`) — roll radius in `curl` mode or
  flexible bow bend in `flip` mode.
- `shadow`: float `0..1` (default `0.65`) — depth of fold crease, cast shadow,
  and paper lighting.
- `tilt`: float `0..1` (default `0.25`) — diagonal corner lift slant in `curl`
  mode or 3D perspective depth in `flip` mode.
- `direction`: integer `0`..`1` (default `0`) — which side the turn starts from when `travel` is forward: `0` turns from the right edge toward the left (the original behavior), `1` turns from the left edge toward the right. Negative `travel` starts from the opposite edge. Values outside `0`..`1` are rejected.
- `rotation`: float `-360..360` (default `0`) — degrees added to the turn angle, which is `rotation + 180 * direction`. The turn rotates about the actual screen centre and is aspect-correct on rectangular outputs. `+90` runs top-to-bottom, `-90` runs bottom-to-top (both with the default `direction: 0`), and `direction` `1` with `rotation` `-45` is the same turn as `direction` `0` with `rotation` `135`. Values outside `-360..360` are rejected.

Rotation keeps the turn centred and uses pixel proportions, not square UV coordinates. For a top-left to bottom-right turn at 45° below horizontal, use `{"direction":0,"rotation":135}` (or `{"direction":1,"rotation":-45}`). The exact corner-to-corner diagonal of a 16:9 screen is about 29.36° below horizontal: use `{"direction":0,"rotation":150.64}` or `{"direction":1,"rotation":-29.36}`. Curl travel is fitted to the actual screen corners, and folded paper is clipped to the screen-shaped page rather than a larger rotated bounding box.

Keys and types are validated against `effect.json` when the selection is
applied. If preparation of an explicit package fails, a new turn uses ordinary
Hyprland motion, not the built-in style or the previous package (see
`docs/shaders.md`).

GPU tests: `effects/page/tests/PagePackageTests.cpp` renders the real shader
through the GLES runtime and checks pixels for both variants, both directions
and several rotations (including the screen corner-to-corner diagonal) under both
travel signs, the endpoints, which edge of the frame shows the source
early and the destination late, a flat flip leaf, mid-turn coverage, parameter
influence, early visible corner contact, clipping outside the true page, fractional and full rotations, the 16:9/9:16 fixtures, the default direction, rotation and direction validation.
It is not wired into CMake. Run it with `effects/page/tests/run_page_package_tests.sh <cmake-build-dir>`; the build directory must already have the rotation-package-tests target built, and the script reuses its flags and link line. The normal run checks the 16:9 fixture; run the resulting binary with `PAGE_TEST_PORTRAIT=1` to check the 9:16 fixture.
