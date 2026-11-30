# android-key-touch Specification

## Purpose
Preserve valid rapid Android IME key gestures while respecting cancellation, lifecycle changes and accessibility click behavior.
## Requirements
### Requirement: Preserve each valid rapid key gesture
The keyboard SHALL preserve each valid key click when a previous gesture's delayed visual reset executes during a later gesture, including in a non-focusable input-method window.

#### Scenario: Previous release reset overlaps the next press
- **WHEN** a key receives DOWN, UP, then DOWN before the previous reset callback runs
- **THEN** the second valid press remains eligible and its UP produces exactly one additional click

### Requirement: Respect cancellation and accessibility
The keyboard SHALL retain framework click and long-click behavior and SHALL cancel active gestures on explicit cancellation, disable, focus loss, hidden state, detach, or pending-input cancellation.

#### Scenario: Pointer moves outside the key
- **WHEN** an active pointer moves outside the existing touch-slop bounds and releases
- **THEN** no click is produced for that gesture

#### Scenario: Lifecycle invalidates a gesture
- **WHEN** an active gesture is cancelled, disabled, loses focus, becomes hidden, detaches, or has pending input cancelled
- **THEN** delayed visual callbacks cannot restore its click eligibility

#### Scenario: Accessible click and long press
- **WHEN** accessibility invokes performClick or a valid gesture reaches long press
- **THEN** the existing action occurs exactly once without a duplicate release click

### Requirement: Keep exact fast Chinese input
The existing synthetic and real Chinese fast-order controls SHALL produce their full expected strings at both 40 and 80 milliseconds, while retaining English, normal Chinese, and gesture controls.

#### Scenario: Replayed overlapping Chinese composition
- **WHEN** either fast-order control is replayed at its existing cadence
- **THEN** every expected character appears in order without omitted keys or extra spaces
