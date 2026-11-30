# Android 快打與效能診斷驗證 — 2026-11-29

最新組合候選的 26 個效能模式及其他功能回歸已通過，使用者於 2026-11-30 接受[具名覆蓋驗收範圍及限制](android-coverage-acceptance-20261130.md)，原始 App100 FAIL 保留，待 CI／review 與正式成品交付。本頁以下保留 `feature/13-android-input-performance` 候選及其 APK 雜湊的當時驗證紀錄；它已按逐檔 SHA 整合到後續分析及本機回報，不冒充最終組合的覆蓋結果。

範圍為 [Android 快打](https://github.com/hamanpaul/liu-kai/issues/22) 與[效能診斷的 Android 子項](https://github.com/hamanpaul/liu-kai/issues/13)。基礎提交為 `713a466b0c1c2ac9e4debf7ba801fcb0c337990a`；工作分支尚未提交、archive 或發布。以下是實際執行結果，**app 的行／分支 100% gate 仍然失敗**，不是完整驗收通過宣告。

## 同一候選的功能證據

唯一 API35 AVD，所有安裝與 instrumentation 串行執行；沒有第二台 Android 測試環境，也未在 Windows 本機安裝輸入法。原始輸出、EC、故障檔及資源紀錄保留本機；repo 僅納入方法、計數與必要成品雜湊，不放使用者字表或診斷內容。

| 實際執行 | 結果及界線 |
| --- | --- |
| 完整 TestPilot | 118／118 PASS，包含合成／真表中文 40／80 ms 完整字串、英文、一般中文、同音／注音、標點及模式切換 |
| Framework／Doctor | 真 framework callback、37 個按鍵生命週期案例、70 個 Doctor ART 案例及 Actions／Status 成功；成功碼精確為 `-1` |
| 原有效能入口 | 同一完整執行的 19 個具名入口全通過；包含真 Service／引擎／IC／draw、slow 正向控制、資源、SAF、隱私與清除失敗後程序重啟 |
| 後補純元件／Store／Runtime | 93 個 ART 單元、35 個真 JSON／檔案 Store 案例、16 個 runtime 案例通過；敏感欄位 staged health overflow 不計 ordinary drop，另有 ordinary drop 恰報一次的正向控制 |
| 後補 writer | 真寫入阻塞、連續 clear 的最後請求生效、舊 scope 事件隔離、新 scope 真落盤、callback 例外隔離，以及未完成 clear 封鎖 MARK／PREPARE／SAVE 通過 |
| 後補 UI | 7 個公開啟動／回覆故障、17 個保存狀態相容案例、三個獨立真 picker／旋轉入口通過 |
| 後補真 View 繪製生命週期 | 同一主執行緒真 accessibility callback A／B 合併，以及 C detach 取消／D reattach 恢復，2 個元件案例通過；檢查終態唯一、duration、舊回覆隔離與不變 redraw 零重複，獨立規格及品質審查 CLEAR。不是 Service chain 或 release timing。 |
| JVM | 最新 `:core:check :cli:check :app:testDebugUnitTest` exit 0；core source LINE 2397／2397、BRANCH 1679／1679 |
| Host 測試 | 89 個 scripts 單元測試與 189 個 TestPilot pytest 通過；Python 產品／測試來源此後未變 |

完整輸入執行與後補測試的 app APK SHA-256 均為
`a86cf429d63e1320e036a29a93c7c47ba86e6ef7c240f7ec7f2ff965979946dd`。
後補只重建、安裝 test APK；每次先核對建置與已安裝 app 雜湊及原 21 份 EC 的固定雜湊，再合併已通過的 EC。
目前 canonical 腳本有 26 個入口：原 19 個加六個後補入口及一個繪製生命週期入口；四個原入口也補強重跑。這是同 app 的分批證據，並非聲稱一次完整 26 入口執行。

UI 的 foreign／expiry 是顯式保存狀態 fixture，結合真 DocumentsUI 回程；save-rotation 是真儲存途中重建。它們不證明真程序死亡或真等待 15 分鐘。早先 composite／split probe 因測試將 shell `if` 語法直接傳給 `UiAutomation.executeShellCommand` 而逾時；原失敗保留，未納入覆蓋率。修正只查詢真檔案 `stat`，空檔才直接返回，非空再讀取並核對長度；三個拆分入口重新實跑通過，未改產品碼。

## Release timing

未使用 coverage／tracing 的 release 候選，cold OFF／ON 三對、warm 一對、完全停用、真正進入 measuring 後的逾時回復及恢復後完整健康輪均實跑。cold 三對通過原先固定的品質與數值門檻；曾有一次測試初始模式不符的失敗完整保留，修正 fixture 後整批重跑，沒有挑選單輪。

分位數、低樣本與資源缺值的限制，以及 release APK 身分與證據摘要見[基準及候選報告](input-performance-baseline.md)。CPU／PSS／GC 的前基準不足，數值比較維持 N/A；不能因功能通過就宣稱資源改善或沒有成本。模擬器數值不是實體手機 SLA，也不代表 Windows 已驗收。

## 仍未通過的覆蓋率

最新 `:app:jacocoE2eCoverageVerification` exit **1**：LINE **4874 covered／115 missed（97.7%）**、BRANCH **2445 covered／266 missed（90.2%）**。報告採用 36 份經身分與實際 task inputs 核對的同 App EC，包含原 21 份、14 份個別通過的後補模式及新繪製案例；重新執行 report／verification，未沿用 up-to-date 舊 XML。未調低門檻、未排除整類、未加 `@Generated`，也未反射更改私有狀態。新 `KeyFrame.kt` 為 LINE 50／50、BRANCH 26／26。此報告仍屬效能候選，不是後續組合分析 App 的覆蓋率。

完整 source／method descriptor／計數與 XML 雜湊見[機器可讀對帳](validation/android-performance-20261129-coverage.json)。LINE 是各 sourcefile 的唯一行；method／class 可能重複映射同一行，不能直接相加。新案例實際命中 ImeView 的 COALESCED／CANCELLED 四個原缺行；以下仍按方法族說明缺口，不把剩餘 115／266 全稱為既有問題或不可達。

| 方法族 | 已知條件及限制 |
| --- | --- |
| Producer／Ring／Runtime／Store／IME 的 raw inline 保留體 | 正常 Kotlin caller 使用展開碼。Producer 的 `withOperation`／`enqueue` 尚缺 14／24 行，Runtime 的 `collectionCall` 尚缺 10 行；真操作、recover／append／clear 已有正反控制。這不表示所有展開分支都被覆蓋。既有 inline 說明見 [Doctor 覆蓋對帳](doctor-coverage.md)。 |
| Recorder／Resources 不變量 | 例如資源讀取先要求非負 start，且排除 end < start，故後面的 end < 0 不成立；sequence 又受 1 Hz 與非負 Long clock 上界限制，無法到 Long.MAX_VALUE。Recorder 的已驗證 immutable action 重驗、非空 samples 及同鎖 queue／generation 狀態也有受 caller 約束的分支。這是逐條 source proof，不能套用到全部 missing branch。 |
| 私有計數飽和、競態及平台異常 | 另有 Long.MAX_VALUE 級操作序號、SecureRandom 重抽、thread 啟動競態、檔案被外部同時縮短／增長、provider null／empty cursor、GC runtime stat 非標準回覆等未強制條件。極端值與競態不等於不可能；保留防衛，也不假造私有狀態填數字。 |
| Runtime／Store 上限與例外 | runtime 由固定 Store 建快照，Store 先限制 8 MiB／128 檔；runtime 的第二道上限檢查未由正常快照觸發。部分原生 Exception 分類與檔案 race 未強制。已有真 POSIX 權限故障、pending-clear、重試、檔案／ZIP 精確 bytes；不能用一種故障反推全部例外。 |
| Settings／Service／Controller | 公開錯誤、失效狀態、真選檔、旋轉、callback 例外和控制順序已補。同步 enqueue catch、目前固定 caller 不會產生的 null／operation 組合、部分短路與競態仍未全命中；未以任意 DTO 冒充真 publisher 狀態。 |
| 普通 getter／enum 產生方法 | 有些可正常呼叫，並非不可達；尚未為無產品行為的 getter 另加鏡像斷言。不能把這類方法或未命中的 raw facade 說成使用者功能已失敗。 |

既有未改 source（Ring、Instrumentation、SafExportTarget、WriterCore）可明確分開；Controller／Producer／ImeView／Service／Settings 已被本次修改，不能把它們目前所有缺口沿用舊報告歸為既有。後續仍由[覆蓋議題](https://github.com/hamanpaul/liu-kai/issues/31)保留並追蹤。

## 交付狀態

獨立測試與對抗審查未留下已確認的 P0／P1／P2；最新測試補強也已複審。功能證據、release timing 及未通過的 100% gate 分開記錄。

以 CI 同一 pin `2dcf2f815afeddc477c1cacc33df9beb06ae14fb`，在新凍結來源的可丟棄 clone 實跑 canonical preflight：policy、OpenSpec、Gradle、scripts 與 TestPilot 全 selected gates PASS，沒有 skip tests。此為如實列出 coverage 未過的 wip 草稿上下文；selected 命令清單不含另行執行的 app E2E 100% verification，故不能把 `PREFLIGHT PASS` 當成該 coverage 已通過或自動豁免。

先前預檢失敗完整保留：固定引擎精簡環境會移除 SDK 環境變數，且預設 `C` locale，使 JDK17 無法處理含中文的測試類別檔名。驗證副本以被 git 忽略的 `local.properties` 指定本機 SDK；repo-owned Gradle argv 明定 UTF-8 locale／兩個 worker，OpenSpec argv 明定不送工具遙測。未更改政策引擎、中文測試或產品碼；修正後以新的凍結來源完整實跑通過。

依目前 repo 驗收，app coverage、最終 archive 與本機提交尚未完成；尚未獲得 Android 覆蓋率驗收範圍調整。驗收裁決後仍須用最終文件／archive 狀態核對政策及 OpenSpec，不能拿 wip 探測代替最終交付。

2026-11-30 GitHub review 後，`EngineTiming` 的結果分類亦納入既有診斷 try/catch。兩個新增 helper 契約測試先有一項語意 RED／另一項原例外控制 PASS，再於最小修正後全 GREEN，timing 共23項、core／CLI 原100% gate與App JVM gate通過。當前引擎的 failed 供應只讀普通布林欄位或 false；沒有宣稱真引擎 getter 故障。診斷回呼失效時跳過不可信 span，不改 action 回傳或原例外；最新產品與 App class 相同性見[整體驗收](android-coverage-acceptance-20261130.md)。
