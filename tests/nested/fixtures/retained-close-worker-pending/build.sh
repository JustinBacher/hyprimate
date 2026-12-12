#!/usr/bin/env bash
# Build the deterministic fresh-Close worker-pending fixture into a NEW
# output directory (refuses an existing one, like continuation_witness).
#
#   WASI_SDK_PATH=/path/to/wasi-sdk \
#     tests/nested/fixtures/retained-close-worker-pending/build.sh OUTPUT_DIR
#
# Invocation contract (enforced by the nested harness, not this script):
# the plugin process is started with
#   HYPRIMATE_CLOSE_WORKER_WITNESS_HOLD=<prefix>
# on a diagnostic host build carrying the Close worker hold. An ordinary
# fixed-size window Close (package-only, no accepted Open bridge) then
# holds its first worker pose before publication: <prefix>.held appears
# and the consumer is genuinely Awaiting. The harness screenshots the
# native fiducials at the original box/colours while held (primary
# gate), then touches <prefix>.release; the held pose publishes, the
# staged frame shows the fixture's R/B permutation at the same box,
# and the Close completes normally. Revoke/stopping cancels the hold
# through the same host path and never publishes a pose.
set -euo pipefail
src=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$src/../../../.." && pwd)
: "${WASI_SDK_PATH:?set WASI_SDK_PATH to the WASI SDK}"
if [[ $# != 1 || -e $1 ]]; then echo "usage: $0 NEW_OUTPUT_DIRECTORY" >&2; exit 2; fi
mkdir -p "$1"
cp "$src"/{effect.json,triangle.vert,triangle.frag} "$1/"
"$WASI_SDK_PATH/bin/clang" --target=wasm32-wasi -O2 -ffreestanding -nostartfiles \
  -Wl,--no-entry -Wl,--export-memory -Wl,--strip-all -Wl,--fatal-warnings \
  -I "$root/examples/shaders" "$src/simulation.c" -o "$1/simulation.wasm"
