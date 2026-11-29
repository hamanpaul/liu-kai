# Android 效能診斷 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 完成 issue13 的 Android 真輸入鏈量測、日常慢事件及可重播效能報告。
**Architecture:** 固定匿名格式、有界記錄器與原背景 writer，Doctor v1 保持相容；純分析器先行，真接線與裝置／release timing 隨後驗收。
**Tech Stack:** Kotlin/JDK17/API35、Python標準函式庫、既有 Doctor/TestPilot/SAF。
**Spec:** [Android 效能規格](../specs/2026-11-29-android-performance.md)。

## Global Constraints

唯一 E 槽 AVD，不同工作不可同時安裝或操作；Gradle 由 root 串行協調。#22 功能及新 KeyFrame 覆蓋已驗證，整體既有 Doctor 覆蓋 gate 仍由 issue31 追蹤，尚未提交／archive。已將其工作副本依檔案雜湊整合為本分支依賴，不冒稱已合併或完整驗收；本計畫的純元件可繼續 TDD，最終交付仍須解決完整 gate。無新增網路或內容收集，保留跨平台／實機缺口。

## Review Focus

空樣本、bool偽裝數字、Long溢位；多action／巢狀span的順序與缺段；OFF無偽造Doctor link；敏感或未知欄位切換；飽和／clear／SAF阻塞時的不阻塞與可見遺失。

### Task 1: 離線分析器

**Files:** 新增 `scripts/analyze-input-performance.py`、`scripts/tests/test_input_performance_analysis.py`、一個合成 fixture及 changelog13。
**Interfaces:** `analyze(document: dict) -> dict`；CLI接受JSON路徑，stdout輸出JSON摘要，錯誤stderr及非零退出。欄位／分位數依 spec，標準函式庫即可。

- [x] 先寫 failing tests，取得缺實作與具體語意 RED，保留結果。
- [x] 最小實作 strict 讀取、每phase分位數與狀態／gap報告；不定義未需要的通用parser。
- [x] 邊界、隱私 allowlist、CLI成功／失敗、fixture測試 GREEN；25 項分析器、所有 scripts/tests 共 47 項通過。獨立審查發現 OFF stale-link P2，已另做 RED→GREEN、重跑及複審通過。只代表 Task1，真鏈路尚未完成。

### Task 2: 實際匿名記錄與接線

**Files:** `app/.../performance/InputPerformanceRecorder.kt`、`InputPerformanceStore.kt`；修改 `DoctorInputProducer.kt`、`AndroidDoctorController.kt`、`ImeView.kt`、`LiuKaiImeService.kt`、`LiuEngine.kt`、`TableStore.kt`。
**Interfaces:** 固定 stage/token／generation API只接受enum與數值；真Doctor group snapshot；native clock由app注入core的nullable timing sink，預設不計時。

- [x] 真多指／posted callback與新欄位scope先RED，明確標示公開可量測queue邊界；長按與兩種無障礙交錯另有 RED→GREEN、獨立複審。
- [x] 分開engine、lookup/candidate、UI update/draw、IC read/write/commit return；不新增查詢、不記內容。實際 ZIP 驗證 POINTER_UP／UP／space 與 draw 邊界，獨立審查通過。
- [x] 有界history、單一慢窗口、batch drain、資源／drop、stop/clear與格式測試RED→GREEN。67 項 ART、24 項 Store、真延遲／長匯出阻塞、writer 故障與真程序重啟通過並複審；批次 48 項 JVM 及真 writer barrier 各有 RED→GREEN，17 組 canonical 探針通過。Release 數值／完整輸入覆蓋驗收仍在 Task3。
- [x] 真Service/IC/draw接線與隱私／生命週期裝置驗證；不把 component fixture 當成真 Service 證據。

### Task 3: 設定、匯出與實測

**Files:** `DoctorSettingsSection.kt`、既有SAF樣式、`InputPerformanceDeviceProbe.kt`、具名runner／workload／報告及 docs。

- [x] 預覽／獨立匯出、同意說明、狀態與失敗可見；原DoctorZIP仍通過既有驗證。實際 SAF 取消／保存／讀取故障重試、背景 Activity 銷毀與恢復，以及說明文字修正均經獨立複審。
- [x] 同一AVD量測矩陣、release候選cold OFF/ON三對、warm一對、完全停用、同時真輸入匯出、日常slow上下文；分析器由實際資料重算。另驗真正 measuring 後 DEADLINE 還原及正常完整健康輪；七項 Service 查字／焦點／載表案例通過，query-specific cursor 修正已獨立複審。最終全部輸入／覆蓋仍在下一項驗收。
- [x] 先保存基準、改善優先序與gate，再最小修改實證瓶頸；不因高負載／缺資料而捏造通過。已先固定[共用中文 hot path 的三對基準與 gate](../../input-performance-baseline.md)，其短保留窗／樣本遺失支持只調整既有批次。修正測試啟動狀態後通過原門檻，先前失敗完整保留；資源缺值維持 N/A，未取前基準者不宣稱改善比例。
- [ ] #22回歸、完整本機／模擬器／coverage、獨立與對抗review、canonical preflight、本機commit；不關閉跨平台總單。
