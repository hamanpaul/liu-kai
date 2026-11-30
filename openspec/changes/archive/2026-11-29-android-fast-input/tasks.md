## 1. Reproduce and fix
- [x] 1.1 Add framework callback lifecycle test and observe intended RED on baseline widget.
- [x] 1.2 Implement minimal shared widget guard with lifecycle cancellation.
- [x] 1.3 Pass targeted instrumentation and negative lifecycle controls.

## 2. Verify and deliver
- [x] 2.1 Pass exact synthetic/real 40/80ms controls and existing input/gesture regressions in the single AVD: final unchanged-product TestPilot 118/118 and 37 framework lifecycle cases pass.
- [x] 2.2 Pass JVM/plugin/input regressions and independent review; preserve raw App100 FAIL under the explicitly accepted 2026-11-30 scope in docs/android-coverage-acceptance-20261130.md.
- [x] 2.3 Finalize validation/changelog, spec archive and canonical preflight for source delivery.

Public delivery is tracked by the PR's commit/CI/review and the Android Release; this implementation checklist does not claim a published APK in advance.
