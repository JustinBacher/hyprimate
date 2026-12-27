# Static analysis backlog

**Status: open.** CI static-analysis remediation (`dev-analysis`) is complete and green on `main`. This backlog does not block the workflow; new unexempted errors, compiler errors, and failed or incomplete analysis still block CI.

## Work

1. **Build a reproducible inventory.** Pick an identified revision and reproduce the Arch/Clang/cppcheck environment in [`dev-analysis.yml`](../.github/workflows/dev-analysis.yml). Record tool versions and retain `build/dev/reports/analyze.json`, full logs, and any failed or timed-out translation units from `python3 tools/dev.py analyze --all`. Investigate compiler failures directly. The generated Bubble parameter header and Clang compile database were already exercised; `ab80513` fixed the Swarm `emplace` issue and was checked with GCC and Clang.
2. **Reconcile the backlog.** Compare the inventory with the historical CI reports, committed baselines, and November cleanup. Use checks, messages, source context, and rename history to distinguish recurring findings, moved-file debt, new findings, and resolved findings. Review ambiguous matches individually and record deduplicated counts by check and component. Identify generated and third-party diagnostics separately while retaining their full output and baseline classification. Keep baselines intact during triage; review any proposed move adjustments or exceptions individually.
3. **Triage defects before style.** Prioritize lifetime, ownership, leak, null, use-after-move, optional access, initialization, bounds, and numeric findings. Reproduce Cppcheck errors and warnings with the CI version and review informational and unused-function reports separately. Fix confirmed defects at the source with focused regressions; document verified false positives before seeking exceptions. The sidecar null report was resolved without suppression, but deterministic allocation-failure coverage for uniform-name and source cloning in `Gles2SidecarModule.cpp` is still open.
4. **Reduce mechanical findings in reviewable batches.** Group naming, braces, const-correctness, designated initializers, and boolean conversions by check and component. Reuse prior fixes and approved exceptions, preserve `.clang-tidy` severity (including the promoted `misc-const-correctness` check), and regenerate generated files through their generators. Run affected tests and check code generation or performance where changes could affect hot paths. Preserve behavior and ABI.
5. **Revisit Memcheck exceptions as dependencies change.** Use the exact cases and evidence in [Memcheck compatibility in CI](#memcheck-compatibility-in-ci) below. Restore individual tests when they produce finished, zero-error XML under the hosted dependency versions. Keep them in LLVM coverage and ASan/UBSan; do not blanket-exclude new driver or Wasmtime tests.

## Memcheck compatibility in CI

The scheduled Memcheck lane excludes only the tests named in [`dev-analysis.yml`](../.github/workflows/dev-analysis.yml). Local `tools/dev.py memcheck` still defaults to all standalone tests, and LLVM coverage plus `dev-check` ASan/UBSan run all of them with no exceptions.

| Driver / runtime | Excluded tests | Reason |
| --- | --- | --- |
| Mesa | `bubble-material-tests`, `compute-tests`, `shader-gles-tests` | Uninitialized-data reports inside Gallium and Mesa's shader cache (zstd/crc32) on software Mesa. |
| Mesa runtime | `smoke-material-tests` | Times out inside Gallium before completing XML under Memcheck. |
| Wasmtime 51 | Nine Wasmtime tests named in `dev-analysis.yml` | Repeated Wasmtime parser/JIT reports and a Valgrind internal crash on `shader-wasm-runtime-tests`. |
| Mesa / Valgrind LibVEX | `rotation-package-tests` | Fails inside Valgrind's translator (`VEX temporary storage exhausted`) under llvmpipe. |
| Mesa runtime | `planet-package-tests` | Exceeds 1800 s software-render timeout under Memcheck. |

## Historical starting points

These counts describe specific past reports and scans, not the current checkout or a fresh baseline.

- The November cleanup (`34e5b34`, `bb3807b`, `65013af`) fixed findings in the window and workspace code; `34e5b34` checked 46 translation units with 865 warnings and zero errors while preserving hot-path code generation and model outputs. The November baseline refresh (`60255d0`) recorded 12,540 clang-tidy and 171 Cppcheck findings.
- [Run 50800536405](https://github.com/JustinBacher/hyprimate/actions/runs/50800536405) on `9e0d64ce` reported 41,298 new clang-tidy and 332 new Cppcheck findings against baselines recorded at `32987b28`. Its clang-tidy output included 40,048 warnings and 1,250 errors, of which 1,207 were `misc-const-correctness`. The historical baseline audit found 853 occurrences tied to 30 paths then missing. The old Cppcheck report included 184 informational, 121 style, 18 error, and nine warning findings; two check-level configuration notices were later filtered.
- The exploratory Clang 23.1.7 scan at `35d5746` used the regenerated `build/dev/default` compile database with GCC-only flags removed. It completed 34 of 35 selected translation units (372 available) and found 7,989 warnings and 225 errors in the deduplicated sample. Naming, braces, implicit boolean conversions, and identifier length dominated; 58 unchecked optional-access findings warrant review. Logs were retained locally at `build/dev/reports/quick-tidy-35d5746/`.
- A separate pre-fix local Clang run found 1,357 error-severity findings, 141 baselined. `2361cd9` addressed initialization and use-after-move reports, and `9f2813b` cleared the observed const-correctness errors. Another follow-up found 679 naming findings in three generated configuration headers; verify the current count before addressing those at the generator.

## Done when

A reproducible inventory has complete raw reports and distinguishes recurring, moved, new, and resolved findings. Confirmed defects have focused regression coverage, including sidecar allocation failure; retained exceptions and accepted baseline entries have a documented review. Mechanical cleanup is verified to preserve required behavior, ABI, and performance. Memcheck compatibility exceptions are tracked until the affected cases can be restored individually.
