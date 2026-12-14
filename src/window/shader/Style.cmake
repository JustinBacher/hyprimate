# Style marker for shader-backed window animations.
#
# The existence of this file is a sentinel for tests/test_style_independence.py:
# a src/window/<name>/Style.cmake registers <name> as a style. Every style
# directory (plus shared/) is then scanned for cross-style includes and
# configuration leakage, and the compositor runtime is forbidden from naming
# the style directly. Deleting this file would silently exempt
# src/window/shader from those independence checks, so keep it as the style's
# registration marker even while the directory carries no sources of its own.
#
# Compositor-independent runtime targets live in src/compute/Compute.cmake,
# src/wasm/Wasm.cmake, and src/shader/Runtime.cmake; compositor adapters wire
# their own plugin targets in tools/compositors/<compositor>.cmake.
