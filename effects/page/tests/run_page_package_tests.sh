#!/usr/bin/env bash
# Builds and runs PagePackageTests.cpp against an existing CMake build directory.
#
# usage: run_page_package_tests.sh <cmake-build-dir> [output-binary]
#
# The build directory must come from a configure of the hypr-bubble project and must already have
# the rotation-package-tests target built. Its compile flags, include paths and link line are
# reused, so this test links against the same archives as the rotation GPU test. Only the test
# source and its page-manifest define differ. Nothing is added to the CMake project, and no core
# file is modified.
#
# The output binary defaults to <build-dir>/page-package-tests.

set -euo pipefail

die() {
    echo "run_page_package_tests.sh: $*" >&2
    exit 1
}

if [[ $# -lt 1 || $# -gt 2 ]]; then
    echo "usage: $0 <cmake-build-dir> [output-binary]" >&2
    exit 2
fi

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
build=$(cd "$1" && pwd) || die "not a directory: $1"
out=${2:-$build/page-package-tests}
manifest="$here/../page/effect.json"
source_file="$here/PagePackageTests.cpp"
ref="$build/CMakeFiles/rotation-package-tests.dir"

[[ -f "$ref/flags.make" && -f "$ref/link.txt" ]] ||
    die "$ref is missing; configure and build the rotation-package-tests target first"
[[ -f "$manifest" ]] || die "missing page manifest: $manifest"
[[ -f "$source_file" ]] || die "missing test source: $source_file"

# Flags and include directories from the rotation test. CXX_DEFINES is not reused, because it
# sets the rotation golden and manifest paths; this test has its own define below.
flags_line=$(sed -n 's/^CXX_FLAGS = //p' "$ref/flags.make")
includes_line=$(sed -n 's/^CXX_INCLUDES = //p' "$ref/flags.make")
[[ -n "$flags_line" && -n "$includes_line" ]] || die "could not read flags from $ref/flags.make"
read -ra flags <<<"$flags_line"
read -ra includes <<<"$includes_line"

workdir=$(mktemp -d)
trap 'rm -rf "$workdir"' EXIT
object="$workdir/PagePackageTests.o"
manifest_abs="$(cd "$(dirname "$manifest")" && pwd)/$(basename "$manifest")"

echo "compiling $source_file"
c++ "${flags[@]}" "${includes[@]}" \
    "-DHYPRIMATE_PAGE_PACKAGE=\"$manifest_abs\"" \
    -c "$source_file" -o "$object"

# Take the rotation test's link line. Everything before /usr/bin/c++ is the nice/flock wrapper and
# is dropped. The rotation object, the -o output and the dependency file are replaced.
link_line=$(sed -n 's/^.*\/usr\/bin\/c++ //p' "$ref/link.txt")
[[ -n "$link_line" ]] || die "could not read link line from $ref/link.txt"
read -ra link <<<"$link_line"
link_args=()
skip_next=false
for arg in "${link[@]}"; do
    arg=${arg//\"/}
    if $skip_next; then
        skip_next=false
        continue
    fi
    case "$arg" in
        -o) skip_next=true ;;
        -Wl,--dependency-file=*) ;;
        *RotationPackageTests.cpp.o) link_args+=("$object") ;;
        *) link_args+=("$arg") ;;
    esac
done

echo "linking $out"
(cd "$build" && c++ "${link_args[@]}" -o "$out") || die "link failed"

echo "running $out"
EGL_PLATFORM=surfaceless "$out"
