## 1. Offline analysis
- [x] 1.1 Add synthetic RED tests for fixed schema, identity, statuses, sequence gaps and percentiles.
- [x] 1.2 Implement minimal standard-library analyzer and CLI; 25 analyzer / 47 total script tests pass, OFF stale-link review fix RED/GREEN and independent re-review complete.

## 2. Actual Android collection
- [x] 2.1 Integrate issue22 working-copy dependency with per-file hashes before device work; its functional/new-KeyFrame checks pass but global coverage issue31 and commit remain pending, not claimed merged/delivered.
- [x] 2.2 Prove actual callback/scope linkage RED, then wire bounded recorder to Service/View/Engine/IC. Actual persisted ZIP verifies exact synthetic text, independent POINTER_UP/UP/space actions, candidate-row draw boundaries, hardware and password controls. Long-press and cross/same-key accessibility interleavings have semantic RED/GREEN and independent re-review.
- [x] 2.3 Add slow-window/store/resource/lifecycle behavior with TDD and real device probes. Recorder/resources 67 ART tests, 24-case Store, real View queue/draw and Service IC-delay controls, blocked destination resource gap/fresh-scope reset, combined clear and process restart pass. Coalescing has 48-test semantic RED/GREEN and actual writer barrier RED/GREEN plus independent re-review; all 17 canonical probes pass. Release data-quality and numerical gates remain in 3.2.

## 3. UI, benchmarks and delivery
- [x] 3.1 Add independent preview/export and failure visibility without v1 drift. Actual SAF Cancel/Back/picker cancellation, pinned bytes/hashes, read failure/retry, rotation and releaseInstance-requested background destruction pass. Foreign-process saved-state policy uses an explicitly simulated old process marker, not a process-death claim. UI resource/window disclosure P2 fixes were re-reviewed; final all-source regressions remain in 3.3.
- [x] 3.2 Run real workload/OFF-ON matrix, select evidence-based gates and verify exact input. Frozen-v2 cold three-pair candidate gates pass after explicitly correcting initial Doctor OFF fixture; prior failed rounds retained. One warm pair, fully disabled, real measuring-phase DEADLINE restoration and a subsequent complete healthy round pass. Seven real Service query/focus/table cases and actual input during blocked export pass with query-specific action groups; canonical list now has 19 probes. Resource numeric gates remain N/A and low-N uncertainty is explicit.
- [x] 3.3 Complete source regressions, independent/adversarial review, documentation, archive and canonical preflight; retain original App100 FAIL under the explicitly accepted 2026-11-30 scope. All26 performance modes on the final product pass. Keep the cross-platform issue open.

Public source delivery and APK publication are proven by PR CI/review and the Android Release, not by this implementation checklist.
