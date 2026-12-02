# windows-input-analysis Specification

## Purpose
Provide independently consented, bounded local Windows input analysis with manual correction-pair review, privacy-safe engine observations and explicit preview/export controls.
## Requirements
### Requirement: Independent private analysis
Windows SHALL default analysis to disabled and require independent explicit consent. Confirmed pairs and actual engine observations SHALL remain distinct and local. Doctor/performance exports and ordinary logs SHALL exclude all analysis content. It SHALL NOT read host surrounding text, infer corrections from editing, auto-correct, or reorder candidates.

#### Scenario: Doctor is on but analysis is off
- **WHEN** an engine no-match occurs with Doctor enabled alone
- **THEN** no analysis content snapshot or queued content record SHALL be created

#### Scenario: Trial input is not accepted
- **WHEN** a trial Engine operation is not adopted because edit failed or scope/generation changed
- **THEN** it SHALL create no external analysis observation and preserve original input behavior

### Requirement: Exact bounded aggregation and controls
The system SHALL retain exact confirmed text pairs, typed engine facts, UNKNOWN classifications, count and lastSeen, capped at 2048 keys/1 MiB/30 days and 64 Unicode code points per string. It SHALL show loss/prune and malformed-state failures. Independent generation and durable control barriers SHALL prevent revoked observations from landing after successful disable/clear acknowledgment.

#### Scenario: Pair confirmation and category edit
- **WHEN** the same pair is confirmed twice and then its category is changed
- **THEN** count SHALL remain two after the category edit and lastSeen SHALL reflect confirmations only

#### Scenario: Unknown or sensitive scope
- **WHEN** current scope is unknown, sensitive, unfocused or an old callback belongs to an invalid generation
- **THEN** automatic content capture SHALL be disabled without altering text input

#### Scenario: Clear fails on disk
- **WHEN** an actual storage failure prevents completion
- **THEN** capture SHALL remain revoked, failure SHALL be visible, unrelated data SHALL be retained, and retry SHALL be possible

### Requirement: User review and voluntary export
An independent settings page SHALL support consent, stop, manual pair confirmation, separate deterministic rankings, category change, deletion, clear-and-disable, fixed TSV preview and voluntary SaveFile export. Manual form fields SHALL exclude ambient capture. The exact immutable preview bytes SHALL be saved or an explicit failure shown.

#### Scenario: Export after new input
- **WHEN** new observations arrive after preview
- **THEN** saving SHALL preserve exactly the reviewed bytes rather than include the later observations

#### Scenario: Analysis alone is active
- **WHEN** Doctor is disabled and analysis is enabled
- **THEN** the single per-user host SHALL persist analysis correctly, without enabling Doctor or a second daemon
