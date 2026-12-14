#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
PACKAGE="$ROOT/effects/wasm-swarm"
SWARM="$ROOT/src/window/swarm"
SPRITE="${1:-$SWARM/sprites/spider.png}"
OUT="${2:-$PACKAGE/dist}"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$OUT"
CXX="${CXX:-c++}"
EMBEDDED="$WORK/swarm_sprites_generated.cpp"
cmake "-DSOURCE_DIR=$SWARM/sprites" "-DOUTPUT=$EMBEDDED" -P "$ROOT/tools/embed_swarm_sprites.cmake"
PNG_CFLAGS="$(pkg-config --cflags libpng)"
PNG_LIBS="$(pkg-config --libs libpng)"
"$CXX" -std=c++23 -O2 -I"$ROOT/src" \
    $PNG_CFLAGS \
    "$PACKAGE/atlas.cpp" "$SWARM/SwarmAtlas.cpp" "$SWARM/SwarmSpriteLoader.cpp" \
    "$SWARM/SwarmSprite.cpp" "$EMBEDDED" \
    $PNG_LIBS \
    -o "$WORK/swarm-atlas"
"$WORK/swarm-atlas" "$SPRITE" "$OUT/atlas.png" "${3:-$OUT/atlas.json}"
