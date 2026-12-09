# Configuration

Hyprimate works without any configuration. This page explains how to change it, then lists every setting in the [reference](#reference).

**On this page:** [Where settings go](#where-settings-go) · [Recipes](#recipes) · [Shared and per-animation settings](#shared-and-per-animation-settings) · [Choosing screen edges](#choosing-screen-edges) · [Style notes](#style-notes) · [Upgrading](#upgrading) · [Reference](#reference)

## Where settings go

Settings live in your Hyprland Lua config, under `plugin.hyprimate`. There are three groups:

| Group | What it controls |
|---|---|
| `window` | How windows open, close, move and resize. |
| `workspace` | Workspace transitions. |
| `wallpaper` | Shader wallpapers. |

```lua
hl.config({
    decoration = { wobble = { enabled = false } },   -- Hyprland's own wobble clashes with hyprimate
    plugin = { hyprimate = {
        window    = { style = "paper" },
        workspace = { enabled = true, style = "cube" },
    } },
})
```

> [!NOTE]
> The plugin registers its settings when it loads, so run `hyprpm reload` once before you add them to your config.

Check that Hyprland accepted them with `hyprctl configerrors` and `hyprctl getoption plugin:hyprimate:window:style`. Nested Lua tables map to colon-separated `hyprctl` keys, so `window.options.cloth.strength` is `plugin:hyprimate:window:options:cloth:strength`.

### Value types

| Type | Written as | Notes |
|---|---|---|
| Duration | a number of **milliseconds** | `1000` is one second. For opening, closing and workspace effects, `0` skips Hyprimate's animation and leaves Hyprland's own in place. Liquid and Swarm durations are unset by default, which keeps each animation's natural timing. |
| Amount | a number, usually `0` to `1` | `0` turns that part of the effect off. Strengths may go higher (up to `1.5`). The reference lists every range. |
| Color | `0xAARRGGBB` | Alpha first: `0xff000000` is opaque black, `0x00000000` is fully transparent. |
| Choice | a quoted string | For example `"bottom"`. The reference lists the allowed values. |
| Switch | `true` or `false` | |

## Recipes

**Turn individual animations off**

```lua
window = {
    open     = { enabled = false },   -- windows appear normally
    movement = { enabled = false },   -- windows move normally
},
-- window = { enabled = false } turns all window animations off
```

**Show window animations during workspace switches** (off by default)

```lua
window = { during_workspace_switch = true },
```

**Change the speed**

```lua
window = {
    style = "paper",
    options = { paper = { duration = 800 } },                -- opening and closing
    close   = { options = { paper = { duration = 300 } } },  -- but closing is faster
},
```

**Tint the smoke and make it denser**

```lua
window = { style = "smoke", options = { smoke = { color = 0xff7aa2f7, density = 1.5 } } },
```

**Pick the swarm creature and how many there are** (`bird`, `cat` or `spider`)

```lua
window = { style = "swarm", options = { swarm = { sprite = "cat", count = 120 } } },
```

**Make paper glide instead of flutter while you drag it**

```lua
window = { style = "paper", options = { paper = { move = { style = "glide" } } } },
```

**Use a different workspace transition**

```lua
workspace = { enabled = true, style = "planet_hop", options = { planet_hop = { planet_layout = "solar_system" } } },
```

Planet Hop and Lava have their own guides: [Planet Hop](planet-hop.md), [Lava](lava.md). Both are still a work in progress.

## Shared and per-animation settings

Each window style has one **shared** table, `window.options.<style>`, that applies to moving, opening and closing. To change a value for one animation only, set it in that animation's own table:

| To change | Set it under |
|---|---|
| Opening only | `window.open.options.<style>` |
| Closing only | `window.close.options.<style>` |
| Moving only | `window.movement.options.<style>` |

If you leave a shared setting unset, each animation uses its own default, which is why the reference sometimes lists several defaults for one setting. Values you set are limited to the range the animation accepts.

```lua
window = { options = { bubble = { duration = 800 } },                 -- every bubble animation
           close   = { options = { bubble = { duration = 300 } } } }  -- except closing
```

A few settings exist for only one animation, such as the bubble foam used while opening (`window.open.options.bubble`). The reference lists them under **Opening only**, **Closing only** or **While moving only**.

## Choosing screen edges

Liquid, Cloth and Swarm can enter and leave through screen edges.

- **Liquid and Cloth.** The first window on a workspace opens from `default_animation_edge`. Later tiled windows open from the screen edge on the side where they appear; floating windows, and windows with no clear neighbour, use the nearest valid edge. For closing, `side` decides: `"auto"` uses the side where the window appeared, `"nearest"` the nearest valid edge, `"origin"` the edge it opened from, or give `"top"`, `"bottom"`, `"left"` or `"right"`. An unusable edge falls back to the normal choice. `default_animation_edge` also applies to the last window on a workspace when `side` is `"auto"`. Set `edge_bounds` to `"work_area"` to use the edges of the area inside your bars instead of the screen edges.
- **Cloth** opens in place but remembers the same opening edge as Liquid. When closing it always travels past the real monitor boundary before it disappears, even with `edge_bounds = "work_area"`.
- **Swarm** can use several edges at once: each creature picks one at random, and a random point along it. A window that is alone on its workspace (the first to open, the last to close) uses `lone_window_sides`, a comma-separated list such as `"top,left"`, or `"all"`, which overrides anything listed with it. Otherwise a tiled window uses the screen edges facing away from its neighbours, both when opening and closing; a window wedged between neighbours uses its free edges, and floating windows use the nearest edge. Swarm always uses the monitor's own edges.

## Style notes

> [!NOTE]
> **Work in progress:** Planet Hop, Burn and Lava are still being developed. Their behavior and settings may change.

**Paper movement.** `stiffness`, `inertia` and `settle_damping` under `window.options.paper` shape how paper behaves while you move or resize it. `move.style` picks `"flutter"` (lifted into the air) or `"glide"` (kept close to the desktop), each with its own `move.flutter`, `move.glide` and `resize` tables. These are not per-animation settings. Opening and closing keep their own defaults unless you set `paper_stiffness` and `settling`: when both a `paper_stiffness` and a `stiffness` are set, `paper_stiffness` wins, and likewise `settling` over `settle_damping`. A per-animation value wins over the shared one.

**Swarm while dragging.** The creatures keep wandering while you hold a window still during a drag. `wander` controls this; zero keeps the formation steady when the pointer pauses. When you let go, they settle back into the window.

**Bubble opening.** The settings under `window.open.options.bubble` (`count`, `birth_rate` and friends) shape the foam of small bubbles from which the window bubble grows, and only apply to opening. Shared settings such as `duration` still work as usual.

**Lava.** Set `workspace.enabled = true` and `workspace.style = "lava"`. Under `workspace.options.lava`, `variant` picks the material and `window_behavior` decides whether windows melt with the desktop or burn away. The eight shared controls apply to every material; only the table named by `variant` is used. See [Lava](lava.md) for examples and limits.

**Custom effects.** `effect`, `effect_parameters` and `effect_duration` (for `window.open`, `window.close`, `window.move`, `window.resize`, `workspace` and `wallpaper`) load an [effect package](shaders.md) in place of a built-in style.

## Upgrading

- **From `liquid-glass`:** the plugin is now `hyprimate`. Update your hyprpm entry and your Lua config, and use `plugin:hyprimate:*` keys; the old keys are no longer registered.
- **Swarm:** `creature` is now `sprite` and `responsiveness` is now `agility`. Update both the shared settings and any per-animation overrides.
- **Durations** are in milliseconds with no upper limit. If you have values in seconds, multiply them by 1000 (`0.6` becomes `600`), including workspace Rotation.

<!-- BEGIN GENERATED CONFIGURATION -->
## Reference

**Jump to:** [Window animations](#window-animations) | [Custom shader effects](#custom-shader-effects) | [Liquid](#liquid) | [Cloth](#cloth) | [Paper](#paper) | [Bubble](#bubble) | [Swarm](#swarm) | [Smoke](#smoke) | [Burn](#burn) | [Construction](#construction) | [Workspace transitions](#workspace-transitions) | [Rotation](#rotation) | [Planet Hop](#planet-hop) | [Cube](#cube) | [Lava](#lava) | [Wallpaper effects](#wallpaper-effects) | [Complete default configuration](#complete-default-configuration)

### Window animations

Lua table: `window`.

| Setting | Default | Values | What it does |
|---|---|---|---|
| `enabled` | `true` | `true`, `false` | Turns window movement, opening and closing effects on or off. |
| `during_workspace_switch` | `false` | `true`, `false` | Shows window effects during workspace switches. When off, windows use Hyprland's normal appearance where available until the switch ends. |
| `style` | `"liquid"` | `liquid`, `paper`, `cloth`, `swarm`, `bubble`, `smoke`, `burn`, `construction` | Chooses the window animation: `liquid` flows like water, `paper` crumples, `cloth` drapes like a curtain, `swarm` scatters into little creatures, `bubble` becomes a soap bubble, `smoke` turns to smoke, `burn` burns away like a page, and `construction` has a tiny crew build the window. |
| `movement.enabled` | `true` | `true`, `false` | Turns window movement effects on or off without changing opening or closing effects. |
| `movement.workspace_movement` | `true` | `true`, `false` | Lets workspace slides trigger window movement effects. Turning this off does not affect ordinary movement, opening or closing. |
| `open.enabled` | `true` | `true`, `false` | Turns the selected window opening effect on or off without affecting movement. |
| `close.enabled` | `true` | `true`, `false` | Turns the selected window closing effect on or off without affecting movement. When off, Hyprland handles closing normally. |

### Custom shader effects

Lua table: `window`.

| Setting | Default | Values | What it does |
|---|---|---|---|
| `open.effect` | `""` | text | Replaces the built-in opening style with a custom shader effect package. Give the path to its `effect.json`; an empty string uses `window.style`. |
| `close.effect` | `""` | text | Replaces the built-in closing style with a custom shader effect package. Give the path to its `effect.json`; an empty string uses `window.style`. |
| `open.effect_parameters` | `"{}"` | text | Changes the opening shader effect using JSON text that overrides parameters declared by its package. |
| `close.effect_parameters` | `"{}"` | text | Changes the closing shader effect using JSON text that overrides parameters declared by its package. |
| `open.effect_duration` | `600` | 0–60000 | Sets how long the custom opening effect lasts, in milliseconds. Zero falls back to Hyprland's own opening animation. |
| `close.effect_duration` | `600` | 0–60000 | Sets how long the custom closing effect lasts, in milliseconds. Zero falls back to Hyprland's own closing animation. |
| `move.effect` | `""` | text | Replaces the built-in movement style with a custom shader effect package. Give the path to its `effect.json`; an empty string uses `window.style`. |
| `move.effect_parameters` | `"{}"` | text | Changes the movement shader effect using JSON text that overrides parameters declared by its package. |
| `move.effect_duration` | `350` | 0–60000 | Sets how long the custom movement effect settles, in milliseconds. Zero falls back to Hyprland's own movement animation. |
| `resize.effect` | `""` | text | Replaces the built-in resize style with a custom shader effect package. Give the path to its `effect.json`; an empty string uses `window.style`. |
| `resize.effect_parameters` | `"{}"` | text | Changes the resize shader effect using JSON text that overrides parameters declared by its package. |
| `resize.effect_duration` | `350` | 0–60000 | Sets how long the custom resize effect settles, in milliseconds. Zero falls back to Hyprland's own resize animation. |

### Liquid

Shared by moving, opening and closing: `window.options.liquid`. To change a value for one animation only, set it under `window.open.options.liquid`, `window.close.options.liquid` or `window.movement.options.liquid`.

| Setting | Default | Values | What it does |
|---|---|---|---|
| `backend` | `"native"` | `native`, `package` | **Moving:** Chooses whether movement uses the native liquid renderer (`native`, the default) or its bundled effect package (`package`). A missing or faulting package falls back to the native renderer for this case only.<br>**Opening:** Chooses whether opening uses the native liquid renderer (`native`, the default) or its bundled effect package (`package`). A missing or faulting package falls back to the native renderer for this case only.<br>**Closing:** Chooses whether closing uses the native liquid renderer (`native`, the default) or its bundled effect package (`package`). A missing or faulting package falls back to the native renderer for this case only. |
| `strength` | `0.65` | 0–1.5 | **Moving:** Changes how much the window bends like liquid while moving. At zero it moves without bending.<br>**Opening:** Changes the size and bending of the liquid pop-out. Zero removes the pop-out.<br>**Closing:** Changes how much the window bends as it drains away. At zero it closes without the liquid animation. |
| `viscosity` | `0.75` | 0–1 | **Moving:** Changes how thick and cohesive the liquid looks as the window moves. Higher values make it resist flowing more. |
| `elasticity` | `0.5` | 0–1 | Changes how quickly the liquid window snaps back into shape. Higher values make it recover faster. |
| `momentum` | `0.5` | 0–1 | **Moving and opening:** Changes how much the liquid window keeps moving after movement stops. At zero it settles without overshooting.<br>**Closing:** Changes how quickly the window dives toward the edge as it closes. Higher values make the dive advance faster. |
| `variation` | `0.5` | 0–1 | **Moving:** Changes how much the liquid motion varies between windows and movements. Zero makes the motion identical. |
| `duration` | automatic | ≥ 0 | **Opening:** Changes how long the liquid pop-out takes, in milliseconds.<br>**Closing:** Changes how long the window takes to drain to the screen edge, in milliseconds. |
| `color` | `0xff000000` | `0xAARRGGBB` | **Opening and closing:** Changes the color of the liquid at the edge. A fully transparent color hides the liquid. |
| `default_animation_edge` | `"bottom"` | `bottom`, `top`, `left`, `right` | **Opening:** Chooses the preferred opening edge for the first window on a workspace. Later windows use their placement; if the chosen edge cannot be used, another valid edge is used.<br>**Closing:** Chooses the preferred closing edge for the last window on a workspace when `side` is `auto`. Other windows use their placement; if the chosen edge cannot be used, another valid edge is used. |
| `edge_bounds` | `"screen"` | `screen`, `work_area` | **Opening and closing:** Chooses whether the liquid uses the screen edges or the edges of the work area, which is the screen minus bars and reserved areas. |
| `emerge_drag` | `0.5` | 0–1 | **Opening:** Changes how much the opening liquid pulls the window as it pops out. Zero makes the pop-out rigid. |
| `side` | `"auto"` | `auto`, `nearest`, `origin`, `top`, `bottom`, `left`, `right` | **Closing:** Chooses where the window drains away: `auto` uses the side where it appeared, `nearest` the nearest valid edge, `origin` the edge it opened from, or a fixed edge. An unusable choice falls back to normal edge selection. |
| `splash` | `true` | `true`, `false` | **Closing:** Shows a small splash at the edge where the window closes. Turning this off removes the closing liquid. |

### Cloth

Shared by moving, opening and closing: `window.options.cloth`. To change a value for one animation only, set it under `window.open.options.cloth`, `window.close.options.cloth` or `window.movement.options.cloth`.

| Setting | Default | Values | What it does |
|---|---|---|---|
| `backend` | `"native"` | `native`, `package` | **Moving:** Chooses whether movement uses the native cloth renderer (`native`, the default) or its bundled effect package (`package`). A missing or faulting package falls back to the native renderer for this case only.<br>**Opening:** Chooses whether opening uses the native cloth renderer (`native`, the default) or its bundled effect package (`package`). A missing or faulting package falls back to the native renderer for this case only.<br>**Closing:** Chooses whether closing uses the native cloth renderer (`native`, the default) or its bundled effect package (`package`). A missing or faulting package falls back to the native renderer for this case only. |
| `strength` | `0.65` | 0–1.5 | **Moving:** Changes how much the window bends like cloth while moving. At zero it moves without bending. |
| `springiness` | `0` | 0–1 | **Moving:** Changes how much the curtain's top edge gathers and springs back horizontally while moving. Zero keeps the top stiff; the lower curtain remains free-flowing. |
| `gravity` | `1` | 0–3 | **Moving:** Changes how strongly the moving cloth falls. Zero turns gravity off, and lower values let it lift more easily; opening and closing are unaffected. |
| `flutter` | `0.5` | 0–1 | **Moving:** Changes the ripples caused by gusts in the cloth. Zero removes the gusts, but movement still bends the window.<br>**Opening and closing:** Changes the gusts that ripple the cloth. Zero removes flutter, but gravity still moves the window. |
| `shading` | `0.7` | 0–1 | Changes the light and shadow on the cloth folds. Zero removes the lighting. |
| `shine` | `0` | 0–1 | Changes the highlights on the cloth folds. Zero removes them. |
| `variation` | `0.5` | 0–1 | Changes how much the cloth motion varies between windows. Zero gives every window the same motion. |
| `duration` | opening `1000`, closing `900` | ≥ 0 | **Opening:** Changes how long the gathered curtain takes to spread from its top edge and settle flat, in milliseconds.<br>**Closing:** Changes how long the curtain's top edge takes to carry it beyond the selected screen edge, in milliseconds. |
| `default_animation_edge` | `"bottom"` | `bottom`, `top`, `left`, `right` | **Opening:** Chooses the opening edge remembered for the first window on a workspace when the closing `side` is `origin`. Later windows use their placement; the cloth itself still opens in place.<br>**Closing:** Chooses the preferred closing edge for the last window on a workspace when `side` is `auto`. If the chosen edge cannot be used, another valid edge is used. |
| `edge_bounds` | `"screen"` | `screen`, `work_area` | **Opening:** Chooses whether the remembered opening edge uses the screen or the work area, which is the screen minus bars and reserved areas.<br>**Closing:** Chooses whether the closing edge is selected from the screen or the work area, which is the screen minus bars and reserved areas. The cloth still travels beyond the screen before disappearing. |
| `side` | `"auto"` | `auto`, `nearest`, `origin`, `top`, `bottom`, `left`, `right` | **Closing:** Chooses where the window leaves: `auto` uses the side where it appeared, `nearest` the nearest valid edge, `origin` the edge it opened from, or a fixed edge. An unusable choice falls back to normal edge selection. |

### Paper

Shared by moving, opening and closing: `window.options.paper`. To change a value for one animation only, set it under `window.open.options.paper` or `window.close.options.paper`.

| Setting | Default | Values | What it does |
|---|---|---|---|
| `backend` | `"package"` | `native`, `package` | **Opening:** Chooses whether opening uses the bundled paper effect package (`package`, the default since Paper retired under its waiver on 2026-12-09) or the native paper renderer (`native`, kept as the flag-selected fallback). A missing or faulting package falls back to the native renderer for this case only.<br>**Closing:** Chooses whether closing uses the bundled paper effect package (`package`, the default since Paper retired under its waiver on 2026-12-09) or the native paper renderer (`native`, kept as the flag-selected fallback). A missing or faulting package falls back to the native renderer for this case only. |
| `duration` | opening `600`, closing `500` | ≥ 0 | **Opening:** How long the paper ball takes to unfold into the window, in milliseconds.<br>**Closing:** How long the window takes to crumple into a paper ball and vanish, in milliseconds. |
| `crumpliness` | `0.6` | 0–1 | How strongly the window is gathered and creased into a paper ball. |
| `shading` | `0.7` | 0–1 | How strong the lighting and fold shadows appear on the paper. Zero leaves the folds unlit. |
| `variation` | `0.5` | 0–1 | How much the position, strength and timing of the crumpling vary between animations. Even at zero, animations differ slightly. |
| `fold_density` | `0.55` | 0–1 | How closely spaced the paper folds are. Lower values make broad folds; higher values make more closely spaced creases. |
| `paper_stiffness` | `0.72` | 0–1 | How strongly the paper resists bending and forming creases. If set, this overrides the shared `stiffness` for this animation. |
| `crumple_size` | `0.18` | 0.1–0.45 | How large the crumpled paper ball is relative to the window. Higher values make a larger ball. |
| `crumple_origin` | `"center"` | `center`, `random`, `cursor`, `left`, `right`, `top`, `bottom` | Where the paper gathers into a ball. `cursor` uses the nearest point on the window to the pointer; `random` chooses a different position. |
| `force_direction` | `"inward"` | `inward`, `directional`, `rotational` | How the paper gathers: `inward` pulls toward the chosen origin, `directional` favors one direction, and `rotational` adds twisting. |
| `rotation_intensity` | `0.22` | 0–1 | How much the paper twists as it is crumpled. |
| `settling` | `0.45` | 0–1 | How quickly paper motion settles and how much folded layers resist sliding. If set, this overrides the shared `settle_damping` for this animation. |
| `simulation_quality` | `"adaptive"` | `adaptive`, `low`, `medium`, `high` | How much detail appears in the paper folds. `adaptive` chooses the detail based on window size and current workload; higher detail can cost more performance. |
| `stiffness` | `0.75` | 0–1 | How strongly the window resists bending while moving or resizing. If set, this also supplies opening and closing stiffness unless those settings override it. |
| `inertia` | `0.45` | 0–1 | How long bends keep moving after the window changes direction or size. Zero minimizes leftover motion; higher values make it linger longer. |
| `settle_damping` | `0.8` | 0–1 | How quickly bends settle after the window moves or resizes. If set, this also supplies opening and closing settling unless those settings override it. |
| `move.style` | `"flutter"` | `flutter`, `glide` | How the window moves: `flutter` lifts and ripples it, while `glide` keeps it close to the desktop. |
| `move.flutter.air_resistance` | `0.65` | 0–1 | How much moving and changing direction bend the fluttering window as if caught by air. Zero removes this effect. |
| `move.flutter.intensity` | `0.5` | 0–1 | How strongly the window bends and ripples as it flutters during movement. Zero removes these bends but does not stop the window lifting. |
| `move.flutter.frequency` | `1.2` | 0.1–4 | How quickly ripples pass across the fluttering window. Higher values make them faster and closer together. |
| `move.flutter.lift` | `0.3` | 0–1 | How far the fluttering window appears to lift from the desktop, including its shadow. Zero keeps it at desktop level. |
| `move.flutter.torsion` | `0.4` | 0–1 | How much the fluttering window twists when it accelerates or changes direction. Zero turns off twisting. |
| `move.glide.friction` | `0.6` | 0–1 | How quickly bends and curls flatten while the window glides. Higher values make them settle sooner. |
| `move.glide.corner_lift` | `0.25` | 0–1 | How much the corners lift when the gliding window accelerates. Zero keeps them down. |
| `move.glide.edge_curl` | `0.3` | 0–1 | How much the leading edge curls as the window glides. Zero removes the curl. |
| `move.glide.shadow_separation` | `0.2` | 0–1 | How far the shadow appears from raised edges and corners while the window glides. Zero removes the separation. |
| `resize.fold_intensity` | `0.6` | 0–1 | How strongly the window buckles and folds as it is made smaller. Zero removes these folds. |
| `resize.curl_intensity` | `0.45` | 0–1 | How strongly the window edges curl as it is made larger. Zero removes these curls. |
| `resize.crease_density` | `0.5` | 0–1 | How close together folds appear when the window is made smaller. Lower values make broad folds; higher values make finer pleats. |

**Opening only** (`window.open.options.paper`)

| Setting | Default | Values | What it does |
|---|---|---|---|
| `unfold_tension` | `0.62` | 0–1 | How strongly the folded paper is pulled open as the window appears. |
| `crease_persistence` | `0.62` | 0–1 | How long creases remain visible as the paper unfolds. Higher values make them flatten more slowly. |

### Bubble

Shared by moving, opening and closing: `window.options.bubble`. To change a value for one animation only, set it under `window.open.options.bubble`, `window.close.options.bubble` or `window.movement.options.bubble`.

| Setting | Default | Values | What it does |
|---|---|---|---|
| `backend` | `"native"` | `native`, `package` | **Moving:** Chooses whether movement uses the native bubble renderer (`native`, the default) or its bundled effect package (`package`). A missing or faulting package falls back to the native renderer for this case only.<br>**Opening:** Chooses whether opening uses the native bubble renderer (`native`, the default) or its bundled effect package (`package`). A missing or faulting package falls back to the native renderer for this case only.<br>**Closing:** Chooses whether closing uses the native bubble renderer (`native`, the default) or its bundled effect package (`package`). A missing or faulting package falls back to the native renderer for this case only. |
| `strength` | `0.65` | 0–1.5 | **Moving:** How much the moving window's bubble film lags, ripples and overshoots. At zero the window moves without deforming. |
| `microbubbles` | `0.5` | 0–1 | **Moving:** How often small bubbles form along the moving window, especially behind it and during acceleration. They can join the trail, sink back or pop; zero forms none. |
| `trail` | `0.5` | 0–1 | **Moving:** How much soap film trails behind a fast-moving window before breaking apart. Zero leaves no trail. |
| `shape` | `"pillow"` | `pillow`, `ellipse`, `circle` | **Moving:** The shape the moving window pulls toward: `pillow` keeps straight sides with rounded corners, `ellipse` preserves the window's proportions, and `circle` makes a round disc. |
| `roundness` | `1` | 0–1 | **Moving:** How much the moving window changes toward its bubble shape at `shape_speed`. Zero keeps it rectangular; it returns to a rectangle when stopped. |
| `shape_speed` | `1200` | 100–6000 | **Moving:** The window speed in pixels per second at which the bubble shape reaches its full amount. Slower movement produces less change in shape. |
| `transparency` | `0.88` | 0–1 | **Moving:** How transparent the window becomes in bubble form. At zero its contents stay opaque; at one only the distorted desktop and bubble highlights and colors remain visible. The window returns to normal when movement settles. |
| `duration` | opening `1000`, closing `420` | ≥ 0 | **Opening:** How long the opening takes, in milliseconds. Small bubbles appear first, then the window bubble grows and settles into the window shape.<br>**Closing:** How long the bubble takes to thin, tear into strands and droplets, and disappear, in milliseconds. |

**Opening only** (`window.open.options.bubble`)

| Setting | Default | Values | What it does |
|---|---|---|---|
| `count` | `140` | 0–160 | The maximum number of small bubbles visible at once while the window opens. As bubbles merge or pop, new ones can appear; zero forms the window bubble without them. |
| `birth_rate` | `1` | 0.25–2 | How quickly small bubbles appear while the window opens. Higher values make the foam busier within the `count` limit. |
| `size_variation` | `0.75` | 0–1 | How much the starting sizes of small bubbles differ. Even at zero, bubbles can grow larger by merging. |
| `growth_variation` | `0.6` | 0–1 | How much small bubbles differ in how quickly they appear and grow. Even at zero, merging and pressure can make their growth speeds differ. |
| `interaction` | `1` | 0.25–2 | How strongly small bubbles push against and stick to each other and the growing window bubble. |
| `damping` | `1` | 0.5–2 | How quickly the small bubbles slow down. Higher values calm the foam sooner; lower values let bubbles keep moving longer. |
| `buoyancy` | `1` | 0–2 | How strongly small bubbles drift upward. Zero removes upward drift, but bubbles can still move with the liquid or when they touch. |
| `linger` | `0.5` | 0–1 | How long small bubbles last before popping. Higher values leave them around the opened window longer, but all pop within the animation duration. |

### Swarm

Shared by moving, opening and closing: `window.options.swarm`. To change a value for one animation only, set it under `window.open.options.swarm`, `window.close.options.swarm` or `window.movement.options.swarm`.

| Setting | Default | Values | What it does |
|---|---|---|---|
| `duration` | automatic | ≥ 0 | **Opening:** Changes how long the swarm takes to arrive and form the window, in milliseconds.<br>**Closing:** Changes how long the swarm takes to break up and leave the window, in milliseconds. |
| `lone_window_sides` | `"all"` | comma-separated list of: `top`, `bottom`, `left`, `right`; `all` selects every one | **Opening:** Chooses the screen sides creatures enter from for the first window on a workspace. Later windows use the side where they appear.<br>**Closing:** Chooses the screen sides creatures leave through for the last window on a workspace. Other windows use the side where they sit. |
| `sprite` | `"spider"` | text | Changes the creatures that carry the window. Use a sprite name from the sprites directory, with or without .png, or a PNG path; the image must have four columns and two rows of frames, with transparency shaping each creature. |
| `count` | `250` | 1–400 | Changes how many creatures carry each window. Fewer creatures carry larger pieces. |
| `speed` | `1400` | 100–6000 | Changes how fast the creatures travel, in pixels per second. |
| `stagger` | `0.6` | 0–3 | Spreads the creatures' arrivals or departures over this many seconds in random order. Moving a window releases them over half that time; zero makes them move together. |
| `cohesion` | `0.5` | 0–1 | Changes how closely nearby creatures travel together. Zero lets each find its own way. |
| `separation` | `0.5` | 0–1 | Changes how much creatures avoid and bump into each other. Zero lets them pass through each other. |
| `agility` | `0.5` | 0–1 | Changes how quickly creatures accelerate and turn. Higher values keep them together during faster movement; lower values let them spread out and trail farther behind. |
| `settling` | `0.5` | 0–1 | Changes how quickly creatures regroup and merge back into the window. Lower values make them mill about longer. |
| `wander` | `0.5` | 0–1 | Changes how much creatures wander and hesitate on their way. Zero makes them follow their routes steadily. |
| `variation` | `0.5` | 0–1 | Changes how much creatures differ in speed, grip and curved paths. Zero makes them travel straight and alike. |

### Smoke

Shared by moving, opening and closing: `window.options.smoke`. To change a value for one animation only, set it under `window.open.options.smoke`, `window.close.options.smoke` or `window.movement.options.smoke`.

| Setting | Default | Values | What it does |
|---|---|---|---|
| `backend` | `"native"` | `native`, `package` | **Moving:** Chooses whether movement uses the native smoke renderer (`native`, the default) or its bundled effect package (`package`). A missing or faulting package falls back to the native renderer for this case only.<br>**Opening:** Chooses whether opening uses the native smoke renderer (`native`, the default) or its bundled effect package (`package`). A missing or faulting package falls back to the native renderer for this case only.<br>**Closing:** Chooses whether closing uses the native smoke renderer (`native`, the default) or its bundled effect package (`package`). A missing or faulting package falls back to the native renderer for this case only. |
| `strength` | `0.85` | 0–1.5 | **Moving:** Changes how readily a moving window unravels into smoke. At zero, movement does not transform the window; opening and closing are unaffected. |
| `turbulence` | `0.65` | 0–1 | Changes the strength of rolling folds and curling wisps in the smoke. |
| `trail` | `0.65` | 0–1 | **Moving:** Changes how much window-colored smoke a moving window leaves behind. Zero stops new smoke from appearing in the trail; existing wisps still fade naturally. |
| `duration` | opening `1400`, closing `1600` | ≥ 0 | **Opening:** Sets how long smoke takes to gather and form the opening window, in milliseconds.<br>**Closing:** Sets how long the closing window takes to gather into smoke and leave, in milliseconds. Trailing wisps can fade briefly afterward. |
| `direction` | opening `"inside"`, closing `"bottom"` | `inside`, `top`, `bottom`, `left`, `right` | **Opening:** Chooses where opening smoke comes from: `inside` starts at a random point inside the window, while an edge streams smoke from that screen edge. An edge the window does not face uses liquid's opening-edge choice instead.<br>**Closing:** Chooses where closing smoke goes: `inside` gathers it at a random point in the window; an edge draws it toward that screen edge. An edge the window does not face uses liquid's closing-edge choice instead. |
| `color` | `0x00000000` | `0xAARRGGBB` | Tints the smoke body and wisps while retaining some window color. The color's alpha controls tint strength rather than smoke opacity; zero alpha uses the window's colors. |
| `density` | `1` | 0.25–2 | Changes how thick and layered the smoke looks. Lower values make the body lighter and wispier; thin outer smoke remains translucent. |
| `variation` | `0.5` | 0–1 | Changes how much the smoke's shape, movement, density and wisps vary between windows and animations. Zero makes animations alike while keeping natural motion and respecting the chosen directions. |

**While moving only** (`window.movement.options.smoke`)

| Setting | Default | Values | What it does |
|---|---|---|---|
| `drag_follow` | `0` | 0–1 | Changes how closely the main smoke body follows the pointer while dragging. At zero it lags and coasts; at 1 it follows exactly, while the loose tail remains unaffected. |
| `trail_length` | `0` | 0–2400 | Limits how far the smoke trail can extend beyond the main body, in pixels. Zero chooses the distance automatically. |
| `trail_lifetime` | `0` | 0–4000 | Sets how long trail smoke lasts, in milliseconds. Zero chooses a lifetime based on the trail amount; positive values below 100 milliseconds are treated as 100. |
| `trail_thickness` | `1` | 0.25–2.5 | Changes the width of the smoke trail without changing the main smoke body. |
| `reform` | `0.48` | 0.15–1.5 | Changes how long moving smoke takes to condense back into the window after movement stops, in seconds. |
| `settle_speed` | `1` | 0.1–2 | Changes how quickly the smoke body expands and reforms after moving or resizing stops. Higher values reform faster; opening and closing times stay the same. |
| `mass` | `0.45` | 0.15–1 | Changes the moving smoke body's size relative to the window. Smaller values make it contract into a denser mass that expands again when movement stops. |
| `roundness` | `0.7` | 0–1 | Changes the shape of the moving smoke body without changing its size. Zero keeps the window's rectangular proportions; higher values make it rounder. |

### Burn

> [!NOTE]
> Burn is a work in progress. Its behavior and settings may change.

Shared by moving, opening and closing: `window.options.burn`. To change a value for one animation only, set it under `window.open.options.burn`, `window.close.options.burn` or `window.movement.options.burn`.

| Setting | Default | Values | What it does |
|---|---|---|---|
| `backend` | `"native"` | `native`, `package` | **Moving:** Chooses whether movement uses the native burn renderer (`native`, the default) or its bundled effect package (`package`). A missing or faulting package falls back to the native renderer for this case only.<br>**Opening:** Chooses whether opening uses the native burn renderer (`native`, the default) or its bundled effect package (`package`). A missing or faulting package falls back to the native renderer for this case only.<br>**Closing:** Chooses whether closing uses the native burn renderer (`native`, the default) or its bundled effect package (`package`). A missing or faulting package falls back to the native renderer for this case only. |
| `duration` | opening `1000`, closing `1500` | ≥ 0 | **Opening:** Sets how long the opening takes to burn a hole that reveals the window, in milliseconds. Zero skips the plugin transition.<br>**Closing:** Sets how long the closing window takes to burn away, in milliseconds. Detached pieces cool separately; zero skips the plugin transition. |
| `variation` | `0.7` | 0–1 | Changes how unevenly the fire spreads across the window. |
| `fragment_density` | `0.55` | 0–1 | Changes how many pieces break away from the burning window or wallpaper. Zero stops the pieces. |
| `ember_density` | `0.65` | 0–1 | Changes how many glowing embers appear. Zero turns them off. |
| `wind_direction` | `0` | 0–360 | Changes the direction wind carries ash and debris, in degrees clockwise from the right. 90 points down and 270 points up; wind does not steer the fire. |
| `wind_strength` | `100` | 0–1000 | Changes wind speed in pixels per second, affecting ash and debris but not the fire's path. Light ash follows the wind more readily than paper; zero stops the wind. |
| `gravity_strength` | `300` | 0–1800 | Changes how quickly debris accelerates downward, in pixels per second squared. At zero, gravity does not pull it down. |
| `scorch_lifetime` | `1.4` | 0–10 | Sets how long a fresh scorch on the wallpaper cools before it begins to heal, in seconds. |
| `healing_duration` | `1.8` | 0.1–10 | Sets how long the scorched wallpaper takes to recover after cooling, in seconds. The wallpaper file is not changed. |

**Closing only** (`window.close.options.burn`)

| Setting | Default | Values | What it does |
|---|---|---|---|
| `closing_style` | `"curl"` | `consume`, `curl` | Changes how the closing window burns: `consume` burns it in place, while `curl` also bends its edges and exposed paper. |
| `debris_direction` | `"natural"` | `natural`, `fall`, `rise`, `wind` | Changes where closing debris travels: `natural` follows forces on each piece, `fall` goes down, `rise` goes up, and `wind` follows the wind. This does not steer the fire. |
| `curl_intensity` | `0.8` | 0–1 | Changes how strongly the burning edges bend when the closing style is `curl`. |

**While moving only** (`window.movement.options.burn`)

| Setting | Default | Values | What it does |
|---|---|---|---|
| `smoke_density` | `0.22` | 0–1 | Changes how much smoke rises from wallpaper newly scorched by a moving window. Zero removes the smoke but leaves the damage and falling pieces visible. |

### Construction

Shared by moving, opening and closing: `window.options.construction`. To change a value for one animation only, set it under `window.open.options.construction`, `window.close.options.construction` or `window.movement.options.construction`.

| Setting | Default | Values | What it does |
|---|---|---|---|
| `backend` | `"native"` | `native`, `package` | **Moving:** Chooses whether movement uses the native construction renderer (`native`, the default) or its bundled effect package (`package`). A missing or faulting package falls back to the native renderer for this case only.<br>**Opening:** Chooses whether opening uses the native construction renderer (`native`, the default) or its bundled effect package (`package`). A missing or faulting package falls back to the native renderer for this case only.<br>**Closing:** Chooses whether closing uses the native construction renderer (`native`, the default) or its bundled effect package (`package`). A missing or faulting package falls back to the native renderer for this case only. |
| `duration` | opening `620`, closing `850` | ≥ 0 | **Opening:** Sets how long the crew takes to build the opening window, in milliseconds.<br>**Closing:** Sets how long the crew takes to clear the closing window and let it collapse, in milliseconds. |
| `worker_size` | `1` | 0–2 | Changes the size of the workers relative to the window's shorter side. Zero hides the people without turning off the effect. |

**While moving only** (`window.movement.options.construction`)

| Setting | Default | Values | What it does |
|---|---|---|---|
| `variant` | `"crew_carry"` | `native`, `crew_carry`, `crane`, `piece_by_piece` | Chooses how windows move: `crew_carry` carries the whole window, `crane` lifts it, and `piece_by_piece` moves its pieces. These use workers to resize; `native` uses Hyprland's normal movement and resizing. |

### Workspace transitions

Lua table: `workspace`.

| Setting | Default | Values | What it does |
|---|---|---|---|
| `enabled` | `false` | `true`, `false` | Turns workspace transition effects on or off independently of window animations. |
| `style` | `"rotation"` | `rotation`, `planet_hop`, `cube`, `lava` | Chooses the workspace transition: `rotation`, `planet_hop`, `cube` or `lava`. Invalid names are rejected. |
| `effect` | `""` | text | Selects a custom shader transition using the path to its manifest. An empty string uses the selected built-in style. |
| `effect_parameters` | `"{}"` | text | Changes the selected custom transition by overriding its declared shader parameters with a JSON object. |
| `effect_duration` | `600` | 0–60000 | Sets the custom shader transition length in milliseconds. Zero uses the selected built-in style instead. |

### Rotation

Lua table: `workspace.options.rotation`.

| Setting | Default | Values | What it does |
|---|---|---|---|
| `backend` | `"native"` | `native`, `package` | Chooses whether the rotation workspace transition uses the native renderer (`native`, the default) or its bundled effect package (`package`). A missing or faulting package falls back to the native transition. |
| `duration` | `600` | ≥ 0 | Sets how long the workspace rotation takes in milliseconds. |
| `curve` | `"default"` | text | Changes the pace of rotation using an animation curve name, as defined with hl.curve. Unknown names leave the previous valid curve in place, and overshoot is limited to the rotation range. |
| `gap_fill_style` | `"still"` | `morph`, `background`, `wallpaper`, `still` | Fills the gaps during rotation: `morph` stretches the incoming wallpaper, `background` uses a solid color, `wallpaper` blends enlarged wallpaper copies, and `still` keeps the outgoing wallpaper fixed. In `still`, a different incoming wallpaper rotates in with its windows. |
| `gap_fill_color` | `0xff000000` | `0xAARRGGBB` | Sets the color filling gaps when the `background` gap style is selected. |
| `gap_fill_blur` | `0` | 0–64 | Blurs the enlarged wallpaper copies used to fill gaps in `wallpaper` mode. The radius is in pixels; zero disables the blur. |
| `keep_overlays_static` | `false` | `true`, `false` | Keeps bars, overlays, and their popups still on screen instead of rotating with the workspace. |

### Planet Hop

> [!NOTE]
> Planet Hop is a work in progress. Its behavior and settings may change.

Lua table: `workspace.options.planet_hop`.

| Setting | Default | Values | What it does |
|---|---|---|---|
| `backend` | `"native"` | `native`, `package` | Chooses whether the planet_hop workspace transition uses the native renderer (`native`, the default) or its bundled effect package (`package`). A missing or faulting package falls back to the native transition. |
| `window_mode` | `"surface"` | `surface`, `floating`, `fade` | Changes how windows travel: `surface` places them on the planet, `floating` lifts them above it, and `fade` fades them during the hop. |
| `overlay_mode` | `"fade"` | `world`, `hud`, `fade` | Changes how bars and overlays appear: `world` places them in the scene, `hud` keeps them aligned with the screen, and `fade` fades them during the hop. |
| `planet_layout` | `"focused"` | `focused`, `monitor`, `all`, `solar_system` | Chooses which workspaces appear as planets: `focused` shows only the start and destination, `monitor` shows every workspace on this monitor, `all` shows every workspace on every monitor, and `solar_system` shows them all arranged like a solar system. |
| `duration` | `800` | ≥ 0 | Sets the total journey time in milliseconds, even when skipping workspaces. Zero skips the animation. |
| `curve` | `"linear"` | text | Changes the pace of the journey using an animation curve name, as defined with hl.curve, or a Planet Hop spring name. |
| `live_boundary` | `0.22` | 0.08–0.35 | Changes how much of the beginning and end of the journey shows refreshed workspace content. Higher values keep it live for longer near each endpoint. |
| `sampling_quality` | `2` | 0–2 | Changes the smoothness and detail of the planets. Lower values reduce rendering work without turning off the individual visual effects. |
| `planet_size` | `1` | 0.1–4 | Changes the apparent size of the planets. |
| `planet_separation` | `4` | 1–20 | Changes the distance between planets, measured in planet radii. |
| `solar_vertical_spread` | `0.65` | 0–2 | Changes how far apart the planets are spread vertically in the `solar_system` layout. |
| `solar_background_scale` | `0.75` | 0.25–1 | Changes the size of other workspace planets relative to the departure and destination planets in `monitor`, `all`, and `solar_system` layouts. |
| `planet_coverage` | `0.7` | 0.1–1 | Changes how much of the planet front is occupied by the center of the desktop. Higher values give the center more room while the desktop edges still reach the planet edge. |
| `indirect_brightness` | `0.18` | 0–1 | Changes the ambient brightness of the planet. |
| `elevation` | `0.2` | 0–1 | Changes how high floating windows and world overlays sit above the planet. |
| `fade` | `0.2` | 0–1 | Changes how much of the hop is spent fading windows and overlays when their fade modes are selected. |
| `rotation_enabled` | `true` | `true`, `false` | Turns planet rotation during the hop on or off. |
| `rotation_limit` | `0.35` | 0–3.14 | Limits how far the planet can rotate, in radians. |
| `stars_enabled` | `true` | `true`, `false` | Shows or hides the background stars. |
| `star_density` | `0.5` | 0–1 | Changes how many stars appear in the background. |
| `star_parallax` | `1` | 0–2 | Changes how much background stars appear to move as the viewpoint travels. |
| `atmosphere_enabled` | `true` | `true`, `false` | Shows or hides the glow around the planet. |
| `atmosphere_intensity` | `0.3` | 0–1 | Changes the brightness of the glow around the planet. |
| `atmosphere_thickness` | `0.035` | 0–1 | Changes the thickness of the glow around the planet relative to its radius. |
| `lighting_enabled` | `true` | `true`, `false` | Turns directional lighting on the planet on or off. |
| `light_direction_x` | `-0.6` | -1–1 | Changes the horizontal direction of the light shining on the planet. |
| `light_direction_y` | `-0.3` | -1–1 | Changes the vertical direction of the light shining on the planet. |
| `light_direction_z` | `1` | -1–1 | Changes the front-to-back direction of the light shining on the planet. |
| `night_brightness` | `0.45` | 0–1 | Changes the brightness of the unlit side of the planet. |
| `clouds_enabled` | `true` | `true`, `false` | Shows or hides clouds over the planet. |
| `cloud_coverage` | `0.45` | 0–1 | Changes how much of the planet is covered by clouds. |
| `cloud_opacity` | `0.18` | 0–1 | Changes how solid or transparent the clouds look. |
| `cloud_speed` | `0.025` | 0–1 | Changes the speed of cloud drift in radians per second. |
| `depth_enabled` | `true` | `true`, `false` | Turns the raised and recessed appearance of the planet surface on or off. |
| `depth_strength` | `0.018` | 0–0.5 | Changes how raised or recessed the planet surface looks, relative to the planet radius. At zero the surface has no relief. |
| `depth_source` | `""` | text | Selects a grayscale PNG image to give the planet surface raised and recessed areas. An empty path or unusable image uses generated relief; images are limited to 4096 pixels per side and 16 MiB. |

### Cube

Lua table: `workspace.options.cube`.

| Setting | Default | Values | What it does |
|---|---|---|---|
| `backend` | `"native"` | `native`, `package` | Chooses whether the cube workspace transition uses the native renderer (`native`, the default) or its bundled effect package (`package`). A missing or faulting package falls back to the native transition. |
| `variant` | `"solid"` | `solid`, `inside_out` | Changes where workspaces appear: `solid` uses the outside faces of a cube, while `inside_out` uses the walls of a room. |
| `duration` | `600` | ≥ 0 | Sets how long the cube turn takes in milliseconds. Zero skips the transition. |
| `curve` | `"default"` | text | Changes the pace of the turn using an animation curve name, as defined with hl.curve. An unknown name keeps the previous valid curve, or uses the default if none was valid. |
| `solid.cube_tilt` | `0` | -20–20 | Tilts the cube halfway through the turn, in degrees. Positive values tip the workspace face up; zero keeps it level. |
| `solid.zoom` | `0.25` | 0–1 | Pulls the viewpoint back during the middle of the turn, measured in workspace widths. |
| `inside_out.cube_tilt` | `0` | -20–20 | Tilts the room halfway through the turn, in degrees. Positive values tip the workspace face up; zero keeps it level. |
| `inside_out.zoom` | `0.45` | 0–1 | Pulls the viewpoint back inside the room during the middle of the turn. Higher values move it closer to the maximum safe distance. |

### Lava

> [!NOTE]
> Lava is a work in progress. Its behavior and settings may change.

Lua table: `workspace.options.lava`.

| Setting | Default | Values | What it does |
|---|---|---|---|
| `backend` | `"native"` | `native`, `package` | Chooses whether the lava workspace transition uses the native renderer (`native`, the default) or its bundled effect package (`package`). A missing or faulting package falls back to the native transition. |
| `variant` | `"crust_plates"` | `cooling_flow`, `basalt_flow`, `pahoehoe`, `crust_plates` | Chooses the lava appearance: `cooling_flow` flows and hardens, `basalt_flow` forms dark cracked rock, `pahoehoe` makes rolling folds, and `crust_plates` makes drifting plates. Only the selected variant's settings apply. |
| `window_behavior` | `"melt_with_workspace"` | `melt_with_workspace`, `burn_up` | Changes how windows melt: `melt_with_workspace` carries them with the desktop, while `burn_up` burns away outgoing windows as the rest of the desktop melts. |
| `viscosity` | `0.72` | 0–1 | Makes the flowing desktop look thicker and hold together more. |
| `cooling_rate` | `0.8` | 0–1 | Changes how early the lava cools during the transition. Higher values cool it sooner. |
| `crust_amount` | `0.68` | 0–1 | Changes how much cooled crust covers the glowing lava. |
| `glow_intensity` | `0.55` | 0–1 | Changes the brightness of hot lava between cooler areas. |
| `detail_preservation` | `0.75` | 0–1 | Keeps more desktop detail recognizable through the molten lava at higher values. |
| `trail_smear` | `0.35` | 0–1 | Stretches desktop details into longer streaks behind the flowing lava. |
| `edge_drip` | `0.15` | 0–1 | Makes the molten edge sag and drip more at higher values. |
| `ash_amount` | `0.08` | 0–1 | Adds more dark ash flecks to the cooling lava at higher values. |
| `cooling_flow.leading_bulge` | `0.45` | 0–1 | Makes the front of the flowing lava more rounded at higher values. |
| `cooling_flow.trailing_stretch` | `0.4` | 0–1 | Pulls the back of the flowing lava into a longer tail at higher values. |
| `cooling_flow.molten_turbulence` | `0.3` | 0–1 | Adds more warping within the flowing lava at higher values. |
| `basalt_flow.crust_thickness` | `0.75` | 0–1 | Makes the dark rock around the cracks thicker at higher values. |
| `basalt_flow.fissure_width` | `0.28` | 0–1 | Makes cracks in the cooled rock wider at higher values. |
| `basalt_flow.ember_visibility` | `0.12` | 0–1 | Makes hot embers in the cooled rock more visible at higher values. |
| `basalt_flow.mass_density` | `0.8` | 0–1 | Makes the flowing rock look denser and heavier at higher values. |
| `pahoehoe.rope_strength` | `0.65` | 0–1 | Makes the rope-like ridges in the lava more pronounced. At zero they are not emphasized. |
| `pahoehoe.fold_scale` | `0.5` | 0–1 | Changes the size of the rope-like lava folds. |
| `pahoehoe.ripple_speed` | `0.4` | 0–1 | Makes ripples travel farther along the folds during the same transition at higher values. |
| `pahoehoe.surface_roll` | `0.55` | 0–1 | Makes the folded lava roll more at higher values. |
| `crust_plates.plate_size` | `0.55` | 0–1 | Changes the size of the individual cooled lava plates. |
| `crust_plates.plate_rigidity` | `0.7` | 0–1 | Keeps the desktop image on each moving plate more rigid at higher values. |
| `crust_plates.seam_glow` | `0.6` | 0–1 | Makes the hot seams between plates brighter at higher values. |
| `crust_plates.plate_drift` | `0.35` | 0–1 | Lets neighboring plates move farther apart relative to each other at higher values. |
| `crust_plates.plate_compression` | `0.25` | 0–1 | Presses the plates more tightly together during the flow at higher values. |
| `crust_plates.submelt_visibility` | `0.45` | 0–1 | Reveals more of the molten lava beneath the plates at higher values. |

### Wallpaper effects

Lua table: `wallpaper`.

| Setting | Default | Values | What it does |
|---|---|---|---|
| `effect` | `""` | text | Selects a custom wallpaper shader using the path to its manifest. An empty string keeps the normal background. |
| `effect_parameters` | `"{}"` | text | Changes the selected wallpaper shader by overriding its declared parameters with a JSON object. |
| `effect_duration` | `0` | 0–60000 | Sets how long the wallpaper effect runs in milliseconds before holding its final frame. Zero runs it continuously. |
| `source_namespace` | `""` | text | Selects the exact background layer namespace that a wallpaper shader may use as its source. An empty string allows only the unobscured stock wallpaper. |

### Complete default configuration

<details>
<summary>Show the complete default configuration</summary>

```lua
hl.config({
    decoration = { wobble = { enabled = false } },
    plugin = {
        ["hyprimate"] = {
            window = {
                options = {
                    liquid = {
                        backend = "native",
                        strength = 0.65,
                        viscosity = 0.75,
                        elasticity = 0.5,
                        momentum = 0.5,
                        variation = 0.5,
                        -- duration = 0,
                        color = 0xff000000,
                        default_animation_edge = "bottom",
                        edge_bounds = "screen",
                        emerge_drag = 0.5,
                        side = "auto",
                        splash = true,
                    },
                    paper = {
                        backend = "package",
                        -- duration = 600,
                        crumpliness = 0.6,
                        shading = 0.7,
                        variation = 0.5,
                        fold_density = 0.55,
                        -- paper_stiffness = 0.72,
                        crumple_size = 0.18,
                        crumple_origin = "center",
                        force_direction = "inward",
                        rotation_intensity = 0.22,
                        -- settling = 0.45,
                        simulation_quality = "adaptive",
                        stiffness = 0.75,
                        inertia = 0.45,
                        settle_damping = 0.8,
                        move = {
                            style = "flutter",
                            flutter = {
                                air_resistance = 0.65,
                                intensity = 0.5,
                                frequency = 1.2,
                                lift = 0.3,
                                torsion = 0.4,
                            },
                            glide = {
                                friction = 0.6,
                                corner_lift = 0.25,
                                edge_curl = 0.3,
                                shadow_separation = 0.2,
                            },
                        },
                        resize = {
                            fold_intensity = 0.6,
                            curl_intensity = 0.45,
                            crease_density = 0.5,
                        },
                    },
                    cloth = {
                        backend = "native",
                        strength = 0.65,
                        springiness = 0,
                        gravity = 1,
                        flutter = 0.5,
                        shading = 0.7,
                        shine = 0,
                        variation = 0.5,
                        -- duration = 1000,
                        default_animation_edge = "bottom",
                        edge_bounds = "screen",
                        side = "auto",
                    },
                    bubble = {
                        backend = "native",
                        strength = 0.65,
                        microbubbles = 0.5,
                        trail = 0.5,
                        shape = "pillow",
                        roundness = 1,
                        shape_speed = 1200,
                        transparency = 0.88,
                        -- duration = 1000,
                    },
                    smoke = {
                        backend = "native",
                        strength = 0.85,
                        turbulence = 0.65,
                        trail = 0.65,
                        -- duration = 1400,
                        -- direction = "inside",
                        color = 0x00000000,
                        density = 1,
                        variation = 0.5,
                    },
                    burn = {
                        backend = "native",
                        -- duration = 1000,
                        variation = 0.7,
                        fragment_density = 0.55,
                        ember_density = 0.65,
                        wind_direction = 0,
                        wind_strength = 100,
                        gravity_strength = 300,
                        scorch_lifetime = 1.4,
                        healing_duration = 1.8,
                    },
                    construction = {
                        backend = "native",
                        -- duration = 620,
                        worker_size = 1,
                    },
                    swarm = {
                        -- duration = 0,
                        lone_window_sides = "all",
                        sprite = "spider",
                        count = 250,
                        speed = 1400,
                        stagger = 0.6,
                        cohesion = 0.5,
                        separation = 0.5,
                        agility = 0.5,
                        settling = 0.5,
                        wander = 0.5,
                        variation = 0.5,
                    },
                },
                enabled = true,
                during_workspace_switch = false,
                style = "liquid",
                open = {
                    effect = "",
                    effect_parameters = "{}",
                    effect_duration = 600,
                    enabled = true,
                    options = {
                        paper = {
                            unfold_tension = 0.62,
                            crease_persistence = 0.62,
                        },
                        bubble = {
                            count = 140,
                            birth_rate = 1,
                            size_variation = 0.75,
                            growth_variation = 0.6,
                            interaction = 1,
                            damping = 1,
                            buoyancy = 1,
                            linger = 0.5,
                        },
                    },
                },
                close = {
                    effect = "",
                    effect_parameters = "{}",
                    effect_duration = 600,
                    options = {
                        burn = {
                            closing_style = "curl",
                            debris_direction = "natural",
                            curl_intensity = 0.8,
                        },
                    },
                    enabled = true,
                },
                move = {
                    effect = "",
                    effect_parameters = "{}",
                    effect_duration = 350,
                },
                resize = {
                    effect = "",
                    effect_parameters = "{}",
                    effect_duration = 350,
                },
                movement = {
                    options = {
                        burn = {
                            smoke_density = 0.22,
                        },
                        construction = {
                            variant = "crew_carry",
                        },
                        smoke = {
                            drag_follow = 0,
                            trail_length = 0,
                            trail_lifetime = 0,
                            trail_thickness = 1,
                            reform = 0.48,
                            settle_speed = 1,
                            mass = 0.45,
                            roundness = 0.7,
                        },
                    },
                    enabled = true,
                    workspace_movement = true,
                },
            },
            workspace = {
                enabled = false,
                style = "rotation",
                effect = "",
                effect_parameters = "{}",
                effect_duration = 600,
                options = {
                    rotation = {
                        backend = "native",
                        duration = 600,
                        curve = "default",
                        gap_fill_style = "still",
                        gap_fill_color = 0xff000000,
                        gap_fill_blur = 0,
                        keep_overlays_static = false,
                    },
                    planet_hop = {
                        backend = "native",
                        window_mode = "surface",
                        overlay_mode = "fade",
                        planet_layout = "focused",
                        duration = 800,
                        curve = "linear",
                        live_boundary = 0.22,
                        sampling_quality = 2,
                        planet_size = 1,
                        planet_separation = 4,
                        solar_vertical_spread = 0.65,
                        solar_background_scale = 0.75,
                        planet_coverage = 0.7,
                        indirect_brightness = 0.18,
                        elevation = 0.2,
                        fade = 0.2,
                        rotation_enabled = true,
                        rotation_limit = 0.35,
                        stars_enabled = true,
                        star_density = 0.5,
                        star_parallax = 1,
                        atmosphere_enabled = true,
                        atmosphere_intensity = 0.3,
                        atmosphere_thickness = 0.035,
                        lighting_enabled = true,
                        light_direction_x = -0.6,
                        light_direction_y = -0.3,
                        light_direction_z = 1,
                        night_brightness = 0.45,
                        clouds_enabled = true,
                        cloud_coverage = 0.45,
                        cloud_opacity = 0.18,
                        cloud_speed = 0.025,
                        depth_enabled = true,
                        depth_strength = 0.018,
                        depth_source = "",
                    },
                    cube = {
                        backend = "native",
                        variant = "solid",
                        duration = 600,
                        curve = "default",
                        solid = {
                            cube_tilt = 0,
                            zoom = 0.25,
                        },
                        inside_out = {
                            cube_tilt = 0,
                            zoom = 0.45,
                        },
                    },
                    lava = {
                        backend = "native",
                        variant = "crust_plates",
                        window_behavior = "melt_with_workspace",
                        viscosity = 0.72,
                        cooling_rate = 0.8,
                        crust_amount = 0.68,
                        glow_intensity = 0.55,
                        detail_preservation = 0.75,
                        trail_smear = 0.35,
                        edge_drip = 0.15,
                        ash_amount = 0.08,
                        cooling_flow = {
                            leading_bulge = 0.45,
                            trailing_stretch = 0.4,
                            molten_turbulence = 0.3,
                        },
                        basalt_flow = {
                            crust_thickness = 0.75,
                            fissure_width = 0.28,
                            ember_visibility = 0.12,
                            mass_density = 0.8,
                        },
                        pahoehoe = {
                            rope_strength = 0.65,
                            fold_scale = 0.5,
                            ripple_speed = 0.4,
                            surface_roll = 0.55,
                        },
                        crust_plates = {
                            plate_size = 0.55,
                            plate_rigidity = 0.7,
                            seam_glow = 0.6,
                            plate_drift = 0.35,
                            plate_compression = 0.25,
                            submelt_visibility = 0.45,
                        },
                    },
                },
            },
            wallpaper = {
                effect = "",
                effect_parameters = "{}",
                effect_duration = 0,
                source_namespace = "",
            },
        },
    },
})
```

</details>
<!-- END GENERATED CONFIGURATION -->
