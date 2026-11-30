# Android 快打漏字 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 修復 issue 22 的 Android 快速重疊觸控漏字，保留原 click、長按與取消語意。

**Architecture:** debug 與 release 使用同一個最小 `KeyFrame`。保留 Android framework 的 onTouchEvent／performClick／long-click，只隔離上一筆 release 的延後視覺 reset；真正取消須先讓目前觸控失效，並傳到既有自訂 listener。

**Tech Stack:** Kotlin、Android API 30–35、instrumentation、TestPilot core v0.3.9、Gradle/JDK 17。

**Spec:** [android-fast-input design](../../../openspec/changes/archive/2026-11-29-android-fast-input/design.md) 與其 `specs/android-key-touch/spec.md`。使用者已授權自主規劃與 TDD；整體順序見 [Android 開放議題計畫](2026-11-29-android-open-issues.md)。

## Global Constraints

- 單一 E 槽 AVD `LiuKaiDoctor35`／`emulator-5592`；無第二台模擬器或 Windows 沙盒。
- 不改命中區、UP 順序、字表、輸入引擎或網路權限，不用反射／私有 callback 名稱作產品判斷。
- IME 可為 NOT_FOCUSABLE，不能以 `hasWindowFocus()` 作有效觸控前提。
- 先觀察真正 RED 才改產品碼；所有原始證據留本機，合成與真實字表結果分開。

## Review Focus

- 取消後的 UP 不可輸出；下一次合法 DOWN／UP 要恢復。
- 空白與退格自訂 listener 要收到取消，不得延後出空白或持續刪除。
- Window 隱藏與 View 隱藏都要失效觸控，NOT_FOCUSABLE 不代表失效。
- 長按 true／false 保持框架語意，無障礙 click 不依賴先有 touch。
- MOVE 滑出再移入不可補 click；同鍵三筆與不同鍵交錯不可吞／重複動作。

### Task 1: 框架 RED

**Files:** `app/src/androidTest/kotlin/com/hamanpaul/liukai/ime/KeyTouchLifecycleDeviceProbe.kt`；修改 `TouchDiagnosticsFrameworkTest.kt`。
**Interfaces:** 消費產品 `TouchDiagnostics.keyFrame(Context, String): FrameLayout`；產出 `run(Instrumentation): String`，失敗由 instrumentation thread 回報。

- [x] 寫 DOWN→UP→DOWN 回歸，等真 PerformClick／UnsetPressedState 執行後斷言第二筆仍 pressed，UP 後恰兩 click。
- [x] 在產品碼未改時執行 `am instrument -w -r -e mode touch-lifecycle ...TouchDiagnosticsFrameworkTest`，取得 `previous gesture's queued reset cleared the second active press` 語意 RED。
- [x] 補上述 Review Focus 對應的真實 widget／ImeView listener 測試。

### Task 2: 共用 widget GREEN

**Files:** 新增 `app/src/main/kotlin/com/hamanpaul/liukai/ime/KeyFrame.kt`；修改 debug／release `TouchDiagnostics.kt`。
**Interfaces:** `internal open class KeyFrame(Context) : FrameLayout`；維持原工廠回傳型別。

- [x] 僅在有效觸控、dispatch 外隔離 delayed pressed reset。明確取消傳真 CANCEL 並禁止 stale UP；不取消上一筆已排隊的合法 click。
- [x] 建置 debug／instrumentation／release，最初 36 項回歸通過；補 orphan-UP 契約與 guard 簡化後 37 項再次 code -1，新 KeyFrame 行／分支 100%。
- [x] 獨立審查與複審；trace 契約及退格重入均實測 RED→GREEN，沒有未解的重要問題。

### Task 3: 完整驗收及本機提交

**Files:** `docs/input-touch-diagnosis.md`、本計畫、OpenSpec tasks、`changelog.d/22-android-fast-input.md`；必要的既有 TestPilot case 保留精確預期。
**Interfaces:** 使用既有 `scripts/emulator-e2e.sh`；不以測試程式退出 0 代替 report summary PASS。

- [x] 在原 APK 與候選 APK 使用同一 AVD，兩個快打控制基線 0/2、候選連續三輪 6/6，兩種節奏逐字比對。
- [ ] 跑完整 core／cli／plugin、app E2E 及行／分支 100% gate；記錄實際失敗，不放寬斷言。
  - core／cli／app unit、189 plugin 及 118／118 輸入案例已過；整體 app 覆蓋仍失敗，既有 Doctor 缺口見 issue31，不標此項完成。
- [ ] 完成整體獨立／對抗審查，更新文件，archive OpenSpec，再跑 pinned canonical preflight。
- [ ] Conventional Commit 本機提交；本次不自動發布或把其他跨平台 issue 關閉。
