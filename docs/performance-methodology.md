# Performance Methodology

Each animation Wiki page pairs its visual preview with an automatically generated performance profile derived from standardized benchmarks against the stock Hyprland compositor.

## Frame-Budget Consumption vs. Hardware Utilization

Hyprimate profiles report **frame-budget consumption**, not CPU or GPU utilization percentages:

- **Frame-budget consumption (`%`)** is the measured execution time divided by one refresh period at the reference refresh rate (`16.67 ms` at `60 Hz`, `8.33 ms` at `120 Hz`):

  ```text
  frame_budget_% = (execution_time_ms / (1000 / refresh_hz)) * 100
  ```

- **Hardware utilization (`%`)** (such as `nvidia-smi` or CPU load monitors) fluctuates with dynamic clock scaling, power states, and unrelated background processes. A GPU idling at 300 MHz can report 40% utilization for a sub-millisecond shader, while a boosted GPU reports 4% for the exact same frame work.
- Because frame-budget consumption is based on execution time, it directly represents how much of each display interval is spent preparing and rendering a frame. On faster hardware the percentage is smaller; on slower or integrated hardware it is proportionally larger, and higher refresh rates narrow the frame period proportionally.

## Reading the Concentric Gauges

Each profile shows two concentric open circular gauges with the reference resolution and refresh rate centered inside:

- **Outer ring (blue):** CPU frame-budget consumption.
- **Inner ring (purple):** GPU frame-budget consumption.
- **Gray segment:** Stock compositor baseline performing the identical window or workspace workload with Hyprimate disabled.
- **Colored segment:** Additional frame-budget consumption added by the Hyprimate animation at default settings.
- **Right-hand metrics:** Additional CPU/GPU frame-budget percentage paired with right-aligned estimated additional **RAM** and **VRAM** consumption in MB.

Animations that meet the objective resolution-sensitivity criteria animate smoothly through `1080p → 1440p → 4K` measurements before settling back at `1080p`. Users with `prefers-reduced-motion: reduce` enabled (or static SVG viewers) see the settled `1080p` state immediately with no animation.

## Standardized Benchmark Protocol

All measurements are collected automatically via `python3 tools/perf_profiles.py bench` inside an isolated, hardware-backed headless Hyprland session (`tests/nested/smoke_gpu_session.py`) with `HYPRIMATE_OUTPUT_TIMING=1` and Hyprimate's built-in profiler (`hyprctl hyprimate:profile`):

- **Resolutions tested:** 1080p (`1920×1080`), 1440p (`2560×1440`), 4K (`3840×2160`) at `60 Hz`.
- **Stock baseline pairing:** At every resolution, an identical scripted workload runs with Hyprimate animations disabled (`window.enabled = false`, `workspace.enabled = false`) and then with the target animation enabled at default settings.
- **Window animation workload:** Standardized single-window open, drag/move trajectory, and close sequence using a floating window occupying `50% × 55%` of the output at each resolution, with compositor blur and shadows disabled so measurements isolate the animation itself.
- **Workspace transition workload:** Standardized two-workspace round-trip transitions with consistent window layouts on both workspaces.
- **Base engine (idle) measurement:** Measures compositor RSS and VRAM before vs. after loading `hyprimate.so` (with animations enabled but none running), plus `output_timing` frame CPU/GPU deltas during steady non-animating compositor frames.
- **CPU measurement:** Calling-thread frame CPU delta over stock (`output_timing.thread_cpu` p50) plus any background worker-thread simulation CPU time per active frame (`Paper`, `Cloth`).
- **GPU measurement:** Hardware GPU execution time measured via asynchronous `GL_EXT_disjoint_timer_query` (`frame_gpu_query_sum` / `gpu` p50) cross-checked against whole-frame output drain deltas (`output_timing.wall` vs. stock).
- **RAM & VRAM measurement:** Additional memory combines Hyprimate's tracked per-animation peak resource accounting (`known_cpu_resource_peak_bytes`, `known_gpu_resource_peak_bytes`) with observed compositor RSS / DRM VRAM deltas over the stock baseline. Tracked resource peaks are honest lower bounds and exclude opaque driver caches.

## Resolution Sensitivity & Cost-Driver Conditions

Cost-driver conditions beneath each profile are derived objectively from measurements and configuration schema metadata—never subjective ratings:

- **Resolution-sensitive:** Triggered automatically when moving from `1080p` to `4K` increases additional GPU frame-budget consumption by at least `4.0` percentage points, increases additional CPU frame-budget consumption by at least `5.0` percentage points, or increases GPU frame-budget consumption by at least `2.5` percentage points with a `2.0×` or greater relative increase.
- **Quality-sensitive:** The animation exposes user settings (such as `sampling_quality`, `simulation_quality`, `count`, `density`, or `gap_fill_blur`) that increase shader or simulation work above defaults.
- **Worker-threaded:** Simulation work runs asynchronously on a dedicated background CPU worker thread.
- **Window-size-sensitive:** Fragment shading area scales directly with the animating window's screen footprint.
- **Capture pass:** Workspace transitions perform offscreen workspace or layer capture passes.

## Reference Snapshot Environment

| Field | Value |
|---|---|
| Recorded at | `2026-12-15T14:19:37Z` |
| Git commit | `5a3a6a0` |
| Compositor | `Hyprland (isolated headless GPU session)` |
| CPU | `AMD Ryzen 5 5600X 6-Core Processor` |
| GPU | `NVIDIA GeForce RTX 2070 SUPER` |
| Driver | `NVIDIA 620.85.02` |

## Summary Table (`1080p` / `1440p` / `4K` @ `60 Hz`)

| Animation | Domain | CPU (+1080p / +4K) | GPU (+1080p / +4K) | RAM (+1080p) | VRAM (+1080p / +4K) | Conditions |
|---|---|---|---|---|---|---|
| [Liquid](Liquid) | window | +4% / +5% | +1% / +2% | +2 MB | +6 MB / +12 MB | Window-size-sensitive |
| [Paper](Paper) | window | +5% / +11% | +2% / +10% | +3 MB | +14 MB / +42 MB | Resolution-sensitive, Quality-sensitive, Worker-threaded |
| [Cloth](Cloth) | window | +5% / +5% | +3% / +3% | +10 MB | +50 MB / +134 MB | Worker-threaded |
| [Swarm](Swarm) | window | +15% / +22% | +3% / +4% | +4 MB | +95 MB / +338 MB | Resolution-sensitive, Quality-sensitive |
| [Bubble](Bubble) | window | +12% / +23% | +5% / +17% | +7 MB | +62 MB / +172 MB | Resolution-sensitive, Quality-sensitive, Window-size-sensitive |
| [Smoke](Smoke) | window | +8% / +17% | +5% / +11% | +7 MB | +79 MB / +284 MB | Resolution-sensitive, Quality-sensitive, Window-size-sensitive |
| [Burn](Burn) | window | +4% / +9% | +1% / +4% | +10 MB | +70 MB / +173 MB | Resolution-sensitive, Quality-sensitive, Window-size-sensitive |
| [Construction](Construction) | window | +4% / +5% | +2% / +2% | +11 MB | +52 MB / +116 MB | — |
| [Rotation](Rotation) | workspace | +7% / +22% | +4% / +18% | <1 MB | +87 MB / +348 MB | Resolution-sensitive, Quality-sensitive, Capture pass |
| [Planet Hop](Planet-Hop) | workspace | +6% / +14% | +3% / +10% | <1 MB | +119 MB / +475 MB | Resolution-sensitive, Quality-sensitive, Capture pass |
| [Cube](Cube) | workspace | +1% / +4% | <1% / +3% | <1 MB | +32 MB / +127 MB | Resolution-sensitive, Capture pass |
| [Lava](Lava) | workspace | +6% / +20% | +5% / +19% | <1 MB | +32 MB / +127 MB | Resolution-sensitive, Quality-sensitive, Capture pass |

## Base Engine (Idle) Snapshot

Measured at `1080p · 60 Hz` with `hyprimate.so` loaded and animations enabled, while no animation is active:

| Metric | Additional overhead over stock compositor |
|---|---|
| CPU frame budget | `+0%` (`+0.000 ms`) |
| GPU frame budget | `<1%` (`+0.011 ms`) |
| Resident RAM | `+15 MB` |
| Resident VRAM | `+0 MB` |
