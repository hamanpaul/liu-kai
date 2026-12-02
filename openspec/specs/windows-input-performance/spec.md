# windows-input-performance Specification

## Purpose
Measure anonymous Windows input phases and resource context, and validate text integrity and performance with reproducible workloads and clearly separated timing boundaries.
## Requirements
### Requirement: Anonymous attributable phases and bounded context
Windows SHALL measure engine actions including lookup, candidate, settings/table-load and existing TSF boundaries using monotonic time and operation identity. It SHALL provide slow-event context derived offline from bounded existing event streams and fixed resource samples, with explicit missing/drop/epoch/scope. Diagnostic failure SHALL NOT change input results. No input text, code, candidate or raw key SHALL enter anonymous diagnostics.

#### Scenario: Candidate update is slow
- **WHEN** candidate layout/publishing is delayed
- **THEN** its own measured phase SHALL expose that delay without falsely assigning it to the already-completed edit phase

#### Scenario: Scope changes during a slow window
- **WHEN** a window overlaps clear, disable, focus loss or a sensitive/unknown scope
- **THEN** stale context SHALL be invalidated rather than joined across the security boundary

### Requirement: Reproducible performance and text integrity
Repository tests SHALL include real foreground OS keyboard routing and complete expected-text comparison at multiple measured input rates, cold/warm/focus/candidate/mode conditions and controlled loads. Diagnostic drops SHALL be evaluated separately from text loss. Offline summaries SHALL report sample count, distributions, maxima, missing data and limits.

#### Scenario: A same-length output has swapped characters
- **WHEN** output length and event counts match but character order differs
- **THEN** the full-text oracle SHALL reject the run

#### Scenario: High-load regression remains
- **WHEN** a baseline-equivalent high-load candidate run still violates the declared comparison gate
- **THEN** the result SHALL remain a failure requiring diagnosis instead of being replaced by low-load results; newly introduced regressions SHALL be fixed, while pre-existing limitations SHALL retain their evidence and measured improvement priorities without a false universal latency claim

#### Scenario: Only synchronous callback is measured
- **WHEN** timing wraps only a TSF synchronous API
- **THEN** reporting SHALL state that boundary and SHALL NOT label it keyboard-to-painted-text latency
