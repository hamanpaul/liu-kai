# Android 輸入效能診斷規格

使用者要求自主規劃、以 TDD 與單一 Android 模擬器修正開放議題。本規格對應 [issue 13](https://github.com/hamanpaul/liu-kai/issues/13) 的完整 Android 範圍；純分析器通過不代表整項完成，Windows／實機驗收不以模擬器替代。

## 目標與邊界

取得實際輸入鏈的排隊、引擎／查表／候選建構、候選 View 更新／draw、InputConnection 呼叫與返回、完整可觀察處理時間，提供 p50／p95／p99／max、慢事件前後匿名資料及 CPU／PSS／GC／drop。區分冷暖與 Doctor OFF／ON。依基準決定改善與 gate，不預設重構。

不收輸入文字、字碼、候選內容、原始鍵或座標、宿主名稱／文件。沒有新增周邊文字讀取、網路或自動上傳。敏感、禁止學習與未知欄位不收逐次效能資料。onCreate 冷載表尚無安全 EditorInfo 時，只列 component benchmark。

## 架構裁決

- 保留 Doctor v1 的欄位、wire enum、語意與 ZIP，不假裝新資料可由原 Windows parser 讀取。新效能格式固定且有界，另有預覽／SAF 匯出，預設跟 Doctor 關閉。
- 重用真正 producer/session/epoch/operation 做**操作群組**關聯，不承諾一個 sample 等於一筆 v1 record。每個 action 的時間與 context 必須不可變；多指／UP／POINTER_UP／post callback 不可讀取最新全域時間。
- 內部時間使用 elapsedRealtimeNanos；MotionEvent uptime 若量測另列同域欄位，不混減。公開 dispatch-return→callback 是可觀察排隊邊界；產品自己 post 才另列 enqueue→callback。同步、長按、無障礙的無對應 queue 段標 not-applicable。
- 包住既有函式，不重複查表。render 內的 IC reads、大小寫查詢及 engine.nextKeys 查表也須分類；保留 inclusive span，分析時不能把巢狀時間相加當端到端時間。commit-return 不宣稱宿主已畫字。
- candidate draw 用 revision 關聯；coalesced／missing／cancelled 明記，不能填零當成功。普通完整鏈測試必須實際看到相符 draw。
- 每次新欄位，包括普通→普通，先失效舊 perf generation 再分類，須 ordinary／focus／generation 一致。View hide/detach 只失效 UI／queue，不停掉仍有效的硬鍵輸入。
- 固定 history、單一活動慢窗口，合併重疊觸發、有限待寫 batch、明確 RAM／disk／期限。滿時記 drop/gap 而不阻塞輸入，不每鍵建立通用 command 或 JSON。
- 將有界 drain 放進既有永久 writerLoop，不能向同 executor 另排永遠輪不到的工作。SAF copy 期間如實記兩側 drop／resource stale；新 channel 的 I/O 失敗局部處理，不退出 Doctor writer。停用／清除後舊 queue 不得寫回，任一清除失敗可見。
- 不新增一般 tracing framework、通用交易系統、第二套 DoctorStore 或第三方執行依賴。

實作格式、保存上限與可重跑的裝置入口見 [輸入效能診斷](../../input-performance-diagnosis.md)。context v2 固定加入程序資源陣列，仍讀取精確 v1；spans 七欄／schema v1、原 Doctor ZIP 及原 manifest 摘要不漂移。資源只附普通 batch，不把最新值當作舊 slow window 的資料。

## 測試專用 benchmark 控制

`beginPerformanceBenchmark(mode)`／`endPerformanceBenchmark(lease)` 僅供同簽章測試 instrumentation 於 MAIN 呼叫，沒有產品 UI、公開 broadcast 或網路入口。API 不寫入／變更 Doctor 同意；runner 使用原控制流程明確切換並於 finally 還原。

只有健康且已停用的 Doctor 可開始 `benchmark_off`，只有健康收集中的 Doctor 可開始 `benchmark_on`；不接受 `doctor_on` 作為 benchmark 或巢狀 lease。OFF benchmark 是「Doctor OFF＋observer ON」，完全 OFF 基準另測。OFF 動作明確不借用 producer link；ON 保留真正操作群組。

同意控制、清除及收集失敗會撤銷 benchmark；過期 lease 的 end 不可關掉新的測試。換欄撤銷 action／resource lease，benchmark mode 可保留，但受限欄不收資料。runner 停止注入、等待實際 callback／draw 並以原 prepare/save 固定資料後才 end；end 是停收／恢復 normal Doctor 的控制，不宣稱會自動 flush 或補回未觀測事件。

## 離線分析器的固定交換格式

第一步只處理純資料分析，供後續真實 recorder／runner 使用；不冒稱已有裝置接線。

- JSON 頂層：`format="liukai-android-performance"`、`schemaVersion=1`、`clockDomain="elapsedRealtimeNanos"`、`mode`（`doctor_on`／`benchmark_on`／`benchmark_off`）、`build`、`samples`、`dropped`（非負整數）。`build` 僅含 `version/sourceCommit/sourceOrigin`，沿用產品版本、7..40小寫hex來源及 `development-synthetic/gradle-property/distribution-git-head` 來源種類；合成例子明列 `0.0.0/0000000/development-synthetic`，不冒充正式成品。環境／APK hash／測試順序由外層可核對的 workload receipt 提供，不接受任意環境內容欄位。
- 每個 sample：`sequence`（正整數，在同 producer/session/epoch 群組內嚴格遞增；benchmark null link 則以該文件為群組）、`actionSequence`（正整數）、`doctorLink`（四個 numeric ID 的物件或 null）、`phase`、`startNs`、`durationNs`、`result`。IDs 為 `producerId/sessionId/epoch/operationId`，其中 epoch 可零，其餘正數；數值限 signed Long，bool 不視為整數。
- 同 action 可有多個 phase 或重複 lookup，唯一 record 為 sequence，不能把不同 span 當重複事件。巢狀 span 完成順序可使 startNs 遞減，不能因此判壞；但 duration 或 end 溢位、跨 clock、重複／逆序 sequence、未知欄位都拒絕。
- `doctor_on` 要求真 link；`benchmark_off` 必須 null（當次 Doctor 關閉，不能重用舊 ON 關聯或捏造 IDs），其 sequence 以該文件為單一群組。`benchmark_on` 可真 link或明確 null。mode 不得混合進同一組 OFF／ON 比較。
- phase 固定：`dispatch/queue_after_dispatch/owned_post_queue/engine_handle/lookup/candidate_build/candidate_update/candidate_draw/ic_read/ic_write/commit_return/action_return/table_load/focus_transition`。
- result 固定：`ok/failed/cancelled/coalesced/missing/not_applicable`。`ok/failed` 必須有合法非負 Long duration；`coalesced/missing/not_applicable` 必須明確 null，不用零。`cancelled` 可為 null 或已量到的合法耗時，但不列入分布。只對 ok／failed span 算分布，其他狀態另外計數；空 phase 的分位數為 null，不當成零耗時。
- 精確分位數採 nearest-rank，空組回 null；精確 max 不從 overflow bucket 猜。每 phase 分開報 count/p50/p95/p99/max、結果數與單位 ns；不加總重疊 phase。sequence gap 只算同群組相鄰記錄間的缺號，不算第一筆之前、也不跨 producer/session/epoch；與 declared dropped 分開報，不把保留窗口缺段自稱掉鍵。
- 分析器使用標準函式庫、可重跑 CLI、合成測試。不接受或輸出任意附加內容欄位。

## 完整 Android 驗收

1. 真 Service／View／Engine／IC 鏈路與跨 callback 關聯先 RED→GREEN；不只直接呼叫 recorder。
2. 同一 AVD：普通／重疊觸控、硬鍵、多候選、同音／注音、冷暖字表與焦點切換；原文字 oracle 不改。
3. 真實 queue／IC／draw 延遲正向控制，自動形成有界慢事件與前後資料；負向對照、敏感／unknown／停用／clear／SAF lifecycle 皆驗證。
4. 正式 timing 使用無 debug touch trace／JaCoCo 的 release 候選；交替 OFF／ON 至少三對，記樣本數、資源及不確定度；低樣本不冒稱穩定 p99。
5. 按數據寫出瓶頸或尚無法定位的缺口，先定 gate 才改性能碼；完整輸入、覆蓋與獨立審查通過後本機提交。共用 issue 仍保持跨平台未完狀態。
