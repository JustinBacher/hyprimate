# Page Turn workspace effect

Turns between workspaces like flipping a page in a book (inspired by Funtouch OS
page/book slide transitions). Uses the two full workspace composite captures and
the travel direction supplied by the standard shader ABI; no WASM runtime is
required.

Parameters:

- `variant`: integer `0` (`curl`, default) peels the page across the screen
  with a cylindrical roll, paper backing, and subtle ink bleed-through; `1`
  (`flip`) turns the page over a center spine like an open book spread.
- `curl`: float `0..1` (default `0.55`) — roll radius in `curl` mode or
  flexible bow bend in `flip` mode.
- `shadow`: float `0..1` (default `0.65`) — depth of fold crease, cast shadow,
  and paper lighting.
- `tilt`: float `0..1` (default `0.25`) — diagonal corner lift slant in `curl`
  mode or 3D perspective depth in `flip` mode.
