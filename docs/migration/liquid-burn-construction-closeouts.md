[docs/migration/liquid-burn-construction-closeouts.md#C630]
PUT <123:
## Stock compositor-owned package blur (2026-12-08)

Ten scoped native-compositor package blur cases succeeded on stock Hyprland 0.57.2 (`hyprland 0.57.2-2.1`, commit `11cbc6c577b84ffb1edf4df3fc5b6128c3ae6947`), binary SHA173f27d769a7e0ea40236cda36a17cca0105dc99d09b01cb9fb1c61782056243, with plugin `f0247b6081b997f20ddcaff30ae9f40cbd227f99171777146157c5d5da75c933`. All ran on NVIDIA RTX 2070 SUPER (PCI `0000:04:00.0`, `/dev/dri/renderD130`) at 1280×960, opacity 0.82, rounding 22, blur size 3, two passes. Artifacts: `.project-manager/evidence/package-blur-stock-2026-12-08/native-cases/<case>/`.

| Case | Submission route | Phase | Shader frames queued / paired callbacks | Scale / transform | Native ref & exact restoration | Output screencopy | Capture re-render |
|------|------------------|-------|-----------------------------------------|-------------------|--------------------------------|-------------------|-------------------|
| lz | posed/native masked blur | close | 57 queued (ticks 1–57) | 1 / 0 | — | Session.snap/grim | not evaluated |
| lc | posed/native masked blur | close | 85 queued (ticks 1–85) | 1 / 0 | — | Session.snap/grim | not evaluated |
| cc | posed/native masked blur | close | 77 queued (ticks 3–79, duplicates) | 1 / 0 | — | Session.snap/grim | not evaluated |
| pc | posed/native masked blur | close | 39 queued (ticks 2–40, duplicates) | 1 / 0 | — | Session.snap/grim | not evaluated |
| c0 | mapped paired | move | 62 paired | 1 / 0 | — | Session.snap/grim | not evaluated |
| c1 | mapped paired | resize | 113 paired | 1 / 0 | — | Session.snap/grim | not evaluated |
| p0 | mapped paired | move | 58 paired | 1 / 0 | — | Session.snap/grim | not evaluated |
| p1 | mapped paired | resize | 54 paired | 1 / 0 | — | Session.snap/grim | not evaluated |
| p2 | mapped paired | open | 47 paired | 1 / 0 | — | Session.snap/grim | not evaluated |
| **pr** | mapped paired | move | 2 native repair | **1.25 / 1** | **captured; exact=true** | Session.snap/grim | not evaluated |

Counts and profiler samples differ from finalized queued receipts in lz (57 queued vs 56 close) and c1 (112 counts vs 113 paired); these are different samples, not errors.

**Parent visual inspection of `lz/close-active.png`:** a deformed circular patch blurs background lines and text with ZERO shader color and no retained-source glyphs. Actual native blur participation is witnessed, not fidelity or parity.

**Final rerun outcomes (2026-12-08, plugin `df53d2061680bcebb10e566f76b10c0f7038f6f174a764aab49b4a35bd6d37c6`):**

The originally failed cases `ln`, `l0`, `c2`, `lr` now pass. Artifacts: `.project-manager/evidence/package-blur-stock-2026-12-08/native-reruns/<case>/`.

| Case | Route | Outcome | Counts | Paired callbacks / native repair | Scale / transform | Native ref |
|------|-------|---------|--------|----------------------------------|-------------------|------------|
| ln | native_unwarped fixed Close | PASS | close: 85 | 1 native_unwarped receipt | 1 / 0 | — |
| lc | posed fixed Close | PASS | close: 85 | 85 queued ticks 1–85 | 1 / 0 | — |
| l0 | Liquid mapped (open+move+resize) | PASS | open:31, move:55, resize:44 | paired: 31/55/44 | 1 / 0 | — |
| lr | Liquid injected-matte rejection | PASS | open:1, move:1, resize:4 | native_repair: 1/1/4 | 1 / 0 | captured; exact |
| c2 | Cloth Open | PASS | open: 127 | paired: 127 | 1 / 0 | — |

**Recenter cases (r0, r1, r2, r3):** NOT package Close passes. All four logged explicit source denial: `shader close using native fallback: recentered snapshot exterior is not certified`. Blur off (r0, r2) and on (r1, r3). No new source authorization. Source recenter authorization remains unchanged from the investigation above.

The native/model fix tracks current preblur facts before first presentation without unfreezing the retained snapshot. Output screencopy is compositor output, not source proof; capture re-render eligibility was not evaluated. Native/Mesa scoped runtime, model and material checks passed; no retirement or performance claim follows.

