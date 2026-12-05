<div align="center">

# hyprimate

**Physical, GPU-rendered window and workspace animations for [Hyprland](https://hyprland.org/).**<br>
Windows flow, drape, crumple, scatter, burn and pop. Workspaces spin, fly and turn.

[![Hyprland 0.57](https://img.shields.io/badge/Hyprland-0.57-58E1FF?logo=hyprland&logoColor=white&style=flat-square)](https://hyprland.org/)
[![License: Apache 2.0](https://img.shields.io/badge/license-Apache%202.0-D22128?style=flat-square)](LICENSE)
[![Checks](https://img.shields.io/github/actions/workflow/status/JustinBacher/hyprimate/dev-check.yml?branch=main&label=checks&style=flat-square)](https://github.com/JustinBacher/hyprimate/actions/workflows/dev-check.yml)
[![Stars](https://img.shields.io/github/stars/JustinBacher/hyprimate?style=flat-square)](https://github.com/JustinBacher/hyprimate/stargazers)
[![Install with hyprpm](https://img.shields.io/badge/install%20with-hyprpm-8A5CF5?style=flat-square)](#install)
[![Nix flake](https://img.shields.io/badge/Nix-flake-5277C3?logo=nixos&logoColor=white&style=flat-square)](#nix)

<a href="https://www.reddit.com/r/unixporn/s/ADLkJRDw74"><img src="docs/media/showcase.webp" alt="Hyprimate showcase: smoke, cloth, swarm, liquid and construction window animations, then rotation and cube workspace transitions" width="860"></a>

<sub>Smoke, Cloth, Swarm, Liquid, Construction, then the Rotation and Cube workspace transitions.<br>
[See the full showcase on r/unixporn](https://www.reddit.com/r/unixporn/s/ADLkJRDw74)</sub>

[Styles](#styles) · [Requirements](#requirements) · [Install](#install) · [Configure](#configure) · [Troubleshooting](#troubleshooting) · [Docs](#docs)

</div>

## Styles

Pick one style and your windows use it when they **open**, **move** and **close**. Each of the three can be switched off on its own.

| Style                                                                                                                                             | Preview                                                                                                                                      |
| ------------------------------------------------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------- |
| **Liquid** (default)<br>Windows flow and stretch while you drag them, pop out of a screen edge when they open and drain into one when they close. | <img src="docs/media/previews/liquid.webp" width="320" alt="Liquid style: windows flow and stretch as they open, move and close">            |
| **Cloth**<br>Windows hang and ripple like a curtain.                                                                                              | <img src="docs/media/previews/cloth.webp" width="320" alt="Cloth style: windows drape and ripple like a curtain">                            |
| **Paper**<br>Windows unfold when they open, crumple into a ball when they close, and flutter or glide when moved.                                 | <img src="docs/media/previews/paper.webp" width="320" alt="Paper style: a window unfolds as it opens and crumples into a ball as it closes"> |
| **Swarm**<br>Windows turn into a swarm of little creatures that scatter and regroup.                                                              | <img src="docs/media/previews/swarm.webp" width="320" alt="Swarm style: windows break into a swarm of creatures and reassemble">             |
| **Bubble**<br>Windows wear a shimmering soap film that inflates out of small bubbles and bursts.                                                  | <img src="docs/media/previews/bubble.webp" width="320" alt="Bubble style: a window forms out of small bubbles and later bursts">             |
| **Smoke**<br>Windows dissolve into drifting smoke and condense back.                                                                              | <img src="docs/media/previews/smoke.webp" width="320" alt="Smoke style: windows turn into drifting smoke and re-form">                       |
| **Burn** (work in progress)<br>Windows burn away like a printed page and scorch your wallpaper.                                                   | <sub>Preview coming soon</sub>                                                                                                               |
| **Construction**<br>A tiny crew builds the window, carries it around and clears it away (experimental).                                           | <img src="docs/media/previews/construction.webp" width="320" alt="Construction style: a tiny crew builds, moves and clears away windows">    |

### Workspace transitions

Optional, and off by default (see [Configure](#configure)).

| Transition                                                                                                        | Preview                                                                                                                                       |
| ----------------------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------- |
| **Rotation**<br>Workspaces turn like the spokes of a wheel.                                                       | <img src="docs/media/previews/rotation.webp" width="320" alt="Rotation transition: workspaces turn like a wheel">                             |
| **Planet Hop** (work in progress)<br>Every workspace becomes a planet, and the camera flies from one to the next. | <img src="docs/media/previews/planet-hop.webp" width="320" alt="Planet Hop transition: the camera flies between workspaces shown as planets"> |
| **Cube**<br>Workspaces sit on the faces of a 3D cube, or on the walls of a room.                                  | <img src="docs/media/previews/cube.webp" width="320" alt="Cube transition: workspaces turn on a 3D cube, then inside a room">                 |

> [!TIP]
> **Want an animation that isn't listed?** Write your own with GLSL shaders, optional GPU compute and WebAssembly. See [Custom effects](#custom-effects).

## Requirements

Hyprimate is built on your machine against your installed Hyprland, so you need **Hyprland 0.57** (with the Lua config) and a **C++26 compiler** (GCC 16+ or Clang 19+, the same as Hyprland itself).

Hyprland's own packages bring OpenGL ES, EGL, cairo and (except on openSUSE) Lua 5.5, so those aren't listed. Install what's missing for your distro:

| Distro                                  | Install                                                                                                                                                                                                                                      |
| --------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| **Arch**, Manjaro, EndeavourOS, CachyOS | `sudo pacman -S --needed hyprpm git ninja pkgconf gcc libpng nlohmann-json`                                                                                                                                                                  |
| **Debian** unstable / testing           | `sudo apt install hyprland-dev git cmake meson cpio ninja-build pkg-config g++ libpng-dev nlohmann-json3-dev`                                                                                                                                |
| **openSUSE** Tumbleweed                 | `sudo zypper install hyprland-devel git cmake ninja gcc-c++ pkgconf-pkg-config libpng16-devel nlohmann_json-devel lua55-devel`<br>openSUSE doesn't package `hyprpm`, so install with [Build by hand](#build-by-hand).                        |
| **NixOS**                               | Nothing to install. Use the [flake](#nix).                                                                                                                                                                                                   |
| Fedora, Ubuntu, Alpine, others          | Their current releases ship a Hyprland older than 0.57, which Hyprimate isn't built for. Get 0.57 first (for example with [Hyprland's Nix setup](https://wiki.hypr.land/nix/hyprland-on-any-distro-using-nix)), then install the list below. |

> [!NOTE]
> The Debian and openSUSE package names come from those distros' package lists and haven't been tested on a fresh install. If one is wrong, please [open an issue](https://github.com/JustinBacher/hyprimate/issues).

**Any other distro:** `git`, `cmake`, `meson`, `cpio`, `ninja`, `pkg-config`, and the development packages for `libpng`, `nlohmann-json` (3.11+) and Hyprland itself, plus Lua 5.5 if Hyprland's package doesn't pull it in. `hyprpm` needs the first four; Hyprimate's build needs the rest.

## Install

> [!NOTE]
> A plugin has to match your exact Hyprland build. After every Hyprland update, run `hyprpm update` to rebuild it.

### hyprpm

1. Add, enable and load the plugin:

   ```sh
   hyprpm update
   hyprpm add https://github.com/JustinBacher/hyprimate
   hyprpm enable hyprimate
   hyprpm reload
   ```

2. Load it on every login by adding this to your Hyprland Lua config:

   ```lua
   hl.on("hyprland.start", function()
       hl.exec_cmd("hyprpm reload -n")
   end)
   ```

   If you use Hyprland's permission system, also allow hyprpm to load plugins:
   `hl.permission("/usr/(bin|local/bin)/hyprpm", "plugin", "allow")`.

That's it: with no further settings, windows already animate with the Liquid style.

### Nix

Add the flake and make it follow your Hyprland input, so the versions always match:

```nix
inputs = {
  hyprland.url = "github:hyprwm/Hyprland/v0.57.2";
  hyprimate = {
    url = "github:JustinBacher/hyprimate";
    inputs.hyprland.follows = "hyprland";
  };
};
```

Then, with Home Manager:

```nix
wayland.windowManager.hyprland.plugins = [
  inputs.hyprimate.packages.${pkgs.stdenv.hostPlatform.system}.hyprimate
];
```

### Build by hand

```sh
git clone https://github.com/JustinBacher/hyprimate && cd hyprimate
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBUILD_TESTING=OFF
cmake --build build --target hyprimate
hyprctl plugin load "$PWD/build/hyprimate.so"
```

To load it from your config instead, use `hl.plugin.load("/absolute/path/to/build/hyprimate.so")`.

## Configure

Settings go in your Hyprland Lua config, under `plugin.hyprimate`. Load the plugin once (`hyprpm reload`) before adding them, because it registers its settings when it loads.

```lua
hl.config({
    decoration = { wobble = { enabled = false } },  -- Hyprland's own wobble clashes with hyprimate
    plugin = { hyprimate = {
        window = { style = "cloth" },               -- liquid, cloth, paper, swarm, bubble, smoke, construction, burn (work in progress)
    } },
})
```

Everything else has a sensible default. A few common tweaks:

<details open>
<summary><b>Turn individual animations off</b></summary>

```lua
window = {
    open     = { enabled = false },   -- windows appear normally
    close    = { enabled = true },
    movement = { enabled = false },   -- windows move normally
},
```

</details>

<details open>
<summary><b>Change how fast it is</b> (durations are in milliseconds)</summary>

```lua
window = {
    style = "paper",
    options = { paper = { duration = 800 } },                 -- opening, closing and moving
    close   = { options = { paper = { duration = 300 } } },   -- closing only
},
```

</details>

<details open>
<summary><b>Tune a style</b></summary>

```lua
window = { options = { cloth = { strength = 1, flutter = 0.8 } } },
```

</details>

<details open>
<summary><b>Enable workspace transitions</b></summary>

```lua
workspace = { enabled = true, style = "cube" },   -- rotation, cube, planet_hop (work in progress), lava (work in progress)
```

Style-specific guide: [Planet Hop](docs/planet-hop.md) (work in progress).
</details>

To check that your settings were accepted, run `hyprctl configerrors`, and `hyprctl getoption plugin:hyprimate:window:style`.

> [!TIP]
> Every setting, with its default, allowed values and a plain-language explanation, is in the **[configuration reference](docs/configuration.md)**.

## Custom effects

Want an animation that isn't built in? Effects are packages: an `effect.json` plus GLSL shaders (OpenGL ES 3.0), optionally with portable GPU compute for particle-style simulations and WebAssembly for CPU-side logic (WebAssembly needs an opt-in build, see its guide). Point `window.open.effect`, `window.close.effect`, `window.move.effect`, `window.resize.effect`, `workspace.effect` or `wallpaper.effect` at a package's `effect.json`.

> [!WARNING]
> Effect packages are trusted code that runs on your GPU and is not sandboxed. Only install packages you trust.

Start with the [shader guide](docs/shaders.md) and the [examples](examples/shaders/). For stateful logic, see [WASM effects](docs/wasm-effects.md) and [GPU compute](docs/compute.md).

## Troubleshooting

| Problem                                                                 | Try this                                                                                                                          |
| ----------------------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------- |
| Nothing animates                                                        | `hyprctl plugin list` should show `hyprimate`. If not, run `hyprpm reload`. Check that `window.enabled` is not set to `false`.    |
| Hyprland updated and the plugin stopped loading                         | `hyprpm update` rebuilds it for the new version.                                                                                  |
| "Unknown option" errors for `plugin:hyprimate:*` right after installing | Load the plugin once with `hyprpm reload`, then reload your config.                                                               |
| Windows wobble twice or look wrong                                      | Set `decoration.wobble.enabled = false`. Hyprland's regular window and workspace animations can stay on.                          |
| Hyprland crashes                                                        | `hyprpm disable hyprimate`, then please [open an issue](https://github.com/JustinBacher/hyprimate/issues).                        |
| Upgrading from `liquid-glass`                                           | The plugin is now `hyprimate` and its settings live under `plugin:hyprimate:*`. See [upgrading](docs/configuration.md#upgrading). |

## Docs

|                                                                                                                                                                                |                          |
| ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ | ------------------------ |
| [Configuration reference](docs/configuration.md)                                                                                                                               | Every setting, per style |
| [Shader effects](docs/shaders.md) · [WASM](docs/wasm-effects.md) · [GPU compute](docs/compute.md)                                                                              | Writing your own effects |
| [Planet Hop](docs/planet-hop.md) (work in progress) · [Burn](docs/burn.md) (work in progress) · [Construction](docs/construction.md) · [Lava](docs/lava.md) (work in progress) | Style guides             |
| [Architecture decisions](docs/adr/) · [Glossary](CONTEXT.md) · [Dev tooling](tools/dev/README.md)                                                                              | For contributors         |

## Credits and license

Hyprimate's code and documentation are licensed under the [Apache License 2.0](LICENSE); see also the [NOTICE](NOTICE). Bundled artwork and the demo media are **not** covered by that license: see [CREDITS](CREDITS.md) and [third-party notices](THIRD_PARTY_NOTICES.md).

## Contributing and additional notes

Contributions are welcomed! See [Contribution guide](CONTRIBUTING.md) for more info.

Code generation is AI-assisted, human-reviewed. See [AI POLICY](/AI%20POLICY.md) for more.

## Star History

<a href="https://www.star-history.com/?repos=justinbacher%2Fhyprimate&type=date&legend=top-left">
 <picture>
   <source media="(prefers-color-scheme: dark)" srcset="https://api.star-history.com/chart?repos=justinbacher/hyprimate&type=date&theme=dark&legend=top-left" />
   <source media="(prefers-color-scheme: light)" srcset="https://api.star-history.com/chart?repos=justinbacher/hyprimate&type=date&legend=top-left" />
   <img alt="Star History Chart" src="https://api.star-history.com/chart?repos=justinbacher/hyprimate&type=date&legend=top-left" />
 </picture>
</a>
