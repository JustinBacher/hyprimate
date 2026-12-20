# Repository instructions

- README.md is user-owned. Do not edit it unless the user explicitly requests it. User-facing documentation lives in the GitHub Wiki (`JustinBacher/hyprimate.wiki.git`). Regenerate config headers, the nested Lua example, and Wiki configuration tables (`Configuration-Reference.md` and per-animation pages) with `tools/generate_config.py` (the `update-config` target, or `python3 tools/generate_config.py --wiki /path/to/hyprimate.wiki`) instead of editing generated regions by hand.
- Formatting: staged `src/**` and `tests/**` `.cpp`/`.hpp` files must be clang-formatted. `.githooks/pre-commit` rejects the commit otherwise (enable with `git config core.hooksPath .githooks`), and `.githooks/pre-push` re-checks. Run `clang-format -i <files>` and re-stage before committing; never use `--no-verify` to get past it.

<!-- gortex:communities:start -->
## Community Skills

| Area | Description | Explore |
|------|-------------|---------|
| Nested 7 Dirs | 1661 symbols | `analyze(operation:"communities", id:"community-249")` |
| Nested 1 Dirs Require | 1111 symbols | `analyze(operation:"communities", id:"community-261")` |
| Window 28 Dirs | 831 symbols | `analyze(operation:"communities", id:"community-99")` |
| Gl 53 Dirs | 817 symbols | `analyze(operation:"communities", id:"community-171")` |
| Nested 11 Dirs | 770 symbols | `analyze(operation:"communities", id:"community-306")` |
| Window Bubble 46 Dirs | 689 symbols | `analyze(operation:"communities", id:"community-144")` |
| Hyprland Workspace 26 Dirs | 665 symbols | `analyze(operation:"communities", id:"community-36")` |
| Hyprland Window 18 Dirs | 497 symbols | `analyze(operation:"communities", id:"community-201")` |
| Shader 26 Dirs | 433 symbols | `analyze(operation:"communities", id:"community-129")` |
| Tests 18 Dirs | 372 symbols | `analyze(operation:"communities", id:"community-191")` |
| Nested 3 Dirs Numpy | 353 symbols | `analyze(operation:"communities", id:"community-291")` |
| Shader 17 Dirs | 317 symbols | `analyze(operation:"communities", id:"community-97")` |
| Shader 6 Dirs | 268 symbols | `analyze(operation:"communities", id:"community-66")` |
| Window Cloth 18 Dirs | 223 symbols | `analyze(operation:"communities", id:"community-112")` |
| Shader 22 Dirs | 205 symbols | `analyze(operation:"communities", id:"community-88")` |
| Compute Tests 11 Dirs | 200 symbols | `analyze(operation:"communities", id:"community-42")` |
| Hyprland Window 8 Dirs | 191 symbols | `analyze(operation:"communities", id:"community-29")` |
| Hyprland Shader 8 Dirs | 186 symbols | `analyze(operation:"communities", id:"community-25")` |
| Dev Lib 3 Dirs | 182 symbols | `analyze(operation:"communities", id:"community-305")` |
| Nested 2 Dirs Require | 181 symbols | `analyze(operation:"communities", id:"community-222")` |

<!-- gortex:communities:end -->
