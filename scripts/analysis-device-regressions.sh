#!/usr/bin/env bash
# Run against installed debug app/androidTest/testhost APKs on a dedicated emulator.
set -euo pipefail
usage='usage: analysis-device-regressions.sh SERIAL COVERAGE_DIR'
[ "$#" -eq 2 ] && [ -n "$2" ] || { printf '%s\n' "$usage" >&2; exit 2; }
serial=$1
out=$2
adb_exe=${ADB_EXE:-adb}
package=com.hamanpaul.liukai
ime=$package/.ime.LiuKaiImeService
runner=$package.test/com.hamanpaul.liukai.ime.TouchDiagnosticsFrameworkTest
fixture_marker=/data/local/tmp/liu-kai-analysis-service-fixture
fixture_token=liu-kai-analysis-service-v1
device_lock=/data/local/tmp/liu-kai-analysis-device-regressions.lock

fail() { printf 'Analysis device regressions: %s\n' "$*" >&2; exit 1; }
device() {
  local limit=$1
  shift
  timeout -k 5s "$limit" "$adb_exe" -s "$serial" "$@" </dev/null
}
remote() { device 25s shell -T "$@" | tr -d '\r'; }

[[ "$serial" =~ ^emulator-[0-9]+$ ]] || fail 'select a dedicated emulator serial explicitly'
[ "$(remote getprop ro.kernel.qemu)" = 1 ] || fail 'selected device is not an emulator'
[ "$(remote id -u)" = 2000 ] || fail 'adb must use the unprivileged Android shell'
[ "$(remote am get-current-user)" = 0 ] || fail 'the dedicated emulator must use Android user 0'
uid=$(remote run-as "$package" id -u)
[[ "$uid" =~ ^[0-9]{5,}$ ]] && [ "$uid" -ge 10000 ] || fail 'install the debuggable app under a normal application UID'
remote pm list instrumentation "$package" | grep -Fx "instrumentation:$runner (target=$package)" >/dev/null ||
  fail 'install the matching Android instrumentation APK'
remote pm path "$package.testhost" | grep '^package:' >/dev/null || fail 'install the Android testhost APK'

fixture_id=$(python3 -c 'import uuid; print(uuid.uuid4().hex)')
mkdir -p "$out/analysis-device-logs"
logs=$(mktemp -d "$out/analysis-device-logs/run-XXXXXXXX")
printf 'Analysis fixture %s on %s\n' "$fixture_id" "$serial" | tee "$logs/run.txt"

instrument() {
  local mode=$1 limit=$2 marker=$3 extra=${4:-} code=0 native stream
  device "$limit" shell -T am instrument -w -r -e mode "$mode" -e analysisFixtureId "$fixture_id" "$runner" \
    2>&1 | tr -d '\r' > "$logs/$mode.txt" || code=$?
  native=$(sed -n 's/^INSTRUMENTATION_CODE: //p' "$logs/$mode.txt")
  stream=$(sed -n 's/^INSTRUMENTATION_RESULT: stream=//p' "$logs/$mode.txt")
  if [ "$code" -eq 0 ] && [ "$native" = -1 ]; then
    if [[ "$stream" == "$marker"* && "$stream" == *"$extra"* ]]; then return 0; fi
    if [ "$mode" = analysis-fixture-restore ] && [ "$prepared" -eq 0 ] &&
       [ "$stream" = 'Analysis fixture already absent.' ]; then return 0; fi
  fi
  cat "$logs/$mode.txt" >&2
  printf 'Analysis probe failed: %s (exit=%s, native=%s), log %s\n' "$mode" "$code" "$native" "$logs/$mode.txt" >&2
  return 1
}

fresh_app() {
  remote ime disable "$ime" >/dev/null && remote am force-stop "$package" >/dev/null
}

prepared=0
restore_required=0
owns_marker=0
owns_lock=0
ime_touched=0
keyboard_touched=0
completed=0

restore_input_settings() {
  if [ "$keyboard_touched" -eq 1 ]; then
    if [ "$original_keyboard" = null ]; then
      remote settings delete secure show_ime_with_hard_keyboard >/dev/null || return 1
    else
      remote settings put secure show_ime_with_hard_keyboard "$original_keyboard" || return 1
    fi
    [ "$(remote settings get secure show_ime_with_hard_keyboard)" = "$original_keyboard" ] || return 1
  fi
  [ "$ime_touched" -eq 1 ] || return 0
  if [ "$original_ime_enabled" -eq 1 ]; then remote ime enable "$ime" >/dev/null || return 1; fi
  remote "ime set '$original_ime'" >/dev/null &&
    [ "$(remote settings get secure default_input_method)" = "$original_ime" ]
}

cleanup() {
  local code=$?
  trap - EXIT
  trap '' INT TERM
  if [ "$restore_required" -eq 1 ]; then
    if ! fresh_app || ! instrument analysis-fixture-restore 60s 'Analysis fixture restored.'; then
      printf 'Analysis fixture restore failed. Device lock and fixture marker retained. Transaction %s. Logs %s\n' \
        "$fixture_id" "$logs" >&2
      exit 1
    fi
  fi
  restore_input_settings || fail "could not restore input settings; device lock and fixture marker retained; logs $logs"
  if [ "$owns_marker" -eq 1 ]; then
    remote "[ ! -L '$fixture_marker' ] && [ -f '$fixture_marker' ] &&
      [ \"\$(stat -c %u '$fixture_marker')\" = 2000 ] &&
      [ \"\$(cat '$fixture_marker')\" = '$fixture_token' ] && rm '$fixture_marker'" ||
      fail "could not release owned fixture marker; device lock retained; logs $logs"
  fi
  if [ "$owns_lock" -eq 1 ]; then remote rmdir "$device_lock" || fail "could not release device lock; logs $logs"; fi
  if [ "$code" -eq 0 ]; then printf 'Passed %s analysis device probes. Logs %s\n' "$completed" "$logs"; fi
  exit "$code"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

remote mkdir "$device_lock" || fail "existing or inaccessible device lock $device_lock"
owns_lock=1
original_ime=$(remote settings get secure default_input_method)
[[ "$original_ime" =~ ^[A-Za-z0-9_.$]+/[A-Za-z0-9_.$]+$ ]] || fail 'need a selected IME that can be restored'
original_enabled=$(remote settings get secure enabled_input_methods)
original_ime_enabled=0
IFS=: read -r -a enabled_imes <<< "$original_enabled"
for enabled_ime in "${enabled_imes[@]}"; do
  if [ "${enabled_ime%%;*}" = "$ime" ]; then original_ime_enabled=1; fi
done
original_keyboard=$(remote settings get secure show_ime_with_hard_keyboard)
case "$original_keyboard" in 0|1|null) ;; *) fail 'unexpected show_ime_with_hard_keyboard setting' ;; esac
marker_state=$(remote "if [ -L '$fixture_marker' ]; then exit 1
  elif [ -e '$fixture_marker' ]; then
    [ -f '$fixture_marker' ] && [ \"\$(stat -c %u '$fixture_marker')\" = 2000 ] &&
    [ \"\$(cat '$fixture_marker')\" = '$fixture_token' ] && printf 'present\n'
  else
    (set -C; printf '%s\n' '$fixture_token' > '$fixture_marker') && printf 'created\n'
  fi") || fail 'existing fixture marker is unknown or could not be created'
case "$marker_state" in
  created) owns_marker=1 ;;
  present) ;;
  *) fail 'unexpected fixture marker status' ;;
esac

ime_touched=1
fresh_app
keyboard_touched=1
remote settings put secure show_ime_with_hard_keyboard 1
restore_required=1
instrument analysis-fixture-prepare 60s 'Analysis synthetic table prepared.'
prepared=1

run_probe() {
  local mode=$1 limit=$2 marker=$3 extra=$4 coverage="$out/$1.ec"
  fresh_app
  remote run-as "$package" rm -f files/coverage.ec
  instrument "$mode" "$limit" "$marker" "$extra"
  if ! device 25s exec-out run-as "$package" cat files/coverage.ec > "$coverage" || [ ! -s "$coverage" ]; then
    rm -f -- "$coverage"
    fail "missing fresh coverage for $mode; logs $logs"
  fi
  completed=$((completed + 1))
  printf 'PASS %s\n' "$mode"
}

mapfile -t probes <<'PROBES'
analysis-unit|120s|Analysis ART verified: tests=123 ignored=0 successful=true
analysis-doctor-cold-controller|120s|Doctor cold Controller and active-pin Clear verified: pre-core rejected, initialized OFF lease valid, exact-H report pin cleared, stale draft destination untouched, real consent unchanged, owned cache removed.
analysis-service|180s|Analysis Service hardware verified: cases=5 observations=2 pairs=0 dropped=0.|Analysis Service soft and scope verified: cases=3 total_observations=3 rows=2 cleared=true.
analysis-doctor-exclusion|240s|Analysis Doctor exclusion verified: actual_zip=true entries=3 doctor_positive=true analysis_pairs=1 analysis_content_absent=true snapshot_unchanged=true cleanup_analysis_off=true cleanup_doctor_restored=true original_doctor_enabled=
analysis-ui-controls|120s|Analysis UI controls verified: settings_entry=true consent_cancelled=true saved_on=true saved_off=true.
analysis-ui-data|180s|Analysis UI data verified: exact_pair=true count=2 private_fields=2 positive_observation=1 ranked_delete=true off_edit_preserved_times=true off_delete=true clear_reset_consent=true.|Analysis UI invalid pair verified: blank_pair_rejected=true prior_bytes_unchanged=true valid_pair_retry=true. Analysis UI escaping verified: visible_quote_backslash=true persisted_original=true invisible_characters=2.
analysis-ui-export|180s|Analysis UI export verified: complete_preview=true dialog_cancel=true frozen_provider_bytes=true later_data_preserved=true off_preview_and_picker=true picker_cancel=true.
analysis-ui-export-errors|180s|Analysis UI export errors verified: result_fixtures=3 launch_fixture=1 resolver_failure=1 unchanged=true retry=true.|Analysis UI export boundaries verified: missing_stream=true repeated_pick_once=true foreign_result_ignored=true replaced_dialog_dismissed=true.
analysis-ui-export-rotation|180s|Analysis UI rotation verified: configuration_changed=true manual_once=true drafts_empty=true review_invalidated=true destroyed_picker_caller=true late_result_rejected=true provider_bytes=0.
analysis-ui-fault-recovery|180s|Analysis UI fault recovery verified: real_eacces=true saved_on_ram_off=true readonly_not_recovered=true retry_saved_off=true.
analysis-ui-load-recovery|120s|Analysis UI cold recovery verified: stored_on_fixture=true initial_load_fault=true read_did_not_recover=true stop_saved_off=true.|Stored-format typed-unavailable row verified: reason=TOO_LONG count=1 clear_reset_consent=true. Analysis UI waiting pages verified: unsaved_shown=true polling_ended=true finishing_skipped=true destroyed_skipped=true collected=true. Analysis UI generation limit verified: cleared=true limit_reported=true.
analysis-ui-hints|180s|Analysis hints verified: unit_tests=7 pairs=6 observations=7 last_line=true not_stored=true unchanged_not_rewritten=true damaged_table_silent=true recreated=true classified_hidden=true.
analysis-store-leave-incomplete|120s|Analysis ART stage=left_incomplete permission=EACCES store=IO baseline=ON7 pending=PENDING tmp=seeded mode=0600
analysis-store-recover-incomplete|120s|Analysis ART stage=recovered baseline=EMPTY_OFF8 tmp=absent pending=absent foreign=unchanged
PROBES

for probe in "${probes[@]}"; do rm -f -- "$out/${probe%%|*}.ec"; done
# The two cache phases are consecutive, with a force-stop of only the app in fresh_app.
for probe in "${probes[@]}"; do
  IFS='|' read -r mode limit marker extra <<< "$probe"
  run_probe "$mode" "$limit" "$marker" "$extra"
done
[ "$completed" -eq 14 ] || fail "expected 14 probes, ran $completed"
