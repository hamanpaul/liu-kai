#!/usr/bin/env bash
# Run against the already installed debug app/test/testhost on one explicitly selected device.
set -euo pipefail
serial=${1:?usage: performance-device-regressions.sh SERIAL COVERAGE_DIR}
out=${2:?usage: performance-device-regressions.sh SERIAL COVERAGE_DIR}
adb_exe=${ADB_EXE:-adb}
package=com.hamanpaul.liukai
runner=com.hamanpaul.liukai.test/com.hamanpaul.liukai.ime.TouchDiagnosticsFrameworkTest
completed=0
mkdir -p "$out"

run_probe() {
  local mode=$1 marker=$2 result code native
  case "$mode" in
    performance-writer|performance-writer-pending|performance-writer-recovery|performance-chain|performance-chain-delay|performance-matrix|performance-export-input|performance-view-lifecycle)
      # Component barriers need one producer. Chain probes import their fixture before
      # enabling a fresh Service, rather than racing a binding retained from the prior probe.
      "$adb_exe" -s "$serial" shell ime disable "$package/.ime.LiuKaiImeService" </dev/null >/dev/null
      ;;
  esac
  "$adb_exe" -s "$serial" shell run-as "$package" rm -f files/coverage.ec </dev/null
  set +e
  result=$(timeout -k 5s 120s "$adb_exe" -s "$serial" shell am instrument -w -r -e mode "$mode" "$runner" </dev/null 2>&1 | tr -d '\r')
  code=$?
  set -e
  printf '%s\n' "$result" > "$out/$mode.txt"
  native=$(printf '%s\n' "$result" | sed -n 's/^INSTRUMENTATION_CODE: //p')
  if [ "$code" -ne 0 ] || [ "$native" != -1 ] || [[ "$result" != *"$marker"* ]]; then
    printf '%s\n' "$result" >&2
    printf 'Performance device regression failed: %s (exit=%s, native=%s)\n' "$mode" "$code" "$native" >&2
    return 1
  fi
  "$adb_exe" -s "$serial" exec-out run-as "$package" cat files/coverage.ec </dev/null > "$out/$mode.ec"
  [ -s "$out/$mode.ec" ] || { printf 'Missing coverage: %s\n' "$mode" >&2; return 1; }
  completed=$((completed + 1))
  printf 'PASS %s\n' "$mode"
}

while IFS='|' read -r mode marker; do
  run_probe "$mode" "$marker"
done <<'PROBES'
performance-unit|Performance device regressions verified:
performance-store|Input performance store verified:
performance-runtime|Performance runtime actual JSON/files/provider/control boundaries verified: 16 cases.
performance-writer|Input performance COMPONENT writer/real operation/files/immutable export/disable/clear/fault isolation verified;
performance-resource-writer|Performance actual Android CPU/PSS/GC writer and password/private/unknown/OFF boundaries verified;
performance-benchmark|Performance benchmark COMPONENT lease/consent/OFF-null/ON-real-link/mode/publish/privacy/control/fault boundaries verified: 10 cases;
performance-view|Input performance View callback isolation verified:
performance-view-delay|Performance actual View queue and candidate draw delay/slow-window controls verified;
performance-view-accessibility|Input performance View accessibility callback isolation verified: B-accessibility-click
performance-view-accessibility-same|Input performance View accessibility callback isolation verified: A-accessibility-click
performance-view-lifecycle|Performance actual View candidate draw lifecycle verified: 2 component cases.
performance-chain|Input performance real-chain/POINTER_UP/IC/draw/hardware/privacy verified.
performance-chain-delay|Real delayed IC read triggered bounded slow context.
performance-matrix|Input performance measured real soft/hardware candidate/homophone/zhuyin and ordinary-field focus/table matrix verified: 7 cases.
performance-export-input|Input performance real Service input during blocked export preserved pinned A bytes/hashes and new B snapshot.
performance-ui|Input performance settings entry and summary verified.
performance-ui-export|releaseInstance-requested background destruction=false.
performance-ui-destroy|releaseInstance-requested background destruction=true.
performance-ui-state|Performance saved-state policy: same-process rotation retained; foreign-process state rejected.
performance-ui-errors|Performance UI public launch errors/empty preview/corrupt-read clear recovery/dead-caller PREPARE verified: 7 cases; no real provider claim.
performance-ui-state-errors|Performance UI malformed/expired public saved-state rejection verified: 17 compatibility cases; no real TTL-wait or process-death claim.
performance-ui-return-foreign|Performance UI lifecycle edge verified: foreign; real picker/rotation with explicit saved-state compatibility fixtures, not real TTL wait/process death.
performance-ui-return-expired|Performance UI lifecycle edge verified: expired; real picker/rotation with explicit saved-state compatibility fixtures, not real TTL wait/process death.
performance-ui-save-rotation|Performance UI lifecycle edge verified: save-rotation; real picker/rotation with explicit saved-state compatibility fixtures, not real TTL wait/process death.
PROBES

# A real failed clear survives the instrumented app process ending. Force-stop only this test
# app before the second phase; do not restart the emulator, host or any other application.
run_probe performance-writer-pending 'Input performance COMPONENT pending-clear restart phase 1 persisted; both producers blocked.'
"$adb_exe" -s "$serial" shell am force-stop "$package"
run_probe performance-writer-recovery 'Input performance COMPONENT pending-clear restart phase 2 blocked enable/input then cleared both stores and resumed.'
[ "$completed" -eq 26 ] || { printf 'Expected 26 probes, ran %s\n' "$completed" >&2; exit 1; }
