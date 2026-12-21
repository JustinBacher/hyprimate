# Static analysis CI remediation plan

## Goal

Restore the scheduled `dev-analysis` workflow without weakening its existing static-analysis ratchet or silently accepting unreviewed findings. Leave the workflow failing until the remaining findings have been resolved or individually reviewed under the repository's existing baseline and policy process.

## Evidence and current state

- The latest recorded `dev-analysis` run is [50800536405](https://github.com/JustinBacher/hyprimate/actions/runs/50800536405), on `9e0d64ce`. It reported 41,298 new clang-tidy findings and 332 new cppcheck findings against baselines recorded at `32987b28`. These are historical counts, not a measurement of the current checkout.
- The old clang-tidy report included 40,048 warnings and 1,250 errors. Most errors were `misc-const-correctness` (1,207); other error categories included initialization, use-after-move, compiler diagnostics, potential leaks and a potential null dereference. Large warning categories included naming, braces, designated initializers and implicit boolean conversions. The volume reflects substantial code growth since the baseline; the line-independent classifier is not itself a demonstrated cause.
- The old cppcheck report included 184 informational, 121 style, 18 error and 9 warning findings. Two check-level notices are now filtered as configuration noise in the working tree; this does not resolve the remaining findings. Several inspected reports appear to be false positives involving spans, shared ownership, fixed-size spans or already-initialized test objects, but each remaining blocking diagnostic needs verification.
- Changes accompanying this plan fix the bubble test's missing generated parameter header, a native swarm test's unqualified resource type, and a sidecar allocation-failure leak. The existing sidecar test passed, but it does not inject the allocation failure; add a targeted regression test. Coverage and Valgrind CI setup fixes are also included. None of these changes has been verified by a new GitHub Actions run.
- The checkout and its HEAD changed during investigation. Do not treat the old run or a scan of a moving working tree as a fresh baseline.

## Work

1. **Establish a reproducible inventory.** On a stable, identified revision in the same Arch/Clang/cppcheck environment as `.github/workflows/dev-analysis.yml`, run `python3 tools/dev.py analyze --all`. Preserve `build/dev/reports/analyze.json` and the analyzer logs, including tool versions and revision. Confirm `generate-all` produces the bubble producer's `parameter_indices.hpp` before analysis. Compare counts to the old run and separate new findings from resolved or already-baselined findings.
2. **Resolve compiler and high-severity diagnostics first.** Investigate every current `clang-diagnostic-error`, analyzer leak/null-dereference, use-after-move and uninitialized-variable report. The old run also reported an `emplace` error in `SwarmLiveStyle.cpp`; determine whether it still reproduces with the current toolchain. Fix real defects at their source, with focused regression tests; document and narrowly handle a false positive only after establishing why it is safe. Add a deterministic allocation-failure/leak test for uniform name and source cloning in `Gles2SidecarModule.cpp`.
3. **Triage cppcheck independently.** Reproduce remaining error and warning diagnostics with the CI tool version. Verify ownership/lifetime claims, bounds, initialization and parsing errors rather than assuming all are false positives. Fix real issues and retain diagnostic coverage; review informational and unused-function reports separately. Do not blanket-suppress a check to make the job green.
4. **Reduce the clang-tidy backlog in reviewable batches.** Group remaining findings by check and affected component; fix actual correctness issues before style issues. Apply mechanical changes only where behavior and project conventions remain intact, regenerate generated files through their generators, and run affected tests after each batch. Preserve the current `.clang-tidy` policy unless a separately reviewed policy change is warranted.
5. **Review the ratchet deliberately.** Keep `tools/dev/baselines/` and `tools/dev/policy.json` unchanged while fixing findings. If maintainers choose to accept residual debt, review the baseline diff and any narrowly scoped exceptions explicitly, including their effect on blocking errors, before updating them. Do not turn existing failures into passes through an unreviewed bulk baseline refresh.
6. **Verify end to end.** Run the focused tests for changed code, the CI Python checks and a fresh `python3 tools/dev.py analyze --all`; inspect every report section, not only the exit code. Run the workflow on the intended revision and confirm its analyze, memcheck, coverage and build-profile jobs. Keep the failing status visible until this succeeds or reviewed exceptions are recorded.

## Done when

- The fresh analysis has no unreviewed blocking findings, compiler errors or analyzer execution failures, and the existing ratchet still detects a newly introduced finding.
- Confirmed defects have regression coverage, including sidecar allocation failure; any remaining exceptions or accepted baseline entries have a documented review.
- A GitHub Actions `dev-analysis` run on the intended revision succeeds, with reports retained for inspection.
