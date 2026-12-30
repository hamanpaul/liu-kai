#!/usr/bin/env bash
# liu-kai 端對端測試（Windows 或 Linux Android 模擬器）：以 TestPilot plugin 執行 YAML 案例，
# 匯出 app 覆蓋率並驗證 100% 門檻。
#
# 用法：
#   scripts/emulator-e2e.sh                  建置、安裝、執行全部案例、匯出覆蓋率並驗證
#   scripts/emulator-e2e.sh --case <id>...   只跑指定案例（仍匯出覆蓋率，但不驗證門檻）
#   scripts/emulator-e2e.sh --no-build       略過 Gradle 建置
#
# 環境變數：
#   WIN_SDK   Windows 端 Android SDK（預設 %USERPROFILE%\AppData\Local\Android\Sdk）
#   LINUX_SDK 指定 Linux SDK 時使用原生 adb/emulator，需已安裝 API 35 google_apis x86_64 映像
#   AVD_NAME  專用 AVD（預設 LiuKai35；不存在時以 API 35 x86_64 映像建立，含實體鍵盤）
#   EMU_PORT  模擬器 console port（預設 5580，serial 為 emulator-<port>）
#   LIU_KAI_DATA  真實字表目錄（預設 ~/prj_pri/liu-kai-data，real-* 案例使用）
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD=1
CASES=()
while [ $# -gt 0 ]; do
  case "$1" in
    --no-build) BUILD=0; shift ;;
    --case) CASES+=(--case "${2:?--case 需要 id}"); shift 2 ;;
    -h|--help) sed -n '2,15p' "$0"; exit 0 ;;
    *) echo "未知參數：$1" >&2; exit 2 ;;
  esac
done

AVD_NAME=${AVD_NAME:-LiuKai35}
EMU_PORT=${EMU_PORT:-5580}
SERIAL=emulator-$EMU_PORT
if [ -n "${LINUX_SDK:-}" ]; then
  ADB_EXE="$LINUX_SDK/platform-tools/adb"
  EMU_EXE="$LINUX_SDK/emulator/emulator"
  AVD_DIR="${ANDROID_AVD_HOME:-$HOME/.android/avd}"
  PATH_MAPPER=identity
else
  WIN_HOME=${WIN_HOME:-$(wslpath "$(cmd.exe /c 'echo %USERPROFILE%' 2>/dev/null | tr -d '\r')")}
  WIN_SDK=${WIN_SDK:-$WIN_HOME/AppData/Local/Android/Sdk}
  ADB_EXE="$WIN_SDK/platform-tools/adb.exe"
  EMU_EXE="$WIN_SDK/emulator/emulator.exe"
  AVD_DIR="${ANDROID_AVD_HOME:-$WIN_HOME/.android/avd}"
  PATH_MAPPER=wslpath
fi
VENV="$ROOT/testpilot/.venv"
COVERAGE_DIR="$ROOT/app/build/outputs/e2e-coverage"

adb() { "$ADB_EXE" -s "$SERIAL" "$@" | tr -d '\r'; }
log() { printf '[e2e] %s\n' "$*"; }
gradle() { (cd "$ROOT" && ./gradlew --no-daemon -q "$@"); }

create_avd() {
  [ -f "$AVD_DIR/$AVD_NAME.ini" ] && return
  log "建立 AVD $AVD_NAME"
  if [ -n "${LINUX_SDK:-}" ]; then
    printf 'no\n' | "$LINUX_SDK/cmdline-tools/latest/bin/avdmanager" create avd \
      -n "$AVD_NAME" -k 'system-images;android-35;google_apis;x86_64' --device pixel_6
    python3 - "$AVD_DIR/$AVD_NAME.avd/config.ini" <<'PY'
import pathlib
import sys

path = pathlib.Path(sys.argv[1])
settings = {"hw.keyboard": "yes", "hw.lcd.width": "1080", "hw.lcd.height": "2400", "hw.lcd.density": "420"}
lines = [line for line in path.read_text().splitlines() if line.split("=", 1)[0].strip() not in settings]
path.write_text("\n".join(lines + [f"{key}={value}" for key, value in settings.items()]) + "\n")
PY
    return
  fi
  mkdir -p "$AVD_DIR/$AVD_NAME.avd"
  printf 'avd.ini.encoding=UTF-8\r\npath=%s\r\npath.rel=avd\\%s.avd\r\ntarget=android-35\r\n' \
    "$(wslpath -w "$AVD_DIR/$AVD_NAME.avd")" "$AVD_NAME" > "$AVD_DIR/$AVD_NAME.ini"
  cat > "$AVD_DIR/$AVD_NAME.avd/config.ini" <<EOF
avd.ini.encoding=UTF-8
AvdId=$AVD_NAME
avd.ini.displayname=$AVD_NAME
abi.type=x86_64
hw.cpu.arch=x86_64
hw.cpu.ncore=4
image.sysdir.1=system-images\\android-35\\google_apis_playstore\\x86_64\\
tag.id=google_apis_playstore
tag.display=Google Play
PlayStore.enabled=true
hw.keyboard=yes
hw.keyboard.charmap=qwerty2
hw.lcd.density=420
hw.lcd.height=2400
hw.lcd.width=1080
hw.ramSize=4096M
disk.dataPartition.size=6144M
hw.gpu.enabled=yes
hw.gpu.mode=auto
hw.device.name=pixel_6
hw.device.manufacturer=Google
hw.sdCard=yes
sdcard.size=512 MB
showDeviceFrame=no
EOF
}

boot_emulator() {
  if ! "$ADB_EXE" devices | tr -d '\r' | grep -q "^$SERIAL[[:space:]]*device"; then
    # -no-snapshot：一律冷開機、不存快照，資料分割區（含 Play 登入與已安裝的 App）照常保留；
    # -memory 4096：登入 Google 後 Play 服務常駐，2 GB 會大量 swap，轉場變慢、點擊被丟掉
    log "啟動模擬器 $AVD_NAME（$SERIAL）"
    mkdir -p "$ROOT/e2e-out"
    local extra=()
    [ -n "${LINUX_SDK:-}" ] && extra=(-no-window -gpu swiftshader)
    "$EMU_EXE" -avd "$AVD_NAME" -port "$EMU_PORT" -memory 4096 -no-snapshot -no-audio -no-boot-anim "${extra[@]}" >"$ROOT/e2e-out/emulator.log" 2>&1 &
    "$ADB_EXE" -s "$SERIAL" wait-for-device
  fi
  local waited=0
  until [ "$(adb shell getprop sys.boot_completed 2>/dev/null)" = "1" ]; do
    sleep 5
    waited=$((waited + 5))
    [ $waited -ge 600 ] && { log "等待開機逾時"; exit 1; }
  done
  adb shell input keyevent KEYCODE_WAKEUP >/dev/null || true
  adb shell wm dismiss-keyguard >/dev/null 2>&1 || true
  # 關閉系統動畫（UI 測試慣例）：模擬器的繪圖路徑在大量轉場動畫下曾卡住 WindowManager 68 秒，
  # 被 watchdog 重啟 system_server；關閉後轉場也不再造成點擊落空
  for scale in window_animation_scale transition_animation_scale animator_duration_scale; do
    adb shell settings put global "$scale" 0
  done
  log "模擬器 $SERIAL 已開機"
}

write_testbed() {
  cat > "$ROOT/testpilot/testbed.yaml" <<EOF
adb_binary: $ADB_EXE
path_mapper: $PATH_MAPPER
serial: $SERIAL
repo_root: $ROOT
reports_dir: $ROOT/testpilot/reports
real_table_dir: ${LIU_KAI_DATA:-$HOME/prj_pri/liu-kai-data}
screen_width: 1080
settle_ms: 400
EOF
}

install_apk() {
  local install_path=$1
  if [ -z "${LINUX_SDK:-}" ]; then
    local stage="${LIUKAI_E2E_STAGE:-$WIN_HOME/AppData/Local/Temp/liu-kai-e2e}"
    mkdir -p "$stage"
    cp "$1" "$stage/"
    install_path=$(wslpath -w "$stage/$(basename "$1")")
  fi
  adb install -r -t "$install_path"
}

select_test_ime() {
  # 重新安裝會讓系統改回其他輸入法，重新啟用並切換
  adb shell ime enable com.hamanpaul.liukai/.ime.LiuKaiImeService >/dev/null
  adb shell ime set com.hamanpaul.liukai/.ime.LiuKaiImeService >/dev/null
}

if [ $BUILD -eq 1 ]; then
  log "Gradle 建置（debug 版含 JaCoCo instrumentation）"
  GRADLE_TASKS=(:app:assembleDebug :testhost:assembleDebug)
  [ ${#CASES[@]} -ne 0 ] || GRADLE_TASKS+=(:app:assembleDebugAndroidTest)
  gradle "${GRADLE_TASKS[@]}"
fi
INSTRUMENTATION_APK="$ROOT/app/build/outputs/apk/androidTest/debug/app-debug-androidTest.apk"
if [ ${#CASES[@]} -eq 0 ] && [ ! -f "$INSTRUMENTATION_APK" ]; then
  log "完整案例需要 Android framework instrumentation APK；請重新執行並建置"
  exit 2
fi
if [ ! -x "$VENV/bin/testpilot" ]; then
  log "建立 TestPilot 環境 $VENV"
  uv venv -q "$VENV" --python 3.12
fi
if ! "$VENV/bin/python" -c 'from importlib.metadata import version; assert version("testpilot-core")=="1.0.0" and version("liu-kai-testpilot")=="1.0.0"' 2>/dev/null; then
  VIRTUAL_ENV="$VENV" uv pip install -q "testpilot-core @ https://github.com/hamanpaul/testpilot-core/releases/download/v1.0.0/testpilot_core-1.0.0-py3-none-any.whl" -e "$ROOT/testpilot[test]"
fi
create_avd
boot_emulator
write_testbed
for apk in app/build/outputs/apk/debug/app-debug.apk testhost/build/outputs/apk/debug/testhost-debug.apk; do
  install_apk "$ROOT/$apk"
  log "已安裝 $(basename "$apk")"
done
# 系統選檔程式每開一次畫面都會多留幾個廣播接收器，累積到 1000 個就當掉；沿用中的模擬器先換新的程序。
adb shell am force-stop com.google.android.documentsui </dev/null

rm -rf "$COVERAGE_DIR"
if [ ${#CASES[@]} -eq 0 ]; then
  install_apk "$INSTRUMENTATION_APK"
  # 先驗證輸入分析 fixture，再執行可能透過 IME 改寫資料的 TestPilot 案例。
  ADB_EXE="$ADB_EXE" bash "$ROOT/scripts/analysis-device-regressions.sh" "$SERIAL" "$COVERAGE_DIR"
  if [ -n "${LIUKAI_A2_BASE:-}" ]; then
    mkdir -p "$ROOT/e2e-out"
    decoder_run=$(mktemp -d "$ROOT/e2e-out/decoder-XXXXXXXX")
    (cd "$ROOT" && ADB_EXE="$ADB_EXE" LIUKAI_EMULATOR="$SERIAL" "$VENV/bin/testpilot" \
        --root "$decoder_run" liu_kai_decoder --case decoder-android-storage)
    find "$decoder_run" -name decoder-a2.ec -size +0c -exec cp {} "$COVERAGE_DIR/decoder-a2.ec" \;
    test -s "$COVERAGE_DIR/decoder-a2.ec"
  fi
fi
select_test_ime

log "執行 TestPilot 案例"
mkdir -p "$ROOT/e2e-out" "$ROOT/build/testpilot"
touch "$ROOT/e2e-out/.run-start"
set +e
(cd "$ROOT" && LIU_KAI_TESTBED="$ROOT/testpilot/testbed.yaml" "$VENV/bin/testpilot" --root "$ROOT/build/testpilot" run liu_kai "${CASES[@]}")
status=$?
set -e
# 保留 TestPilot 1.0 結束碼，另核對這次的裝置證據報告。
latest=$(find "$ROOT/testpilot/reports" -mindepth 1 -maxdepth 1 -type d -newer "$ROOT/e2e-out/.run-start" 2>/dev/null | sort | tail -1)
if [ -z "$latest" ]; then
  log "本次執行沒有產生報告"
  status=1
elif [ "$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["summary"]["overall"])' "$latest/report.json")" != PASS ]; then
  status=1
fi

(cd "$ROOT" && LIU_KAI_TESTBED="$ROOT/testpilot/testbed.yaml" "$VENV/bin/liu-kai-coverage" --out "$COVERAGE_DIR/e2e.ec")
if [ ${#CASES[@]} -eq 0 ]; then
  log "執行 Android framework touch instrumentation"
  adb shell run-as com.hamanpaul.liukai rm -f files/coverage.ec
  set +e
  instrumentation_result=$(timeout -k 5s 180s "$ADB_EXE" -s "$SERIAL" shell am instrument -w -r \
    com.hamanpaul.liukai.test/com.hamanpaul.liukai.ime.TouchDiagnosticsFrameworkTest 2>&1 | tr -d '\r')
  instrumentation_status=$?
  set -e
  instrumentation_code=$(printf '%s\n' "$instrumentation_result" | sed -n 's/^INSTRUMENTATION_CODE: //p')
  printf '%s\n' "$instrumentation_result"
  if [ $instrumentation_status -ne 0 ] ||
    [ "$instrumentation_code" != "-1" ] ||
    [[ "$instrumentation_result" != *"Framework callback trace verified."* ]] ||
    [[ "$instrumentation_result" != *"Key touch lifecycle verified: 37 cases"* ]] ||
    [[ "$instrumentation_result" != *"Doctor device regressions verified:"* ]] ||
    [[ "$instrumentation_result" != *"Doctor actions device probe verified:"* ]]; then
    log "Android framework touch instrumentation 失敗（exit=$instrumentation_status；需 success code 與 callback marker）"
    exit 1
  fi
  mkdir -p "$COVERAGE_DIR"
  "$ADB_EXE" -s "$SERIAL" exec-out run-as com.hamanpaul.liukai cat files/coverage.ec \
    > "$COVERAGE_DIR/instrumentation.ec"
  [ -s "$COVERAGE_DIR/instrumentation.ec" ] || {
    log "instrumentation.ec 匯出失敗"
    exit 1
  }
  log "已匯出獨立 instrumentation.ec；e2e.ec 保留原主程序資料"
  # 本機回報與控制邊界使用真 Activity／DocumentsUI；每個模式另存 EC，避免被下次 instrumentation 覆蓋。
  doctor_probe_count=0
  while IFS='|' read -r mode marker; do
    log "執行 $mode"
    adb shell run-as com.hamanpaul.liukai rm -f files/coverage.ec </dev/null
    set +e
    probe_result=$(timeout -k 5s 180s "$ADB_EXE" -s "$SERIAL" shell am instrument -w -r -e mode "$mode" \
      com.hamanpaul.liukai.test/com.hamanpaul.liukai.ime.TouchDiagnosticsFrameworkTest </dev/null 2>&1 | tr -d '\r')
    probe_status=$?
    set -e
    printf '%s\n' "$probe_result"
    probe_code=$(printf '%s\n' "$probe_result" | sed -n 's/^INSTRUMENTATION_CODE: //p')
    if [ "$probe_status" -ne 0 ] || [ "$probe_code" != "-1" ] || [[ "$probe_result" != *"$marker"* ]]; then
      log "$mode 失敗，保留日誌並停止"
      exit 1
    fi
    "$ADB_EXE" -s "$SERIAL" exec-out run-as com.hamanpaul.liukai cat files/coverage.ec </dev/null > "$COVERAGE_DIR/$mode.ec"
    [ -s "$COVERAGE_DIR/$mode.ec" ] || { log "$mode EC 為空"; exit 1; }
    doctor_probe_count=$((doctor_probe_count + 1))
  done <<'DOCTOR_PROBES'
doctor-controller-boundaries|Doctor Controller real thread/queued consent/serial/recovery/provider boundaries verified:
doctor-export-retry|Doctor export retry verified:
doctor-local-report-manual|Doctor manual local report verified:
doctor-local-report|Doctor local report verified:
settings-boundaries|Settings boundaries verified:
DOCTOR_PROBES
  [ "$doctor_probe_count" -eq 5 ] || { log "Doctor 模式執行數不完整：$doctor_probe_count/5"; exit 1; }
  ADB_EXE="$ADB_EXE" bash "$ROOT/scripts/performance-device-regressions.sh" "$SERIAL" "$COVERAGE_DIR"
fi
gradle :app:jacocoE2eReport
python3 "$ROOT/scripts/coverage-gaps.py" "$ROOT/app/build/reports/jacoco/jacocoE2eReport/jacocoE2eReport.xml" || true
[ -n "$latest" ] && log "報告：$latest/report.md"

[ $status -eq 0 ] || { log "案例未全數通過"; exit $status; }
if [ ${#CASES[@]} -eq 0 ]; then
  gradle :app:jacocoE2eCoverageVerification
  log "app 覆蓋率 100% 門檻通過"
fi
