## Context

[共用分析議題](https://github.com/hamanpaul/liu-kai/issues/12) 要求先累積實際資料，不先推測校正規則。使用者已授權自主規劃與 TDD。獨立 worktree 起點為 main `713a466b0c1c2ac9e4debf7ba801fcb0c337990a`；純模型先在此基線驗證。2026-11-29 已整合 issue22／13 功能驗證過的工作副本：共同基線的 patch check、21 個 tracked 修改與 53 個新增檔案共 74 個 SHA-256 均核對相同，並排除本功能的 model／test／fixture／plan／spec 路徑。此為未提交來源快照；來源 app 100% gate 的 FAIL 與驗收問題仍保留。組合來源須重新做 core／cli、輸入與裝置回歸，不能拿原候選 APK 的結果代替組合成品。

## Goals / Non-Goals

確認文字對與引擎觀察分開，預設關閉；無周邊文字讀取、無全域 hook、無推測刪除重打、無自動校正、無網路。內容不進 Doctor／效能資料或一般 log。不建資料庫、同步、一般事件框架或另一套字表。

## Decisions

- `PairKey(wrong, correct)` 聚合；category 為可編輯 metadata，預設 UNKNOWN。只有再次明確確認才增加 count／lastSeen，改分類不增加次數。
- nullable observer 只放在既有引擎拒絕／明確查詢無匹配分支，reset 前取得原碼。`EngineResult`、候選、consumed／commit／failed 不變。無 observer 時不建內容快照。
- Analysis 自己的同意與有效 ordinary EditorInfo 才安裝 observer；hide 軟鍵盤不是邏輯輸入結束，硬鍵仍依本次欄位判定。切 scope／停用先使舊 generation 無效。
- 純分類重用 `DoctorEventProjector` 的安全規則；不重用 Doctor 的同意、內容 queue、永久 writer loop 或匯出包。
- 一份固定 UTF-8 TSV snapshot；pair／observation 有各自 tag、固定欄數及 enum。私有檔案原子替換，專屬資料與 consent／control 設定須核對一致才恢復啟用；損毀或未完成狀態 fail closed，不能靜默當空資料。
- 內容與 consent／control 同在上述 TSV，不另複製一份 preferences。Store 使用固定 owned 的 snapshot／tmp／pending 路徑；pending 或殘留 tmp 在讀取時明確回報未完成，不當成可啟用狀態。人工清除也只處理這些 owned 路徑，其他檔案保留。
- 獨立一個惰性 worker，observation queue 最多 64，16 筆或約 250 ms 批次。offer 不阻塞輸入；控制與人工命令失敗明確回覆，不當背景觀察悄悄丟棄。單一 coalesced drain，不能逐鍵向無界 executor 排任務。
- 人工／控制同時只接受一個尚未交付 main ACK 的操作；額外請求回 BUSY，不另排工作，也不取消原操作的 pending 狀態。停用／清除即使未能入列仍先撤 RAM gate，明確回未保存；較舊的成功 ACK 不得抹掉較新失敗。載入前已要求停用也必須保留，不能由之後的 start／載入結果重開。
- 停用先立即撤銷 RAM gate，再走同 worker 的持久化 barrier。只有成功 ack 才保證停用／清除已保存且不再有舊 generation 寫入。保存失敗顯示錯誤，不聲稱 durable；不承諾任意斷電或所有儲存介質失效仍可保存狀態。
- 成功停用先在 worker 收斂撤銷前已合法接收的 observations 與 overflow loss，再保存最後 OFF snapshot／回 ACK；不默默丟棄已接受事件，也不在 ACK 後補寫舊 loss。清除則明確移除舊 queue／loss、資料與 counters，最後空的停用快照保存成功後才 ACK。
- 30 天、整份 snapshot 1 MiB／pair 與 observation 合計 2048 keys、每個字串最多 64 code points。最後時間舊者先淘汰，固定 tie-breaker；壁鐘回退不倒改 lastSeen，TTL age 最低 0，age 達 30 天即到期。drop／prune 可見。這些是預設值，非 SLA。
- 設定一頁兩區：已確認文字對、引擎觀察。人工表單設 NO_PERSONALIZED_LEARNING，阻止 ambient IME capture，但按確認是獨立明確命令。
- 人工確認新文字對仍需目前已啟用且具有效同意；表單的 NO_PERSONALIZED_LEARNING 只排除 ambient capture，不阻擋該明確確認。停用後可檢視、分類、刪除與匯出既有資料，不接受新的文字對或自動觀察。
- 匯出固定預覽的完整 TSV bytes；旋轉可失效預覽並要求重新檢視，不自動保存／重送。沿用 SAF，不增加 ZIP 或一般 token 框架。

## Records and exact text

| 記錄 | Key 與資料 |
| --- | --- |
| ConfirmedPair | key 僅 `(wrong, correct)`；metadata 為 category、count、firstSeenUtcMs、lastSeenUtcMs。category=`UNKNOWN/TYPO/CANDIDATE_SELECTION/MISSED_INPUT`，只代表人工判定，不能由非法選字索引自動推定候選選錯。 |
| EngineObservation | 完整 key=`(kind, reason, codeKind, language, codeSnapshot, unavailableReason)`；metadata 為 count、firstSeenUtcMs、lastSeenUtcMs。kind=`REJECTED/NO_MATCH`；codeKind=`LIU/WILDCARD/HOMOPHONE/ZHUYIN`；language 沿用既有四種 `Language`。有效原碼與 unavailableReason 二選一，不能以字串 `unknown` 當假原碼。 |

reason 固定為 `UNKNOWN/SHIFT_UPPERCASE/UNEXPECTED_CANDIDATE_KEY/INVALID_CODE_KEY/MAX_CODE_LENGTH/INVALID_CANDIDATE_DIGIT/INVALID_ZHUYIN_KEY/NO_MATCH_AT_CONFIRMATION/ZHUYIN_NO_MATCH`。前六個具名拒絕對應原 fail 分支；後兩個為 NO_MATCH，UNKNOWN 不冒稱已知原因。`NO_MATCH_AT_CONFIRMATION` 只指非空實際原碼在明確確認時沒有候選；正常空組字 Space 或只有查字入口符號都不產生 observation。原碼是分支當下 reset **前**的 composing／zhuyinKeys，不附加未被接受的觸發鍵，不記候選文字或宿主文字。真拒絕的原碼為空、超過 64 code points 或不合安全格式時保留 typed `EMPTY/TOO_LONG/INVALID_TEXT` 原因及 null code，不截斷後與另一個原碼合併。

wrong／correct／code 保留原大小寫、繁簡、前後空白與 Unicode 表示；不做 trim、lowercase、NFC／NFKC 或繁簡轉換。拒絕全空白、控制字元、壞 surrogate，64 上限依 Unicode code point，不砍半個補充平面字。預覽用清楚邊界顯示空白；wrong 與 correct 必須不同。

每筆 count 為正 Long，再次確認／觀察使用飽和加法，滿值保持滿值。firstSeen 是首次被接受的確認／觀察之事件時間，之後不變，不能使用背景保存或 ACK 時間；lastSeen=`max(舊值, 本次事件時間)`。所有時間非負且 firstSeen<=lastSeen；clockRollback 計數明確指本次事件時間早於同 key 已有 lastSeen 的次數，飽和累加，不冒稱完整的全系統時鐘監控，也不以改分類時間冒充事件時間。TTL 用 `max(0, now-lastSeen)`，之後先按 lastSeen 舊到新及完整 key 穩定排序淘汰。排行分兩區，count 降序、lastSeen 降序、完整 key 升序，同時顯示次數、最近時間與未知分類。

TSV 無逸脫框架：固定 magic/version 首列、固定 control/counter 列，再按穩定 key 排列 PAIR／OBS rows；文字不得含 tab／換行／控制字元，null code 用空欄並搭配非空 unavailable enum。首版固定欄數、enum 名、非負數與 UTF-8；完整 snapshot 受 1 MiB 限制。control metadata 含 enabled、consentVersion、generation 及 dropped／pruned／clockRollback counters，與內容一起原子替換；設定頁不另保存第二份內容。未知版本、重複 key、錯誤欄數或超容量整份回報失敗，不默默部分載入。

固定 v1 rows 如下（每項以 tab 分隔，每列 LF，結尾保留 LF；boolean 僅 `0/1`，數字僅 canonical 十進位 `0` 或 `[1-9][0-9]*`，不接受前置零、正負號、空白、溢位或壞 UTF-8）：

```text
LIUKAI_ANALYSIS  1
CONTROL  enabled  consentVersion  generation  dropped  pruned  clockRollback
PAIR  wrong  correct  category  count  firstSeenUtcMs  lastSeenUtcMs
OBS  kind  reason  codeKind  language  codeSnapshot  unavailableReason  count  firstSeenUtcMs  lastSeenUtcMs
```

首兩列必有且各一次；PAIR／OBS 可以零列。CONTROL 為七欄、PAIR 七欄、OBS 十欄；上面為閱讀以空白顯示分隔，實際只接受 tab。enabled=1 時 consentVersion 必為當前版本 1；disabled 可為 0 或 1，generation 必須正值，其他 counter 非負。新增 generation 耗盡不回捲啟用。code 與 unavailableReason 恰有一欄非空。REJECTED 不接受後兩個 NO_MATCH reason，NO_MATCH 不接受六個具名 rejected reason；UNKNOWN 兩者可用。所有原 key 各區唯一；編碼先按 PairKey 排 PAIR，再按完整 ObservationKey 排 OBS。各 key 依定義的欄位順序，以原字串／enum.name 的 UTF-16 ordinal（Kotlin String.compareTo）比較，nullable 欄以 TSV 空欄比較，不依 enum declaration 順序或 locale。decoder 可以接受兩類資料列不同順序，但重新編碼必須得到相同 canonical bytes；header／CONTROL 的首兩列位置不可變。

dropped 計被 bounded offer 丟棄的自動 observation 次數，pruned 計容量／期限淘汰的聚合 key 數（不等於其 occurrence 總和）；人工刪除不是 prune。空的合法 snapshot 仍含兩個 header/control rows，零位元檔案不是合法空 snapshot。Codec 必須先驗證全部資料再發布；格式錯誤訊息不可帶入 raw 文字／碼或不可信欄位內容。

## Working state and maintenance

保留兩個 typed maps。`snapshot()` 只供 working-state inspection；`boundedSnapshot(nowUtcMs)` 先驗證時間、淘汰到期資料，再收斂持久化的總 key／byte 上限，最後回兩區各自 count 降序、lastSeen 降序、完整 key 升序的 immutable snapshot。App 每批最多 16 events，人工命令、預覽及保存前都必須走此入口，Codec 仍獨立拒絕超限輸出；UI 排行順序與檔案 canonical key 順序分開。

Working state 硬上界為 2064 keys（2048＋單批 16），不等於持久化配額。initial 在複製前檢查總數，新 key 超過 working 上界時在任何 map／counter mutation 前失敗，既有 key 更新仍可。它不是 offer overflow，不自行增加 dropped。合法每字串 64 code points 與固定數字欄也限制暫存 bytes，不能讓未呼叫收斂入口時無限增長。

容量淘汰依 `(lastSeen 升序, tag/full-key UTF-16 升序)`，同時間 OBS 先於 PAIR。使用 Codec 同一 row/header renderer 與固定 limits；每筆只序列化／計算 UTF-8 bytes 一次、排序一次，移除時扣 row bytes 並只重算短 control header（計數進位也占 bytes），避免每刪一筆重編整份資料。所有系統淘汰才加 pruned；重複收斂不能重計。

`noteDropped(count)` 接受非負數，0 為 no-op、累加飽和。兩種 delete 均先驗證 key，成功 true、不存在 false，不增加 occurrence／lastSeen／pruned。`clearAndDisable` 清兩區及三個 counters、停用並撤回 consentVersion，再增加 generation；MAX 時仍清除／停用，generation 保持 MAX，回 `CLEARED_AT_GENERATION_LIMIT`，不能回捲或冒稱取得新世代。App 必須同時重驗 enabled 與 generation，世代耗盡不得重新啟用。純模型結果只描述 RAM；持久化與 barrier 成功仍由 Store／Controller 驗證。

## Failure and restart boundaries

observer adapter 必須不拋出、不阻塞；若分析自身失敗，隔離錯誤並關收集 gate，不影響原輸入結果。正常 prefix、非法 Select、Backspace／Escape、未完成注音的負例須明確斷言 **零 observation**，不能只證明它們未生成 confirmed pair。

App 接入沿用 nullable Engine hook，以同步輸入 operation 起點的有效 lease 判定是否安裝。main 擁有同意、generation、邏輯 editor／focus 與 hook；起點先檢查同意、安全欄位及當前 I/O failure latch，hook 只包不讓出的 ImeController 計算，InputConnection／UI 操作在外，finally 一律設 null，不恢復舊 callback。scope change／disable／clear 在 main 撤銷 permit 後才排持久化命令，下一個 content event 不得使用舊 permit。

worker 儲存故障先原子設定其 generation 的 failure latch，再送帶 generation 的 main 通知；該點停止新 lease 與 offer，adapter 在 bounded offer 前重驗同意、generation、scope 與 failure。已取得有效 lease 且正在同步執行的 operation 可完成原計算，但失效後不得 offer，不能藉晚 callback 或舊成功通知重新開 gate。這不把 JVM lease 檢查當作 durable barrier；停用／清除仍須等待同 worker 的持久化成功 ack。

正常檢視若收斂了原本等待自動批次的 observations／loss，仍須完成其保存，不能因取消定時器而讓資料無限留在 RAM。已有故障 latch 時可唯讀檢視 RAM 資料並保留未保存狀態；人工寫入先明確回原故障，須由停用、清除或重新同意的控制命令成功完成恢復。這與正常 OFF 狀態仍可分類／刪除既有資料不同，檢視本身不解除故障或重開收集。

初次載入失敗也屬尚未恢復的故障。重試成功讀回較大 generation 與有效舊同意時，只恢復可檢視資料，不能因採用保存世代而解除故障或重開收集；自動觀察與人工寫入仍須等明確控制命令保存成功後才恢復。

可辨識的 pending/control 不一致、殘留 tmp 或損毀，重啟後 fail closed 並要求處理／重新同意。若所有持久化連失敗標記都無法保存，只保證本程序停收、命令失敗可見，不能聲稱已修改先前持久的 ON 狀態。報告區分最後成功保存狀態與本次失敗命令；成功 disable／clear ack 的 durable/no-old-writeback 契約不放寬。

明確的 clear-and-disable 也可作為未載入／載入失敗後的分析資料重設。若 worker 尚無 records，先以正常 strict load 採用可驗證的 generation，包括較大值與 MAX；只有格式損毀或未完成狀態才可依 RAM 最後已知 generation 建立空資料，不旁路解析失效檔案來推測 control。此為使用者明確要求捨棄無法還原的分析資料，並不聲稱恢復未知的舊 control。UNSAFE_PATH／IO 不當成空資料，仍明確失敗；其他檔案保留。保存成功才更新 ready 與實際保存的 generation，維持 OFF／consent0，之後仍須另行同意才可啟用；已知 MAX 絕不回捲。已有未完成人工操作時，clear 先撤銷 RAM 許可並回 BUSY，由使用者在原操作完成後明確重試。

## Risks / Trade-offs

沒有正字就沒有確認錯字對；unknown／合法未完成組字不能算錯。儲存與背景故障不得影響輸入，成功與失敗 ack 的持久性要分開驗證。私有內容只以合成資料測試，不入 repo。量測沿用 issue13 的 CPU／PSS／GC 與輸入邊界；未有實測不宣稱無成本。
