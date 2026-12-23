# Android 輸入效能診斷

對應 [效能議題](https://github.com/hamanpaul/liu-kai/issues/13)。目前分支已接上匿名記錄、獨立預覽／匯出及裝置回歸；release cold OFF／ON 三對已通過事先固定的數值門檻，完整 118 個輸入案例與新增探針通過。app 的 100% 覆蓋率門檻仍失敗，尚未提交或完整交付；逐項結果與限制見[本輪驗證](input-performance-validation.md)。模擬器結果不代表實體手機或 Windows 已驗收。

## 收集與範圍

效能記錄跟隨 Doctor 開關，只在可安全辨識的一般、有焦點欄位收集。密碼、禁止個人化學習及未知欄位不收逐次耗時或程序資源樣本。關閉後保留既有資料；清除會一併處理 Doctor 與效能資料，任一項失敗時停止兩側收集，重啟後也須先完成清除。

記錄不含文字、字碼、候選內容、原始鍵碼、座標、宿主或文件名稱；沒有自動上傳。設定頁的「預覽效能匯出」會固定一份檔案清單、大小及 SHA-256，稍後保存相同 bytes；取消不刪除原始資料。效能 ZIP 與原 Doctor ZIP 分開，不能互用解析器。

## 時間與資源

所有內部 span 使用 `elapsedRealtimeNanos`。公開可觀察的 dispatch 收尾至 callback，以及程式自己 post 至 callback，分別記錄；長按、無障礙或沒有對應 queue 的階段標示 `not_applicable`。候選列 draw 只量候選列自身繪圖 callback，與 render 及等待 frame 的時間分開；被取代、取消或沒有可繪內容時不填零。

查表、引擎、候選更新及 InputConnection 各自記錄。它們可能包含彼此的時間，不能相加作為端到端延遲。`commit_return` 只證明提交呼叫返回，不代表宿主已繪出文字。

原有背景 writer 每秒至多取得一次固定程序資源值，輸入 callback 不呼叫資源 API。CPU 與 GC 使用同一安全欄位期間的累計差值；每次新欄位、停用或清除後先建立新 baseline，不帶入之前的累計值。PSS 是當次記憶體點值，不是兩次取樣之間的 peak。GC 為近似統計；數值缺失明列 null，不當作零。程序統計包含各執行緒，不能視為某一鍵的獨佔成本。[Android Process](https://developer.android.com/reference/android/os/Process#getElapsedCpuTime())、[MemoryInfo](https://developer.android.com/reference/android/os/Debug.MemoryInfo#getTotalPss())、[GC runtime statistics](https://developer.android.com/reference/android/os/Debug#getRuntimeStat(java.lang.String))。

SAF 等工作占用同一 writer 時不另開 sampler；恢復後保留實際取樣時間與 `gapPolls`，不補造期間的 PSS。

## 格式與限制

- `*-spans.json` 維持 schema v1 的七欄 sample；使用真正 Doctor 操作群組關聯。獨立測試的 `benchmark_off` 必須使用 null link，不能借用舊的 ON IDs。
- `*-context.json` 新寫 schema v2，固定增加 `resources`；仍精確讀取舊 v1。每筆資源只有 sequence、interval／read 的起訖、`cpuMs`／`pssKb`／`gcCount`／`gcTimeMs`、`missingMask`／`gapPolls`。缺值 bit 依序為 1／2／4／8。欄位 lifetime lease 僅留 RAM，不匯出。
- 資源只附於普通 batch；slow episode 附件不把當次最新資源值貼成歷史窗口資料。分析資源時須檢查真實 interval，沒有對應樣本就保留缺口。
- RAM history 最多 128 筆、待寫樣本 512 筆。慢事件通常保留前後各 250 ms；重疊事件可合併至首次觸發後最多 2000 ms，另含最多前文 250 ms。容量不足、競爭及不完整窗口會明記。
- 一般背景批次在滿 256 筆或最老待寫達約 500 ms 時排出，當輪資源讀取也可帶出部分批次；預覽與 Idle barrier 會強制有限排空。沒有工作時 writer 不再定時喚醒，只等新資料，或等批次、片段、到期清理與每秒資源取樣的期限。writer 被其他工作阻塞時仍可能延後或遺失，這不是寫入牆鐘時限。停用／清除會失效並丟棄未寫 RAM，保留原本控制語意。
- 單檔最多 256 KiB，全部效能檔最多 8 MiB／128 檔，普通與慢事件各占一半配額；最長七天。容量限制可使資料提前淘汰，七天不是保證保留期間。

對單一 spans 檔重算分布：

```sh
python3 scripts/analyze-input-performance.py input-performance-example-spans.json
```

對完整效能 ZIP 可用相同入口：

```sh
python3 scripts/analyze-input-performance.py liukai-performance.zip
```

ZIP 會驗證固定清單、大小、SHA-256 與摘要，再依 run／generation／mode／build 分組。只有一般 batch 進入合併分布，slow episode 保留獨立摘要，避免重複計算。CPU／GC 提供已觀測區間的差值合計及缺值筆數，PSS 提供點值分布；資源原始區間、漏採樣與缺號仍保留。讀取有固定解壓上限，不將 ZIP 展開到磁碟。

使用 nearest-rank 的 p50／p95／p99 與精確 max，並保留樣本數、各結果及缺段。低樣本的 p99 不代表穩定長尾；16／50 ms 目前只是慢事件觸發值，尚非產品效能 SLA。
修改前的三對中文基準、證據缺口與同候選 cold／warm／停用及逾時恢復結果見[效能基準與候選驗證](input-performance-baseline.md)。cold 數值門檻已通過，完整輸入與覆蓋的最終交付仍另行驗收。

## 裝置回歸

完整 `scripts/emulator-e2e.sh` 會在原有輸入案例及 framework 測試後執行 `scripts/performance-device-regressions.sh`。也可在已安裝 debug app、androidTest 與 testhost 的專用測試裝置上單獨執行：

```sh
ADB_EXE=adb bash scripts/performance-device-regressions.sh emulator-5592 build/performance-device-results
```

此腳本不啟動另一台模擬器、不安裝本機輸入法。它會操作測試 app 的字表、Doctor 與診斷資料，逐項檢查原生成功碼及具名 marker，分別保存輸出與 EC；最後只 force-stop 測試 app，驗證清除失敗後的新程序恢復。請使用專用測試資料。
writer 元件探針會先停用測試裝置中的輸入法綁定，讓其 barrier 只有受控 producer；真 Service 鏈路探針也先釋放前一輪綁定，匯入固定測試字表後再自行啟用並選用輸入法。

腳本目前設定 25 個具名入口，涵蓋純元件在 ART 重跑、真 JSON／檔案／ZIP、合併清除、真平台資源與受限欄位、長按／無障礙交錯、真 Service／引擎／IC／候選繪圖、真 SAF 取消／保存，以及選檔期間要求系統銷毀設定頁後的恢復。最後一項使用公開 `Activity.releaseInstance()`，不把它宣稱為程序死亡；舊程序保存狀態的拒絕另有明確標示的模擬案例。[Activity API](https://developer.android.com/reference/android/app/Activity#releaseInstance())。本輪實際執行是完整 19 個原有入口，再以同一 app APK 補跑六個新增入口與四個強化過的原入口；沒有把它寫成一次 25 組全跑。

新增 runtime 探針用真 JSON、POSIX 檔案故障與公開控制 API 驗證 16 個案例。UI 錯誤探針另驗 7 個公開啟動／回覆故障及 17 個保存狀態相容案例。三個獨立生命週期入口走真系統選檔器回程與旋轉，分別核對失效識別、過期預覽及儲存中重建；失效識別／時間使用明確標記的保存狀態 fixture，不冒稱真程序死亡或等待完整 15 分鐘到期。

新增入口 `performance-matrix` 驗證軟／硬鍵多候選、同音、注音的既有合成文字 oracle 與量測群組，以及真實普通欄位切換的焦點／載表 span；`performance-export-input` 在自訂輸出串流阻塞時透過真 Service 輸入，檢查固定匯出 A 的 bytes／雜湊與下一份包含 B 的預覽。後者是串流阻塞控制，不冒稱 SAF provider 權限測試；實際通過結果由裝置輸出確認。

慢事件另有固定正向對照：測試宿主的一般欄位可用 `performance_delay_read=true` 提供 150 ms 的 `getTextBeforeCursor` 延遲，真 Service 鏈須記下 IC read 並產生有界慢窗口；這不是延遲正式輸入法。View 元件探針用原生 posted callback 前的 80 ms 等待及候選子 View 的 60 ms draw，分別驗證排隊與候選列自身繪製；它不冒稱 Service／IC 測試。匯出目的地阻塞 2.2 秒的元件對照則驗證 MAIN 仍能記錄、恢復後有 `gapPolls`，以及期間切換欄位後不沿用舊 baseline。

新增的 OpenSpec 規格由本機 canonical preflight 與 CI 一起驗證：使用 OpenSpec
1.4.1 執行 `openspec validate --all --strict --no-interactive`。本機需讓該版本的
`openspec` 位於 PATH；CI 固定套件版本並關閉工具遙測，與輸入法沒有網路的政策分開。
