# android-input-performance Specification

## Purpose
Provide bounded, anonymous on-device input timing and resource diagnostics with explicit consent, immutable exports and reproducible OFF/ON measurements.
## Requirements
### Requirement: Measure actual input boundaries
Android diagnostics SHALL correlate actual dispatch, queued callback, engine/lookup/candidate work, UI update/draw and InputConnection return with anonymous operation groups and immutable per-action context.

#### Scenario: Delayed multi-pointer callback
- **WHEN** overlapping gestures queue multiple callbacks before execution
- **THEN** each measured boundary uses its own context and monotonic timestamps without attributing later input to earlier work

### Requirement: Preserve privacy and bounded collection
The channel SHALL remain off by default, exclude sensitive and unknown scopes, use bounded storage and queues, and keep existing Doctor v1 data compatible.

#### Scenario: Collection becomes invalid
- **WHEN** input scope, focus, generation, disable or clear invalidates collection
- **THEN** stale work cannot write back and failures or data gaps are visible

### Requirement: Provide honest reproducible reports
The feature SHALL provide per-stage distributions, exact maxima, slow context, resources and OFF/ON comparisons from real input; missing/coalesced boundaries SHALL NOT be fabricated as zero latency.

#### Scenario: Offline span analysis
- **WHEN** valid fixed-format spans are analyzed
- **THEN** each phase reports nearest-rank percentiles and exact maximum with separate status and sequence-gap counts

#### Scenario: Real workload validation
- **WHEN** Android normal, fast, query, table and focus workloads execute
- **THEN** input text remains correct and the measured samples, resource counters and limitations can be independently checked
