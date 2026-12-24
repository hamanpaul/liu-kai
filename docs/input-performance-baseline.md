# Android 效能：首次中文基準與批次改善驗收

2026-11-29。本文件是修改前基準，**不是完整效能驗收或正式發版宣告**。
單一 API35 x86_64 AVD（4 GiB、兩核心、E 槽根目錄）執行原有中文
75 鍵 40 ms／75 鍵 80 ms 序列及其完整文字 oracle。每輪新程序，沒有預先試打；
安全 EditorInfo 尚不存在時的 onCreate 載表未納入逐次 span，不能稱為冷載表量測。

相同非 debug／無 JaCoCo／無 touch trace 候選交替三對 OFF／ON；OFF 在此是
Doctor OFF、測試 observer ON。完全關閉、暖狀態及其餘情境仍須另外驗證。
候選仍有未提交變更，產品 metadata 為 `0000000/gradle-property`，不能以 HEAD
冒充全部來源或當成已發布成品。

- target APK SHA-256：`012280ded82e4eb6ff0c1daf7ee11cf39093805f83c55ae2072da24d00d6568f`
- test APK SHA-256：`f1270d5a85d5379c27a97a147355af9b963817f3ff1d19b37d0625c9f13c1f1e`
- 來源檔案清單 SHA-256：`ffbb12f2ef1f3dc44d73713ed7083585dde34ecff6a151c8d90fe20714b58a52`
- harness SHA-256：`e05cc2e862bcb08475d57d1a1c8be07fab1290615fda5f7d169f7efca90584e6`
- analyzer SHA-256：`70ec1acc9eeca01a0a2e8f0e0c9a533b2b6f2cbc2ff5c528357d9249b3102fd5`

## 實際結果

六輪完整字串、真 Service／引擎／IC／draw、ZIP 雜湊／格式及清理確認均通過。
這只代表協作及輸入正確；記錄品質存在以下缺口。

| 輪次 | 保留的一般 spans | dropped | 其中 contended | 一般 pair 數 |
| --- | ---: | ---: | ---: | ---: |
| OFF1 | 179 | 0 | 0 | 32 |
| ON1 | 165 | 171 | 0 | 32 |
| OFF2 | 314 | 1 | 1 | 32 |
| ON2 | 1034 | 202 | 1 | 32 |
| OFF3 | 219 | 10 | 10 | 32 |
| ON3 | 647 | 0 | 0 | 32 |

第一對的一般資料只有約 43.6／56.6 kB，卻已碰到 32 pair 的數量配額，
留下序號 1892–2070／1906–2070，只涵蓋最後約 1.02／0.93 秒。
slow episode 仍可見序號 1；不能用它的選樣補作一般分布。
保留窗的內部 gap 為零也不能宣稱沒有早期淘汰或沒有遺失。

原實作每次 drain 都可能寫一個很小的 pair，append 又會重讀、解析並驗證現有
pairs。這是已核對的成本放大結構；沒有磁碟 trace，不能精確分攤 v1 與效能記錄
各自的耗時。ON 的非競爭遺失符合 writer 回壓情形，但現有格式沒有 drop 原因細分，
不把推論冒稱為直接量測到的 queue-full 根因。

## 修改前固定的驗收方式

原始六份 ZIP、步驟、收據、環境及 `cold-baseline-frozen-v2.json` 保存在本機診斷產物，
不進 repo。每項數值由固定格式分析器重算，並保留 mode／版本／時鐘域。
v1 保留作更正前證據；v2 修正 PSS 點數不足時不能套用兩點最大值門檻。

1. 原鍵序及完整文字 oracle 不變；清理必須確認完成。
2. 此有限、未阻塞的 workload 不可有 `dropped-contendedDropped` 遺失，
   一般 batch 必須保留完整已接受序號範圍，不能用 episode 補齊。
   非阻塞 tryLock 的競爭仍須如實報告，不宣稱永遠零遺失。
3. 按 mode 固定比較各 phase 的最後 N 筆 eligible 樣本；N 取修改前三輪最小筆數。
   比較修改後三輪 p95 的中位數，門檻為修改前三輪 p95 最大值加其觀察範圍。
   不將修改後全量分布與修改前尾端直接相比；低樣本 p95／p99 明列不確定度。
4. 程序資源依真實區間解讀，PSS 是點值、GC 不是輸入停頓時間。
   取樣不足不填零或宣稱通過數值 gate；不以不同覆蓋窗的 CPU／GC 總和直接比較。
5. pending 512、history 128、磁碟 8 MiB／128 檔、期限、隱私與生命週期邊界維持原限制。

這些是同一模擬器的局部回歸門檻，不是產品或實體手機的延遲 SLA。

## 最小改善候選

先只調整既有 pending queue 的 drain：數量上限 256 筆或最老入隊資料約 500 ms，
由同一 writer 合併寫入；資源讀取仍至多 1 Hz，當輪可與目前 pending 合併。
episode／loss receipt 也需有限期限，避免立即產生大量空的一般 pair。
Prepare／Idle 對仍有效 generation 作固定輪數的強制排空。

不增加配額、thread 或第二個 queue。Store 只在記憶體保留已驗證檔案的大小、時間、
檔案身分與統計，檔案有變就完整重讀，匯出一律完整驗證。clear／disable／stop 保持立即
失效並丟棄未寫 RAM 的語意；不新增停用或斷電時的 durability 承諾。
256／500 ms 只是待測候選，是否足夠由完整序號、遺失與延遲 gate 決定。
其餘 workload／暖狀態仍須驗收；沒有修改前資料的情境不宣稱改善比例。

## 候選批次實測

同一 AVD、原鍵序與文字 oracle、原 v2 門檻，完成候選三對 cold OFF／ON。
候選 target SHA-256 為
`42e38e84e77fe159d6c976fbd8a4d72c92b8aa975d0b9b3b0c15307ad2e10957`，
test APK 與上列基準相同；來源清單 SHA-256 為
`35873fe0931abe6560ef78fa3138f40557e8f8116632d49516437a68ad31a6bb`。
這仍是未提交的本機 Release 類型候選，沒有冒充正式發布版。

| 輪次 | 一般 spans | dropped／contended | 一般 pair 數 |
| --- | ---: | ---: | ---: |
| OFF1 | 2069 | 1／1 | 30 |
| ON1 | 2070 | 0／0 | 30 |
| OFF2 | 2070 | 0／0 | 32 |
| ON2 | 2070 | 0／0 | 30 |
| OFF3 | 2070 | 0／0 | 32 |
| ON3 | 2070 | 0／0 | 30 |

各輪均從序號 1 連續保留全部已接受的普通記錄；OFF1 的一筆 tryLock 競爭
有明確計數，`dropped-contendedDropped` 六輪皆為零。原文字、清理、配額、
各 phase 固定尾端 N 筆的三輪中位數及競爭上限均通過，沒有增加保存配額。
資源 gate 仍為 N/A，沒有因候選樣本較完整而回填修改前缺值。

| phase | OFF 中位 p95／門檻（ms） | ON 中位 p95／門檻（ms） |
| --- | ---: | ---: |
| queue_after_dispatch | 16.434／44.877 | 15.557／46.105 |
| candidate_draw | 0.412／1.769 | 0.221／4.402 |
| action_return | 21.162／109.017 | 8.817／37.359 |

這些 phase 的 N 僅 7～13，仍屬低樣本局部回歸檢查，不宣稱穩定 p99 或速度改善率。
主要可直接確認的改善是完整有限工作負載的資料保留。

前一批候選測量也完整保留，不納入這三對：它沿用了已開啟的 Doctor，兩次
setup focus 先消耗八個程序內序號，與修改前的 Doctor OFF 前置條件不同，
因此 starting1 gate 失敗；其中 OFF draw 亦曾超過既定門檻。
未改產品計數器或門檻，而是在測試 AVD 的實際設定頁確認 Doctor OFF，再啟動
新程序，一次重跑完整三對。原失敗結果與更正後結果皆封存。
更正後比較產物為 `batch-fixture-cold-candidate1-comparison.json`；它驗證六個
獨立 runId、交替且不重疊的時間、receipt／done 身分與同一候選 APK，不能複製
單輪冒充三對。暖態、完全 OFF、其餘矩陣與完整覆蓋仍分別驗收。

同候選另完成一對 warm OFF／ON：先在同程序執行原工作負載暖機，再清除並
開始量測。兩輪原文字與匯出／清理皆通過，各保留 2069 筆、明列 1 筆鎖競爭，
沒有非競爭遺失。此處只有一對，不套用 cold 的三輪數值門檻，也不宣稱暖態改善率。
完全停用的獨立輪亦通過：原文字正確、`disabledQuiet=true`，沒有逐次 span、
程序資源或效能檔案，沒有把 observer ON 的 OFF 比較冒稱完全停用。

真實期限控制在確認同 runId 的 `ready.phase=measuring` 後，先注入部分原鍵序，
故意不送 finish，讓真時鐘到期。原收據及 Runner 均保留 `DEADLINE` 失敗，
原生碼為 0；`cleanup.confirmed`、Runner 已退出、IME 已重新綁定，實際設定頁
經 writer ACK 確認 Doctor 恢復原本 OFF。這是預期失敗的安全控制，不算普通
工作負載通過。其後另跑一個正常 ON cold 完整文字／ZIP／清理輪並通過。
期限、失敗、清理與還原的 host 回歸案例位於
`scripts/tests/test_benchmark_android_release.py`；裝置原收據與 witness 留在本機。
