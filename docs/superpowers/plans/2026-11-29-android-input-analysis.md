# Android 本機錯字分析 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task.

**Goal:** 交付[共用分析議題](https://github.com/hamanpaul/liu-kai/issues/12)的 Android 本機子項，區分確認文字對與引擎事實，保持一般輸入及 Doctor 隱私邊界。
**Architecture:** nullable observer、純聚合／TSV、獨立私有 store 與有界 worker、一頁設定與 SAF。具體契約只在 [OpenSpec design](../../../openspec/changes/archive/2026-11-29-android-input-analysis/design.md) 與[目前規格](../../../openspec/specs/android-input-analysis/spec.md)維護。
**Tech Stack:** 現有 Kotlin／JDK17／API35、原子檔案、SAF、JUnit／TestPilot；不加 DB、網路或通用事件框架。

## Constraints

worktree `feature/12-android-input-analysis` 目前基於 `713a466`，純模型先獨立驗證；現已依共同基線與 74 個逐檔 SHA 整合 issue22／13 功能驗證過的工作副本。同一Debug APK的完整功能corpus與release-type候選的三對同來源成本已分別驗證，來源尚未提交，app100 gate與驗收裁決、最終交付仍待完成。WSL／Gradle／ADB只有root串行操作，Android僅一台E槽AVD，保持使用者資源限制，不重開本機；最新紀錄見[驗證文件](../../input-analysis-validation.md)。

## Task 1 — 純模型與固定格式

**Files:** 新增 `core/.../analysis/AnalysisRecords.kt` 與 `AnalysisRecordsTest.kt`、合成 fixture。

- [x] 先以可編譯 scaffold 取得語意 RED：同 pair 兩次確認 count2，分類編輯不加 count，不同 observation key 不誤合併。六個真 assertion RED、零 setup／errors／skip，原六項在最小聚合後全 GREEN，並經獨立複審。
- [x] 最小 pair／observation 聚合、fixed enum、exact key/text、事件時間與獨立 snapshot；本段未完成完整 validation／排序／TSV／caps／TTL，未接 App。
- [x] 補入口／initial strict validation、duplicate 拒絕、Unicode／64 code points、count／時間與 Boolean ACK；28 項以 16 RED→28 GREEN，獨立複審 CLEAR，完整 core／cli gate 通過，core LINE 2478／2478、BRANCH 1740／1740。
- [x] 固定 control metadata 與穩定 TSV 編解碼，驗證 schema／數字溢位、UTF-8、損毀、合計 key／byte 上限及往返；42 個語意 RED 後原 71 項 GREEN。另加前綴／空白的獨立排序對照，在整理前後均 72／72 GREEN；共用固定列排序／序列化後複審 CLEAR，完整 core／cli gate 通過，core LINE 2561／2561、BRANCH 1846／1846。未實作匯入或校正規則引擎。
- [x] 排序、容量／TTL 淘汰、同 key 的 clockRollback 計數及刪除／clear-and-disable：原 99 項先觀察到 23 個語意 RED，再全 GREEN。補上 future-only 倒退時鐘仍須遵守容量的真實條件後，100／100 GREEN；整合來源完整 core／cli gate 通過，core LINE 2648／2648、BRANCH 1912／1912，獨立規格與程式品質 review 均 CLEAR。僅完成純元件，未宣稱 App／durability／裝置驗收。

## Task 2 — 真引擎事實

**Files:** `LiuEngine.kt`、新增 observer enum/interface 及 core regression tests。

- [x] 先鎖原輸出，再以已安裝 observer 卻拿不到 reset 前原碼／reason 的 runtime assertion 取得語意 RED：28 項實際執行，21 個通知／隔離 assertion RED、7 個一般輸入負例 PASS，errors／skip 均 0；每個事件先與無 observer 的引擎比對結果及公開狀態，原有輸出斷言均通過。尚未宣稱 GREEN。
- [x] 僅接精確原六個拒絕／兩個明確無匹配分支；EngineResult equality／constants／commit／failed 不變，reset 前取得已接受原碼，nullable hook 先短路，共用文字 validator 避免重複規則。
- [x] 負例明確斷言零 observation：正常 prefix、空組字 Space／只有入口符號、注音未完成、非法 Select、Backspace／Escape、英文及 observer=null；另測 observer 自身失敗隔離且原輸出不變。同一 28 項由 21 RED／7 PASS 到 28 GREEN，整合來源完整 core／cli gate 通過（含原模型 100 項），LINE 2670／2670、BRANCH 1936／1936；獨立規格及品質 review CLEAR。僅限純引擎，尚非 App／裝置驗收。

## Task 3 — 獨立儲存、同意與控制

**Files:** `app/.../analysis/AndroidAnalysisController.kt`、`AnalysisStore.kt`、app unit/device tests。

- [x] 接入 issue22／13 的功能驗證來源：共同基線、乾淨 tracked 目標、patch check 與 74 個檔案 SHA 相符；未提交及未過 app100 的界線保留。後續組合來源／成品獨立回歸，不使用原 APK 證據冒充。
- [x] 獨立 Store 的 JVM RED→GREEN：一份同含內容／control 的 TSV、固定 owned 暫存與 pending 標記、不另複製 consent preferences。原 28 項實際 26 assertion RED／2 fresh PASS 後全 GREEN，真 Linux 檔案驗證 strict read／1 MiB＋1 邊界、descriptor force／atomic replace、殘留 fail closed 及 foreign 檔案保留；獨立規格／品質 review CLEAR。完整 core／cli、App 191／191 單元測試與 Debug 建置通過。seeded residue／路徑障礙未冒稱真程序中斷或 Android 權限驗證。
- [x] Android Store 元件驗證：唯一 API35／x86_64 AVD 上，原 Store28＋Controller第一批29＝57 項 ART 通過；一般 App UID 真 EACCES／Store IO 留下 PENDING，force-stop 後換新程序仍 INCOMPLETE，明確保存空 OFF8 後獨立 literal bytes／foreign 保留核對通過。tmp 為明示合成殘留，未宣稱寫入中途 kill／任意斷電。test-only probe 規格及品質 review CLEAR；此項不代替 Controller barrier、Service／UI 或完整成品驗收。模擬器已正常停止，WSL 保留。
- [x] 再做 Controller RED→GREEN：bounded offer／loss、單一 drain、人工命令失敗可見、同意與 safe EditorInfo、generation／晚通知、停用／clear barrier。成功 ack 才稱 durable，相關失敗和未完成狀態 fail closed，不得把 memory bool 當作持久化證據。

  控制層主體 59 項及正式背景執行器 4 項均完成語意 RED→GREEN、獨立規格與品質複審；包含 queue64／16／250ms、故障／lease／晚通知、清除與 MAX、人工命令、檢視保存，以及載入重試跨世代保留故障。完整 core／cli、App254／254、Debug 建置通過。

  更新候選在唯一 API35／x86_64 AVD，以一般 App UID 執行原 Store28＋Controller59＋Worker4＝91 項 ART，全通過且零 ignored；建置／安裝／執行的完整 APK hashes 一致，裝置規格／品質證據複審 CLEAR。模擬器已正常停止、WSL 保留。這是元件驗收；Controller 時序仍使用受控 main／worker，真 Service／主 Looper／UI／SAF 與完整成品驗收在後續任務。前次 seeded 權限／跨程序恢復證據保持歷史候選範圍，未混作新成品覆蓋率。

## Task 4 — Service、單頁 UI 與精確匯出

**Files:** `LiuKaiImeService.kt`、`AnalysisActivity.kt`、設定入口／Manifest、具名 device probe。

- [x] 依本次邏輯欄位掛 observer，保留隱藏軟 View 的合法硬鍵；不讀 surrounding text。實際硬鍵同測試 RED→GREEN 五種情境、App254／core／cli／Debug 通過，獨立規格與品質審查 CLEAR；UI／SAF 與完整回歸仍待後續項目。
- [x] 一頁兩區與人工 pair form；明確同意、count／分類、刪除／clear、preview／SAF。form 設 private flag，明確確認命令仍可用。API35 實測同意、exact 配對、OFF 管理、固定預覽與真 DocumentsUI bytes、取消／錯誤／旋轉、真 EACCES 與冷啟動恢復；獨立規格與品質 review CLEAR。僅為 UI 元件驗收，不代替 Task5 完整 E2E／app100。
- [x] 真 Service→engine→私有檔、真 UI／provider／cancel／rotation／錯誤恢復及 Doctor ZIP 排除：同一產品APK的12組 canonical Analysis mode 全通過，外部bytes與原預覽獨立比對；細節見驗證紀錄。

## Task 5 — 單環境驗收與本機交付

- [x] 敏感／unknown／scope、queue／caps／TTL／clear 的既有單元及ART／Service／UI證據補齊；同產品APK的118出字案例與26組效能回歸、三對同來源OFF／ON保存與成本通過。跨呼叫corpus及描述性成本不等於app100或新SLA通過。
- [ ] 完整 core／cli／app／plugin／E2E／coverage，獨立 review、對抗 review 與修正複審；真手機、Windows、未過 gate 照實標示。
- [ ] 文件與 changelog、OpenSpec archive、canonical preflight、本機 commit。無新授權不 push／發版、不關跨平台單。

後補驗證：Controller三條公開回歸使JVM62／62、ART合計94通過；同產品APK重跑Analysis12及合法typed-unavailable UI格式。40EC新報告LINE5779／143、BRANCH2923／404，仍未過app100。編譯器原方法的可達性／probe歸屬不自動豁免；交付勾選保持未完成。

另補正常空白配對拒絕／完整bytes不變／合法retry的真UI回歸，只重跑data模式並保留其他39EC；最新LINE5780／142、BRANCH2924／403，app100仍FAIL。原產品APK未變，來源及實際執行範圍見驗證紀錄；最終交付仍未完成。
