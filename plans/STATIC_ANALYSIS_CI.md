# Static analysis CI remediation plan

## Goal

Restore the scheduled `dev-analysis` workflow without weakening its existing static-analysis ratchet or silently accepting unreviewed findings. Leave the workflow failing until the remaining findings have been resolved or individually reviewed under the repository's existing baseline and policy process.

## Evidence and current state

- The latest recorded `dev-analysis` run is [50800536405](https://github.com/JustinBacher/hyprimate/actions/runs/50800536405), on `9e0d64ce`. It reported 41,298 new clang-tidy findings and 332 new cppcheck findings against baselines recorded at `32987b28`. These are historical counts, not a measurement of the current checkout.
- The November 16–24 lint cleanup remains in the current branch's history. `34e5b34` verified 46 translation units with 865 warnings and zero errors while preserving hot-path code generation and model outputs. `bb3807b` and `65013af` subsequently cleared findings in the window and workspace code. The November 25 baseline refresh (`60255d0`) recorded 12,540 clang-tidy and 171 cppcheck findings as existing debt. Recover that prior work when investigating today's backlog.
- The old clang-tidy CI report included 40,048 warnings and 1,250 errors. Most errors were `misc-const-correctness` (1,207); other error categories included initialization, use-after-move, compiler diagnostics, potential leaks and a potential null dereference. Large warning categories included naming, braces, designated initializers and implicit boolean conversions. The codebase has grown substantially since the baseline. The classifier's keys include file paths, so moving a file can also make an existing diagnostic appear new. At the current revision, 853 clang-tidy baseline occurrences referred to 30 paths that no longer exist. Establish which findings survived moves, which were fixed and later returned, and which are genuinely new before attributing the increase to source regressions.
- A local exploratory clang-tidy scan at `35d5746` with LLVM 23.1.7 and the project policy completed 34 of 35 selected translation units (372 available); the large window animation test timed out. It used the regenerated `build/dev/default` compile database with GCC-specific flags removed for Clang. The deduplicated, project-relative inventory contained 7,989 warnings and 225 errors, of which 215 were const-correctness, eight variable initialization, one potential null dereference and one compiler error. Naming (2,235), braces (1,847), implicit boolean conversions (813) and identifier length (651) dominated the warning counts; 58 unchecked optional-access findings also warrant review. Raw logs and the summary were retained locally in `build/dev/reports/quick-tidy-35d5746/`. The sample identifies priorities but does not establish repository-wide counts.
- Direct object compilation with lint disabled reproduced the `SwarmLiveStyle.cpp:139` failure under Clang 23.1.7; GCC compiled it successfully. The no-argument `std::optional::emplace()` call fails Clang's constructibility check for `SPackageWindowRequest::PackageSpec`. Treat this as a compiler compatibility issue. `Gles2SidecarModule.cpp` compiled successfully with both compilers and produced two potential null-pointer findings under clang-tidy. Review the analyzer paths, which rely on inconsistent assumptions about container emptiness and size, before deciding whether either is a real defect.
- The old cppcheck report included 184 informational, 121 style, 18 error and 9 warning findings. Two check-level notices are now filtered as configuration noise in the working tree; this does not resolve the remaining findings. Several inspected reports appear to be false positives involving spans, shared ownership, fixed-size spans or already-initialized test objects, but each remaining blocking diagnostic needs verification.
- Changes accompanying this plan fix the bubble test's missing generated parameter header, a native swarm test's unqualified resource type, and a sidecar allocation-failure leak. The existing sidecar test passed, but it does not inject the allocation failure; add a targeted regression test. Coverage and Valgrind CI setup fixes are also included. None of these changes has been verified by a new GitHub Actions run.
- The checkout and its HEAD changed during investigation. Do not treat the old run or a scan of a moving working tree as a fresh baseline.

## Work

1. **Restore Clang compilation and establish a reproducible inventory.** On a stable, identified revision in the same Arch/Clang/cppcheck environment as `.github/workflows/dev-analysis.yml`, confirm `generate-all` produces the bubble producer's `parameter_indices.hpp` and configure a Clang compile database. Record the current compiler and analyzer versions. Resolve the confirmed `SwarmLiveStyle.cpp` `emplace` failure first, verify the affected code compiles with both Clang and GCC without lint, and investigate any other `clang-diagnostic-error` with a direct compiler invocation. Run `python3 tools/dev.py analyze --all` and preserve `build/dev/reports/analyze.json` and the complete analyzer logs. Record translation units that failed or timed out so partial output cannot be mistaken for successful analysis.
2. **Reconcile the backlog with the November cleanup.** Compare the fresh inventory to the old CI report, the recorded baseline and the November cleanup patches. Use check, message, source context, and Git rename or move history to identify recurring findings, inherited debt in moved files, genuinely new findings and resolved findings. Review ambiguous matches individually. Keep the committed baseline intact throughout this comparison. Report deduplicated counts by check and component, and identify generated and third-party diagnostics separately for triage while retaining the full output and existing CI classification.
3. **Triage potential defects across both analyzers.** Address compiler diagnostics, leak/null-dereference and lifetime or ownership findings, use-after-move, unchecked optional access, uninitialized variables, bounds and unsafe numeric conversions before mechanical style findings. Verify the reported control flow and actual initialization, ownership and API requirements before changing code. The sidecar null-pointer reports merit particular review, along with a deterministic allocation-failure/leak regression test for uniform name and source cloning in `Gles2SidecarModule.cpp`. Reproduce cppcheck errors and warnings with the CI version independently; review informational and unused-function reports separately. Fix confirmed defects at their source with focused regression coverage. Document and narrowly handle false positives only after establishing why they are safe.
4. **Reduce mechanical lint findings in reviewable batches.** Group naming, braces, const-correctness, designated initializers, implicit boolean conversions and other mechanical findings by component and check. Reuse the November fixes and their approved exceptions where applicable. Remember that `misc-const-correctness` is promoted to error severity by policy. Confirm each mechanical edit preserves behavior, ABI requirements and project conventions. Avoid unnecessary initialization or copying in hot paths, use the previous cleanup's code-generation or performance checks where changes could affect runtime cost, regenerate generated files through their generators, and run affected tests after each batch. Preserve the current `.clang-tidy` policy unless a separately reviewed policy change is warranted.
5. **Review the ratchet deliberately.** Keep `tools/dev/baselines/` and `tools/dev/policy.json` unchanged while fixing findings. Triage-only filters, grouping, and exclusions must leave complete raw reports and CI enforcement intact. If maintainers choose to accept residual debt, review the baseline diff and any narrowly scoped exceptions explicitly, including their effect on blocking errors; verify any move-related baseline adjustments against the original findings. Avoid blanket suppressions or an unreviewed bulk baseline refresh.
6. **Verify end to end.** Run the affected GCC and Clang builds, focused tests for changed code, the CI Python checks and a fresh `python3 tools/dev.py analyze --all`; inspect every report section and verify all expected analyzers and translation units completed. Run the workflow on the intended revision and confirm its analyze, memcheck, coverage and build-profile jobs. Keep the failing status visible until this succeeds or reviewed exceptions are recorded.

## Done when

- The affected code compiles with Clang and GCC, and the fresh full analysis has no unreviewed blocking findings, compiler errors, timeouts or analyzer execution failures. The existing ratchet still detects a newly introduced finding.
- The inventory accounts for recurring violations, moved-file debt, genuinely new findings and resolved findings, with complete raw reports available for inspection.
- Confirmed defects have regression coverage, including sidecar allocation failure; any remaining exceptions or accepted baseline entries have a documented review. Mechanical cleanup has preserved required behavior and performance.
- A GitHub Actions `dev-analysis` run on the intended revision succeeds, with reports retained for inspection.

## Progress checklist

Check off a sub-step when complete; check off its parent when all applicable sub-steps are complete. Record evidence and explain any inapplicable work. Historical observations alone do not establish completion on the intended revision.

| Status | Step | Area / work |
| --- | --- | --- |
| ☐ | 1 | **Clang compilation and reproducible inventory** |
| ☐ | 1.1 | Identify a stable revision and reproduce the CI environment; record compiler and analyzer versions. |
| ☐ | 1.2 | Confirm `generate-all` produces the bubble parameter header and configure the Clang compile database. |
| ☐ | 1.3 | Resolve the Swarm `emplace` compilation failure and verify the affected code with Clang and GCC. |
| ☐ | 1.4 | Investigate other compiler errors directly; run full analysis and retain raw reports, logs, failures, and timeouts. |
| ☐ | 2 | **Backlog reconciliation** |
| ☐ | 2.1 | Compare fresh results with the historical CI report, baseline, and November cleanup. |
| ☐ | 2.2 | Trace moved files and review ambiguous matches; classify recurring, inherited, new, and resolved findings. |
| ☐ | 2.3 | Report deduplicated counts by check and component; identify generated and third-party findings while preserving full reports. |
| ☐ | 3 | **Potential defects** |
| ☐ | 3.1 | Triage compiler, lifetime, ownership, leak, null, optional, initialization, bounds, and numeric findings before style work. |
| ☐ | 3.2 | Review sidecar null reports and add a deterministic allocation-failure regression test for uniform-name and source cloning. |
| ☐ | 3.3 | Reproduce cppcheck errors and warnings with the CI version; review other diagnostic categories separately. |
| ☐ | 3.4 | Fix confirmed defects with focused regression coverage and document verified false positives. |
| ☐ | 4 | **Mechanical lint cleanup** |
| ☐ | 4.1 | Group findings by component and check; assess prior fixes and approved exceptions. |
| ☐ | 4.2 | Apply reviewable batches, preserve ABI and behavior, regenerate generated files correctly, and test affected code. |
| ☐ | 4.3 | Check code generation or performance where hot-path changes may affect runtime cost. |
| ☐ | 5 | **Ratchet and policy review** |
| ☐ | 5.1 | Preserve baselines, policy, complete reports, and CI enforcement while fixing findings. |
| ☐ | 5.2 | Individually review any proposed residual baseline entries, move-related adjustments, and narrowly scoped exceptions. |
| ☐ | 5.3 | Verify the ratchet still detects a newly introduced finding. |
| ☐ | 6 | **End-to-end validation** |
| ☐ | 6.1 | Run affected GCC and Clang builds, focused tests, and CI Python checks. |
| ☐ | 6.2 | Run fresh full analysis; inspect all reports and confirm all expected analyzers and translation units complete. |
| ☐ | 6.3 | Run `dev-analysis` on the intended revision; verify analyze, memcheck, coverage, and build-profile jobs and retain reports. |
| ☐ | 6.4 | Confirm no unreviewed blocking findings, compiler errors, timeouts, or analyzer failures remain; record reviewed exceptions and limitations. |
