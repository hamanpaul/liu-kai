# windows-host-activation Specification

## Purpose
Define first and returning Windows text-host activation reliability, verified through actual keyboard routing, focused editor/profile identity and complete output across WinForms, WPF and RichEdit.
## Requirements
### Requirement: Reliable initial and returning text-host activation
The Windows TIP SHALL accept and commit Chinese in a normal enabled WinForms TextBox on first and later activations, with WPF TextBox and RichEdit controls retained. Activation testing SHALL confirm actual focused editor, profile/language, registered candidate DLL identity and real keyboard route rather than infer readiness from an API success code alone.

#### Scenario: A new ordinary TextBox is activated
- **WHEN** its editor is focused and the intended Chinese TIP is active
- **THEN** ci plus Space SHALL produce 中, a plus Space SHALL produce 對, and oek plus Space SHALL produce 嘸 on the first attempt

#### Scenario: Activation succeeds without input route
- **WHEN** the necessary key sink or edit path is unavailable
- **THEN** the system SHALL preserve coherent activation/error state and SHALL NOT silently claim the tested routing requirement has passed

#### Scenario: The user returns after switching focus or TIP
- **WHEN** the user returns to the same ordinary editor and reselects the TIP
- **THEN** Chinese and Shift English/Chinese switching SHALL remain functional without reopening the host

#### Scenario: A control is disabled or password-sensitive
- **WHEN** the control rejects IME input or forbids content collection
- **THEN** the repair SHALL preserve host restrictions and analysis privacy rather than bypass them to pass the positive case
