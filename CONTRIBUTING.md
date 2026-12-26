# Contributing

Thanks for helping improve Hyprimate! Bug reports, fixes, documentation, and focused feature
proposals are welcome.

## Before you start

- For bugs, include your Hyprland version, steps to reproduce, and relevant logs or screenshots.
- For larger changes, open an issue first to discuss the approach.
- Keep changes focused and follow the existing code and documentation style.

## Git hooks

Install [Cocogitto](https://docs.cocogitto.io/guide/installation.html) and run the following from
the repository root to enable the project's Git hooks:

```sh
git config --local core.hooksPath .githooks
```

The pre-commit hook checks formatting, and the commit-msg hook checks that commit messages follow
[Conventional Commits](https://www.conventionalcommits.org/) using Cocogitto before the commit
is created.

## Build and check

Direct CMake builds automatically select all available supported compositors; at least one is
required. Hyprland is currently the supported backend and builds against your installed Hyprland.
To select it explicitly, add `-DHYPRIMATE_COMPOSITORS=hyprland` to the configure command. See
[Requirements](https://github.com/JustinBacher/hyprimate/wiki/Requirements) in the Wiki for
dependencies. The development tool uses a Hyprland-specific profile and requires its development
prerequisites. For development, enable tests and use the project’s development tool:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
python3 tools/dev.py check
```

`python3 tools/dev.py check` runs the fast formatting check, build, and tests. Run the checks
relevant to your change; visual or animation changes should also be inspected in a compositor
when practical. Do not run an instrumented plugin in your regular Hyprland session; use the
standalone tests or a disposable nested compositor.

If you change `config/settings.json` or its generator, build the `update-config` target and
include refreshed generated files. To also regenerate the Wiki's `Configuration-Reference.md`
and per-animation option tables, run
`python3 tools/generate_config.py --wiki /path/to/hyprimate.wiki` (or configure CMake with
`-DHYPRIMATE_WIKI_DIR=/path/to/hyprimate.wiki`). See [development tooling](tools/dev/README.md)
for more detail.

## Pull requests

- Explain what changed and why, and link any related issue.
- Mention the checks you ran and any known limitations.
- Include screenshots or recordings for visible changes when useful.
- Keep generated files and unrelated changes out of the pull request.

Code may be AI-assisted, but contributors are responsible for understanding, reviewing, and
validating everything they submit. See the [AI policy](AI%20POLICY.md).

## Recognition

I appreciate all contributions, including code, documentation, bug reports, testing, design,
and ideas.

To be added to the contributors list, leave a comment on an issue or pull request describing
your contribution and mention the All Contributors bot:

@all-contributors please add @your-username for code

Replace `your-username` and `code` with your GitHub username and the appropriate contribution
type. See the [contribution types](https://allcontributors.org/docs/en/emoji-key) for more
options.
