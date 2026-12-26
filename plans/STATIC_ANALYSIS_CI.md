# Static analysis CI remediation plan

**Status: complete. `dev-analysis` is green on `main`.** Remaining analyzer triage, lint cleanup, and Memcheck compatibility follow-up are tracked in the [static analysis backlog](STATIC_ANALYSIS_BACKLOG.md).

On `main` at `972de08`, [dev-analysis run 52005685523](https://github.com/JustinBacher/hyprimate/actions/runs/52005685523) passed all seven jobs: static analysis, LLVM coverage, core build profiling, and all four Memcheck shards. The Memcheck reports show 109 tests run with zero failures and 15 documented Memcheck-only exceptions, which remain covered by ASan/UBSan and LLVM coverage. [dev-check also passed](https://github.com/JustinBacher/hyprimate/actions/runs/52005686610) on the same revision.

Earlier, the candidate-branch run [51969097624](https://github.com/JustinBacher/hyprimate/actions/runs/51969097624) on `0985eda` passed all seven jobs: clang-tidy, Cppcheck and scan-build completed with advisories and no new blocking errors; optional IWYU and CodeQL were not installed. The four Memcheck shards ran 112 cases with zero failures and reported 15 exact exceptions, which stay in coverage and ASan/UBSan. Coverage and core build profiling passed, and the report artifacts are attached to the run.

The first remediation run, [51946471571](https://github.com/JustinBacher/hyprimate/actions/runs/51946471571) on `2df1819`, passed `analyze --all`, LLVM coverage and core build profiling; the first Memcheck pass ran 114 tests and reported nine failures, addressed below. Earlier evidence from [51192097343](https://github.com/JustinBacher/hyprimate/actions/runs/51192097343) on `d62e25c` passed coverage and build-profile, with analysis and memcheck failing.

[51962511062](https://github.com/JustinBacher/hyprimate/actions/runs/51962511062) on `01bd1a9` passed static analysis, coverage, core build profiling, and the Paper and other Memcheck shards. The graphics and Cloth shards failed; these uncovered an exec-reporting issue and a Cloth continuity race rather than further test exclusions.

## Goal

Restore the scheduled `dev-analysis` workflow with an error-only blocking static-analysis gate. New warnings and lower-severity findings remain visible as advisories and continue to be tracked against the baseline. New unexempted error-severity findings block CI, including checks explicitly promoted to errors by `.clang-tidy`. Compiler errors, required analyzer execution failures and incomplete analysis also block CI. Preserve the repository's existing baseline and reviewed-exception process for diagnostic debt.

## Remediation evidence

New unexempted analyzer errors block the gate, including findings promoted by `.clang-tidy`. Compiler errors and failed or incomplete analyzer runs block regardless of baseline or exception status. Other new severities remain advisory in the JSON reports, capped GitHub warning annotations, and the job summary. Baselines and exception policy were unchanged; the gate change added no baseline entries or static-analysis exceptions. `tests/test_static_analysis_gate.py` covers the classification and is wired into `dev-check`; a local real Clang/cppcheck fixture verified a warning-only pass with annotations, a new promoted error blocking, a baselined promotion passing, and compiler errors blocking regardless of exceptions.

### Current source fixes

The remaining sidecar extension copy now occurs only in the nonempty branch, and continuation probes reference owned storage directly so their lifetime does not depend on container analysis. Dedicated tests preserve allocation identity without relying on container analysis. Burn v1 and v2 have distinct C++ type names while their wire layouts remain unchanged. Cppcheck parser and test findings were addressed without changing analyzer baselines or policy. These targeted checks are separate from the whole-project gate and from hosted confirmation.

The whole-project Cppcheck gate returned 0 with advisory findings and no new blocking errors. A 122-translation-unit changed-source Clang sweep identified remaining promoted diagnostics; each was rechecked after its fix, with no errors in the corrected translation units. The five-test Memcheck regression subset completed with zero errors, and the isolated core build-profile passed. These are local results, not a new hosted `dev-analysis` run.

### Memcheck compatibility in CI

The scheduled memcheck lane excludes exactly the tests named in `../.github/workflows/dev-analysis.yml`. The local `tools/dev.py memcheck` command still defaults to the full test selection, and LLVM coverage plus the `dev-check` ASan/UBSan runs execute all of these tests with no new exceptions. None of this suppresses project diagnostics.

| Driver / runtime | Excluded tests | Current evidence |
| --- | --- | --- |
| Mesa | `bubble-material-tests`, `compute-tests`, `shader-gles-tests` | Run 51192097343 reported uninitialized data in Gallium and in the Mesa shader cache (zstd/crc32) on the historical runner Mesa. Local Mesa 26.3.2 with a cache-disabled software run still reported Gallium startup and use issues, and forcing 128-bit/SSE2 did not remove them. The workstation reproduced the startup-report class in compatible EGL cases, but gl-context, MRT split, volume lowering and the sidecar each completed with zero Memcheck reports in a fresh Arch container using the workflow's Mesa 26.3.3 and Valgrind 3.25.1. They remain in the Memcheck lane. |
| Mesa runtime | `smoke-material-tests` | Run 51192097343 never completed its XML after 30 minutes. A local run still spent its 15-minute probe inside Gallium rather than reaching a completed report. |
| Wasmtime 51 | The nine tests named in the workflow | Repeated parser/JIT errors in the Wasmtime library and a Valgrind internal crash for `shader-wasm-runtime-tests`. In a local worker-test probe, generic x86 and Pulley with explicit traps avoided the unrecognized native JIT instruction but still produced two Wasmtime parser reports. |
| Mesa / Valgrind LibVEX | `rotation-package-tests` | The run failed inside Valgrind's translator with "VEX temporary storage exhausted" while rendering through llvmpipe. |
| Mesa runtime | `planet-package-tests` | Its XML was unfinished after the complete software image comparison timed out at 1800 seconds. |

The [backlog](STATIC_ANALYSIS_BACKLOG.md#work) tracks when individual tests can return to Memcheck. They remain in LLVM coverage and ASan/UBSan.

The five custom allocation test executables, including Paper workers, keep their overrides by opting out of per-executable Valgrind interposition, which leaves normal libc and libstdc++ interception in place. Missing, truncated, stale or unfinished reports and command failures still fail. The Cloth recording tests now use bounded completion waits sized for instrumented execution while preserving zero-time polls and failure assertions.

The hosted follow-up gives each PID its own XML, so the forked cache, sidecar and Planet depth tests stay instrumented and their child reports still gate. GLES2 resources now destroy their own pbuffer and context instead of suppressing reported leaks, and the plugin-import regression checks GOT-slot reuse without requiring libc to recycle the opaque dlopen handle. Memcheck is partitioned into four parallel jobs with the exact exclusions above, and GLES2 fixture pairs stay together.

Four GLES parity tests must trace their same-binary ES3 reference exec to complete child XML; real child errors remain fatal. Cloth now displays the captured handoff pose at time zero regardless of whether quantized worker samples are ready, and the launch regression's bounded coordinator, rather than a race between independent timeouts, controls the paused worker.

## Completion checklist

| Status | Step | Area / work |
| --- | --- | --- |
| ☑ | 5 | **Error-only CI gate and ratchet** |
| ☑ | 5.1 | Make warning-level and lower-severity findings advisory, surface them in GitHub Actions, and keep new unexempted errors and compiler or analyzer failures blocking. |
| ☑ | 5.2 | Preserve baselines and complete reports; individually review any proposed residual baseline entries, move-related adjustments, and narrowly scoped exceptions. |
| ☑ | 5.3 | Add classification tests verifying that new warnings are detected and reported without failing CI, new unexempted errors fail, baseline and exception handling is preserved, and compiler or analyzer failures remain blocking. |
| ☑ | 6 | **End-to-end validation** |
| ☑ | 6.1 | Run affected GCC and Clang builds, focused tests, and CI Python checks. Scoped compiler and Python checks plus hosted builds passed on the candidate. |
| ☑ | 6.2 | Run fresh full analysis; inspect all reports and confirm all expected analyzers and translation units complete. Run 52005685523 on main (`972de08`) passed static analysis; the candidate run documented that optional IWYU and CodeQL were not installed. |
| ☑ | 6.3 | Run `dev-analysis` on the intended revision; verify analyze, memcheck, coverage, and build-profile jobs and retain reports. Run 52005685523 verified all seven jobs on main (`972de08`), with reports attached. |
| ☑ | 6.4 | Confirm warning-only results succeed with visible advisories, no unreviewed blocking findings or execution failures remain, and reviewed exceptions and limitations are recorded. The main run passed the error-only gate; the documented Memcheck exceptions remain unchanged. |
