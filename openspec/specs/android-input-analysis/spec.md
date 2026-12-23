# android-input-analysis Specification

## Purpose
Let users independently consent to local input analysis, confirm correction pairs and inspect engine failure observations without leaking content into Doctor or performance diagnostics.
## Requirements
### Requirement: Independent explicit local consent
The system SHALL default analysis to disabled and require independent explicit consent before accepting content. Doctor consent SHALL NOT enable analysis. Analysis content SHALL remain outside Doctor, performance exports and ordinary logs; the app SHALL retain its no-INTERNET and backup restrictions.

#### Scenario: Doctor alone is enabled
- **WHEN** Doctor is enabled and analysis consent has not been given
- **THEN** input SHALL create no analysis content record or queued content snapshot

#### Scenario: A field is unsafe or unknown
- **WHEN** the current logical editor is sensitive, NO_PERSONALIZED_LEARNING, unfocused or not safely classifiable
- **THEN** no automatic content observation SHALL be captured, including through a stale callback

### Requirement: Confirmed pairs and engine facts remain distinct
The system SHALL aggregate explicitly confirmed wrong/correct pairs separately from actual engine rejection and explicit no-match observations. It SHALL NOT infer a correction from ordinary editing, consumed=true or missing committed text.

#### Scenario: A pair is confirmed twice
- **WHEN** the user explicitly confirms the same wrong/correct pair twice
- **THEN** its count SHALL be two and lastSeen SHALL reflect the confirmations; changing category alone SHALL NOT increment count or lastSeen

#### Scenario: The engine has no matching candidate
- **WHEN** an existing explicit query or rejection branch is observed with a valid analysis permit
- **THEN** the original code, fixed reason and language SHALL be recorded once before reset, with no invented correct text and no change to the original input result

#### Scenario: Normal editing has no evidence of a typo
- **WHEN** the user uses Backspace, Escape, an invalid selection index, a valid prefix, empty-composition Space, an entry prefix alone or incomplete phonetic input
- **THEN** the system SHALL retain original behavior and SHALL create neither confirmed typos nor failure observations for those normal events

#### Scenario: Text differs only in spacing or representation
- **WHEN** explicitly confirmed text has leading/trailing spaces, case or Unicode representation distinct from another valid pair
- **THEN** its exact key SHALL remain distinct without silent trimming, case folding or normalization

#### Scenario: An original code cannot be retained safely
- **WHEN** the pre-reset code is empty, invalid or exceeds the per-string cap
- **THEN** the observation SHALL use a typed unavailable reason with null code rather than a truncated or invented code, and SHALL preserve the complete kind/reason/codeKind/language key

### Requirement: Content-free disabled path and valid logical scope
The engine SHALL expose a nullable observation hook without changing EngineResult. A current analysis consent and generation SHALL be checked before content snapshot and bounded offer. Hiding the soft view SHALL NOT by itself invalidate an otherwise valid hardware-input editor.

#### Scenario: Analysis is disabled
- **WHEN** a normal engine rejection occurs with no observer installed
- **THEN** no analysis content snapshot or observation SHALL be allocated or enqueued and input SHALL behave as before

#### Scenario: The analysis adapter fails
- **WHEN** the optional analysis observer encounters its own failure
- **THEN** it SHALL isolate the failure, revoke collection and preserve the original engine result and input behavior

#### Scenario: A logical scope changes
- **WHEN** the editor changes or input finishes
- **THEN** the old permit SHALL be invalid before the next content event and late notifications SHALL NOT reactivate it

### Requirement: Bounded durable local aggregation
The system SHALL use one private bounded snapshot, strict typed parsing and an independent bounded observation queue. It SHALL cap records at 2048 keys or 1 MiB, strings at 64 valid Unicode code points, and ordinary retention at 30 days. It SHALL preserve UNKNOWN and show dropped/pruned counts instead of claiming complete collection.

#### Scenario: An input record is malformed
- **WHEN** a record has invalid schema, enum, count, Unicode, controls or size
- **THEN** parsing SHALL return a visible failure rather than a silently partial success or empty replacement

#### Scenario: The queue fills
- **WHEN** a new automatic observation exceeds the bounded queue
- **THEN** offer SHALL return promptly, increment visible loss accounting and preserve normal input; a manual command SHALL NOT be silently discarded as an observation

#### Scenario: The wall clock moves backwards
- **WHEN** a subsequent confirmed event has an earlier wall time
- **THEN** aggregation SHALL not fabricate later occurrences or negative age, and SHALL not move the stored lastSeen backwards

### Requirement: Revocation and control acknowledgments
Disable and clear SHALL immediately revoke capture in RAM and invalidate old generations. Successful acknowledgment SHALL follow a durable control barrier, after which no old queued content may be saved. Clear SHALL affect only analysis-owned files and SHALL disable collection. Failures SHALL remain visible and SHALL NOT be labeled as saved state.

#### Scenario: Old work is queued during disable
- **WHEN** an older drain or write exists and the user disables analysis
- **THEN** successful disable acknowledgment SHALL occur only after the old work can no longer land after the persisted disabled state

#### Scenario: Clear fails
- **WHEN** a real storage failure prevents clear completion
- **THEN** current capture SHALL stay revoked, incomplete persistence SHALL be visible, and retry SHALL preserve unrelated tables, phrases and Doctor files

### Requirement: User inspection and exact voluntary export
The settings page SHALL support pair confirmation, category editing, separate rankings, deletion, clear-and-disable and voluntary SAF export. Form input SHALL exclude ambient capture while explicit confirmation remains available after consent. Export SHALL save exactly the immutable bytes previewed; cancellation SHALL keep local records and make no network request.

#### Scenario: The user exports while new observations arrive
- **WHEN** new records arrive after preview and the user saves the preview
- **THEN** the external bytes SHALL equal the reviewed snapshot rather than silently including newer records

#### Scenario: The page rotates
- **WHEN** the page is recreated before a manual save is acknowledged
- **THEN** it SHALL NOT submit the confirmation again; an invalidated export preview SHALL require a new review

#### Scenario: A user inspects the rankings
- **WHEN** the user opens confirmed pairs or engine observations
- **THEN** each entry SHALL show its count, lastSeen time and known or UNKNOWN classification, using deterministic count/lastSeen/key ordering

### Requirement: Derived hints stay separate from recorded facts
The analysis page MAY show a hint computed on demand from the stored record and the bundled local tables. A hint SHALL be labelled 推測, SHALL appear for a confirmed pair only while its stored category is UNKNOWN, and for an observation only when the code was a Traditional Chinese root or homophone code that had no match or exceeded the length limit. Hints SHALL NOT be stored, exported, logged, counted, sent to Doctor, preselected as a category, or used to change candidates or input. Both platforms SHALL produce identical results for the shared synthetic data in `shared/testdata/analysis/hints-v1.tsv`. When the local tables are unavailable the page SHALL show the original record without a hint and without an error.

#### Scenario: An uncategorised pair has an explainable cause
- **WHEN** a confirmed pair with category UNKNOWN differs by one keystroke, a shifted Space, a shared code, a reading or a missing or extra character
- **THEN** the page SHALL show the likely cause as 推測 while the stored category, count, lastSeen and exported bytes remain unchanged

#### Scenario: The user has chosen a category
- **WHEN** the stored category is not UNKNOWN
- **THEN** no cause hint SHALL be shown for that pair

#### Scenario: A code has no match
- **WHEN** an observation holds a Traditional Chinese root code with no match
- **THEN** the page SHALL list at most five likely characters with their codes, ordered by likelihood, and SHALL NOT present any of them as confirmed text

#### Scenario: No cause is likely
- **WHEN** the difference cannot be explained by the rules
- **THEN** the page SHALL show no hint rather than an unsupported guess

### Requirement: Android regression evidence
Tests SHALL use synthetic content, one serially owned Android emulator and semantic RED/GREEN evidence. They SHALL verify real engine-to-file, UI, SAF, privacy, lifecycle, caps, revocation, existing input behavior and OFF/ON overhead. JVM tests alone SHALL NOT stand in for those device conditions.

#### Scenario: Android evidence is complete
- **WHEN** the Android implementation is reviewed
- **THEN** the report SHALL state tested build and conditions and keep physical-device, Windows and any unpassed coverage gates explicit rather than closing the cross-platform issue
