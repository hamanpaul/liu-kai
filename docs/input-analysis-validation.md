# Android 本機分析：階段驗證紀錄

最新交付範圍見[2026-11-30 驗收決定](android-coverage-acceptance-20261130.md)：最終組合候選完成 13 個分析模式、118 個輸入案例及 26 個效能模式；原始 App100 FAIL 與未強制條件均保留，使用者已接受本次範圍，待 CI／review 與正式成品交付。下文保留 2026-11-29 分批候選的當時結果及未提交狀態，不能混稱同一份產品。

日期：2026-11-29。對應[共用分析議題](https://github.com/hamanpaul/liu-kai/issues/12)。來源為基於 `713a466` 的未提交組合。功能回歸共用同一 Debug APK，完成12組Analysis、118個輸入案例、預設framework與26組效能回歸；另以release-type候選完成三對同來源OFF／ON成本。完整app100仍未通過，尚未提交或發布。早期分批候選的紀錄保留其原範圍。

## 最新組合驗證

Debug App仍為 `22a0c7257144c0b5c32937f4061d4929de1250878e8498a990f9bfa4d944628f`。後補三條公開Controller回歸（已載入後重複start、確認時clock失敗、worker檢視時clock失敗）使Controller測試59→62，JVM62／62通過；沒有產品碼修改，也沒有把編譯錯誤稱為語意RED。獨立規格與品質複審CLEAR。

同一產品APK已重新通過12組canonical Analysis mode：Store28＋Controller62＋Worker4＝94項ART，零ignored；Service八種情境、真SAF／旋轉／故障恢復、Doctor ZIP排除均通過。冷恢復另放入合法合成的typed-unavailable儲存資料，真UI顯示完整原因與時間，再經UI清成空OFF／consent0；它證明儲存格式相容渲染，沒有宣稱Engine產生該fixture。

新test APK為 `ae24424a505a72cfd7208bad419bf90dfd8ca8562e20dd5ca599d1975c1281c2`。成功後只替換12份Analysis EC，原TestPilot118／118、預設framework及26組效能入口的28份EC逐hash保持；40份實際輸入重新執行原Report／Verification。LINE為5779 covered／143 missed，BRANCH為2923 covered／404 missed，原100%門檻仍失敗。XML SHA為 `a2e77af60e1e19ce018fd990d4a91e6029e220858fab56fd6f170c9cf6775b86`。相較前次155行／413分支，新增真條件覆蓋12行／9分支；這是跨呼叫功能corpus，未宣稱一次canonical整套成功。

已用凍結的205個App class、既有JaCoCo0.8.15與40EC比對CRC64，再用方法／SMAP對應XML。10個retained inline原方法仍佔89個缺行／34個缺分支：其中private原方法62行／30分支、public JVM原方法27行／4分支；後者可由Java合法呼叫，不能統稱不可達。新XML再次核對原方法零覆蓋，沒有刪除或豁免任何數據。詳見[機器可讀歸屬證據](validation/android-analysis-20261129-bytecode.json)。Controller的真worker失敗fallback已補回歸，enum getter與其他sentinel仍分開看待。

另以release-type候選完成的三對同來源OFF／ON成本、數據與低樣本限制，見[短輪成本紀錄](input-analysis-cost-20261129.md)及[機器紀錄](validation/android-analysis-20261129-results.json)。早期完整App254、core／cli與建置證據保持原範圍；本輪新增JVM62、ART94、Debug／test建置及原規則覆蓋重算，不把局部通過當作最終preflight／archive／commit完成。

只使用一台E槽API35／x86_64、4GiB／2core AVD。canonical fixture還原、原Doctor持久狀態、IME設定及原標記identity／bytes均核對完成，測試App停止、模擬器正常退出且ADB為0，WSL保留。資源監測未觸發告警。API30、實體手機及Windows對等功能未由本輪驗收。

## 後補空白表單回歸

同一產品APK另以test APK `fc5101d2f008f6d1804929916fbc1ef3f051ce4e032288c2a0a27f00848ffad8`，只重跑既有`analysis-ui-data`。真空白表單按確認後，要求具體INVALID_COMMAND提示、完整Store／control／次數／bytes不變，再完成原合法配對count1／count2及所有舊資料管理斷言。初次在按確認前，把空EditText的無障礙hint誤判成內容；以公開hint屬性修正驗空，沒有改產品碼、放寬資料斷言或宣稱產品語意RED。獨立規格及品質複審通過，原成功marker及新拒絕／保留／retry marker均以native -1核對。

這是有明確範圍的單模式重跑，沿用canonical安全／fixture／清理流程；不是新的12模式整批。成功後只替換這1份EC，另39份逐hash保留。原40份實際輸入重新Report／Verification：LINE 5780 covered／142 missed，BRANCH 2924 covered／403 missed，XML SHA `54793a873fefb6dddcf4be3a6360b946f4ce9cd0f6bfddb73f48696e7b031bc6`。app100仍失敗；JVM62／ART94與其餘功能corpus沿用前次同產品證據，沒有重跑或擴大宣稱。原Doctor／IME／fixture／標記已還原，唯一模擬器正常退出，ADB為0且WSL保留。

## 已完成的驗證

| 範圍 | 實際結果 | 邊界 |
| --- | --- | --- |
| 純模型／TSV／容量／TTL | 100 項 GREEN，包含先觀察到的語意 RED | exact Unicode、完整 key、飽和計數、2048 keys／1 MiB、刪除與 clear/MAX |
| 引擎 observer | 同 28 項由 21 assertion RED／7 負例 PASS 到全部 GREEN | 六個拒絕與兩個明確 no-match；原 EngineResult／公開狀態及零 observation 負例 |
| 私有 Store | 同 28 項由 26 assertion RED／2 fresh PASS 到全部 GREEN | 真檔案、strict decode、force／atomic replace、pending/tmp、foreign 保留 |
| 控制層第一批 | 22 項 RED→GREEN，再補 3＋4 項實際 RED→29 GREEN | main ACK、scope／focus、startup revoke、較大 generation／MAX、BUSY／舊 ACK／duplicate start |
| 控制層佇列與停用 | 新增 7 項時實際 36／2 assertion RED→36 GREEN；審查回歸 37／1 RED→37 GREEN | queue64、loss 飽和、16／250ms 批次；保存已接受事件後才回 OFF ACK，排程拒絕明確失敗；測試內控制 dequeue／停用邊界，未宣稱真執行緒競態驗證 |
| 控制層故障與人工命令 | 擴充至 59 項全部 GREEN；各審查缺陷均先取得語意 RED | 真 Store 故障、lease／晚通知、清除／MAX／重試、人工確認／分類／刪除／唯讀預覽；載入重試不能解除未恢復故障 |
| 正式背景執行器 | 4 項真執行緒測試由語意 RED 到全部 GREEN | 惰性單一執行緒、順序／延遲、取消、關閉後拒絕工作；不等待執行中的工作結束 |
| 完整 core／cli | gate 通過；core LINE 2670／2670、BRANCH 1936／1936 | 最近一次 core 報告後未修改 core 來源 |
| 完整 Gradle 選項 | core／cli check、App 254／254 單元測試、Debug／test／host 建置通過；零 errors／skips | 整合後 Debug／test／host 及 release-type 建置另已通過；功能 corpus 與 app100 的結果見最新紀錄 |

上述元件批次均完成獨立規格與程式品質審查。審查發現的事件遺失、檢視取消保存、BUSY 世代錯位、MAX 舊故障通知及載入重試繞過停收，均已補成可重現測試、修正並複審。最近完成複審的 JVM 控制層來源 SHA-256 為 `24fda512806e4dfb8c5856fd3434d1806a7bc9d2fe742e25231c5a8147f4fbf2`；下述裝置證據分列前次 57 項與本次 91 項候選，兩者來源與驗證範圍不混用。

保存驗證以 canonical TSV bytes 與實際檔案比較；畫面排行與檔案 key 順序不同，不以兩者 list 順序相等作為保存條件。成功控制保存才退休故障；唯讀檢視與重新載入不代替控制恢復。

## 早期 Android 元件執行條件（歷史候選）

只使用一台 API 35／x86_64 Android 模擬器，4 GiB、2 cores，AVD 根目錄在 E 槽。完成本輪後已正常停止，WSL 保留。

`AnalysisDeviceProbe` 透過既有 instrumentation runner 執行下列元件驗證。此早期候選只重跑 `analysis-unit`；前次故障／恢復 fixture 的歷史證據保持原範圍。最新12組模式的組合結果見上方「最新組合驗證」。

| Mode | 實際觀察 |
| --- | --- |
| `analysis-unit`（本次候選） | 原 Store 28＋Controller 59＋Worker 4＝91 項在 ART 全通過，0 ignored；一般 App UID 10212、非主執行緒執行 |
| `analysis-unit`（前次候選） | 原 Store 28＋Controller 29＝57 項在 ART 全通過，0 ignored；以一般 App UID 執行 |
| `analysis-store-leave-incomplete`（前次候選） | App 專用 cache fixture 中，readonly tmp 的 OS open 真正回 EACCES；Store 回 IO，已寫入 PENDING，原 ON7、tmp 與 foreign sentinel 保持原 bytes |
| `analysis-store-recover-incomplete`（前次候選） | force-stop 後換新程序，先確認原狀態仍 INCOMPLETE，再明確保存空的 OFF8；獨立重新 load 與逐位元組核對通過，tmp／pending 消失、foreign 保留 |

readonly tmp 的內容是明示準備的合成殘留；前次候選驗證真實權限拒絕及故障後跨程序恢復，沒有宣稱在寫入中途 kill 程序或任意斷電恢復。所有 fixture 都在專用 cache child，未初始化或清除正式 analysis／Doctor 資料。

兩次候選均核對安裝前後完整 APK SHA-256。本次 91 項候選：

- Debug App：`0b98f561643097d837f8ec28f4473f334e69c4b34d947221cc753d0c1e582d5c`
- Instrumentation APK：`0bca0637abd0683cbdc7b845abc33a2d6c9cfa1916fee010d883dd389c21acfd`

前次 57 項及故障／恢復候選：

- Debug App：`e158627edf8b13ae482ebceb913031370322cd46d873358b550001bae4fb5145`
- Instrumentation APK：`42c8db0195588d5e13727887d2af4d4e324bd19e347ac68f16ed5975819a7b12`

前次 57 項候選的關鍵來源 SHA-256：

- `AnalysisStore.kt`：`c18e187ef28afa52177e9b833961300926726aa961d836ea8e204583f786917a`
- `AndroidAnalysisController.kt`：`ac3ea977043ac72e0657d5b61bbb9972268926a19b46a2d6b5ff479c6b0cc2cc`
- `AnalysisDeviceProbe.kt`：`f5e0258e357a4df62821b07c591c9fb22ce63980982e1e6dcd830a14ddfdef31`

本次 91 項候選的 Store 來源相同；其餘關鍵來源：

- `AndroidAnalysisController.kt`：`24fda512806e4dfb8c5856fd3434d1806a7bc9d2fe742e25231c5a8147f4fbf2`
- `AnalysisWorker.kt`：`fa004404b8106fa343bd50815cf6d5c40df2788248cbf77d4deb80678b300a28`
- `AnalysisDeviceProbe.kt`：`95b8e6e2d0617ba6440a8a16520ebf6075742080c1cf7b4e8a816ddf2e35be8d`

本次 EC 為 13,791 bytes，只記錄這次元件執行；未將其當成完整 App 100% 覆蓋率。控制層時序由受控 worker／main 交付，另有四項真 JDK 執行緒測試；真 Service 與主 Looper 組合仍待整合驗證。測試後已核對唯一模擬器正常結束、ADB 無模擬器，WSL 保留。

後續來源／APK 改動須取得新證據；本輪 EC 不混用為不同組合成品的完整覆蓋率結果。

## 待完成

- app100 差距的精確條件／probe歸屬與[追蹤議題](https://github.com/hamanpaul/liu-kai/issues/31)的既有驗收裁決；現有門檻保持不變。
- 後補表單回歸前的 WIP 來源已通過 canonical preflight 全部 selected gates，沒有跳過測試；獨立文件複審亦通過。最終非 WIP 驗收、OpenSpec archive 與本機 commit 仍待 app100 及既有驗收裁決，WIP 通過不代替這些門檻。
- API30、實體手機及Windows對等功能。

以下為早期分批候選的歷史紀錄，來源／APK與驗證邊界各自保留。

## Service 第一批實際硬鍵驗證

測試先確認 debug App UID／非主執行緒、專用模擬器標記與完整合成字表 bytes，再選用實際輸入法並開啟獨立測試宿主。透過實體鍵事件經 Service 與 engine 執行，從 App 專用 Store 及 canonical TSV bytes 核對保存結果。

同一份測試在未接上 Service 時，先通過 OFF 出字、已保存同意及一般欄位的拒絕操作，才因缺少 observation 而語意 RED；接上最小 Service 修改後五種情境全部 GREEN：

- OFF 一般欄位不收集；ON 一般欄位的實際拒絕操作保存一筆，開關前後提交相同「中」。
- `NO_PERSONALIZED_LEARNING` 欄位仍在中文模式完成相同拒絕及正確出字，但分析內容、pair 與 loss 不增加。
- 收起輸入畫面後保留邏輯欄位，硬鍵再執行一次拒絕，累計兩次 observation。
- 宿主結束輸入後，實際控制器不再提供觀察 lease，未完成組字不成為 observation。
- 停用保存後核對一個 observation key、count 2、pairs 0、dropped 0 與完整 TSV bytes。

兩次測試使用相同 instrumentation APK `b8b52db28d4c1b79af0c185d541f1f9e0b84e1d4fbf1dfde36dec037f45fdb01`；未接 Service 的 App 為 `abc9dff8e6bd2b9093c615781ea1e61870f340bd4f60081c4741433575f0d829`，接上後為 `7f928d9a8ba3cd8e48a179606707a597d2c7f7892624a6188218f6eb5eaf70ab`。實際安裝後再次核對完整 APK 雜湊；兩次階段紀錄各以執行起點及單一程序識別。

Service 候選的 134 個 Kotlin 來源與建置紀錄相符；App 254 項單元測試、core／cli check 與 Debug 建置再次通過。裝置 EC 為 24,062 bytes，僅屬本輪硬鍵執行，不代表 app100。五種情境未涵蓋軟鍵、unknown／password、UI、SAF、旋轉及完整效能驗收。唯一模擬器測後正常停止，WSL 保留。

## 後補 Service 真軟鍵與欄位排除

後續同一完整 UI App 候選又通過上述五種硬鍵案例及三種真軟鍵案例：一般欄位的 `v`＋空白，經實際 View／Service／engine／writer 保存一筆 no-match；TYPE_NULL 欄位執行相同組字與出字，完整分析內容及控制不變；密碼欄位的真 `v`／空白各產生一個插入事件，保持 SENSITIVE、無組字且分析不變。最終保存恰為拒絕 count2 與 no-match count1，確認所有 bytes／控制後才 ACK 清除成空 OFF／consent0。

Android 對密碼節點不提供 selection offsets（實際為 `-1`），因此測試改用正確宿主與密碼節點的 text-change 事件，要求插入索引 0／1、added1／removed0；不讀取密碼文字或事件文字。另一個初版測試誤把按次數排序的快照與 TSV key 排序列表直接比較；已改為完整 canonical bytes 比較，保留每一筆 key／次數／時間與所有控制／計數欄位。失敗紀錄保留，修正均經規格與品質複審。

此通過批次的 App 仍為 `22a0c7257144c0b5c32937f4061d4929de1250878e8498a990f9bfa4d944628f`，test APK 為 `1c758584c9e973990befff0bf5ff59a4379b4892f15576b1d1a688730ec7993f`；Service EC 22,524 bytes。它是 canonical 整批執行中獨立通過的模式；後續 UI data 焦點檢查未通過，不能把本輪寫成全套 E2E／app100 成功。

## 設定頁控制與資料管理的第一批驗證

實際設定入口與同意流程先取得缺少同意視窗的語意 RED，再以同一測試通過取消不寫入、接受才保存啟用，以及停止並保存關閉。

人工資料流程也先從實際表單確認後缺少保存取得語意 RED。後續測試通過 exact Unicode／前後空白、再次確認才累計至 2、兩個表單欄位的真實敏感 scope 排除、一般欄位觀察正控制、次數排序、OFF 分類保持次數與時間、OFF 刪除，以及清除取消不變／確認後撤回同意。

其中一次測試因未等待 ListView 捲動完成而找不到頁首停止按鈕，沒有當成成功。獨立從實際畫面按停止後確認資料完整保留；只修正測試導航等待，保持產品程式與全部資料斷言，再完成整段 GREEN。此資料候選 App 為 `80ca2d3adac3bce324c0c6e793d9b99018f008acce8270d6e699029eb8405a47`，最後成功的測試 APK 為 `e5ff1b5e11146bb04c81ba0d731fbb3db594348f664d3f74ea82270e7a05ccd2`。後續完整 UI 候選又重跑控制與資料流程通過，成品身分如下；保留前次失敗及候選範圍，未把失敗 EC 納入通過證據。

## 設定頁匯出、生命週期與故障恢復

完整 UI 候選 App SHA-256 為 `22a0c7257144c0b5c32937f4061d4929de1250878e8498a990f9bfa4d944628f`。真匯出 RED／GREEN 使用相同 test APK `154c1d19eddc012c2551ef4e069a3ad7c685b1f3123f2461379d3cde7acfb16b`；後補錯誤／旋轉／故障與控制／資料回歸只更新 test APK 至 `39f540b5c0a7a2ba1ad0abdaf91b30ad65103b1abc77bad5e22a2d79916532ba`，App 身分不變。

| Mode | 實際條件與結果 |
| --- | --- |
| `analysis-ui-export` | 缺少預覽先語意 RED；同測試後 GREEN。真 DocumentsUI 儲存後獨立讀取外部檔案，逐 bytes 比對原完整預覽的快照；其後新增資料／停用不改已預覽內容。取消預覽與 OFF 選檔返回不改控制狀態。 |
| `analysis-ui-export-errors` | 公開 ActivityMonitor 的 null／missing／file URI 回覆及啟動例外 fixture，另有真 resolver 寫入失敗。失敗可見、資料不變、可重試；不把回覆 fixture 當成真 provider 成功。 |
| `analysis-ui-export-rotation` | 真旋轉替換 Activity，人工確認只記一次、表單不重送、舊預覽失效。真 DocumentsUI 開啟後銷毀原頁，晚回覆不寫入舊 bytes；獨立讀回所建立檔案為空。 |
| `analysis-ui-fault-recovery` | 一般 App UID 對 owned tmp 設 0400，OS 真 EACCES；已保存 ON 而 RAM 停收、PENDING 可見。唯讀檢視不解除故障；修復權限後明確「停止並儲存」才保存 OFF 並移除 owned 殘留。 |
| `analysis-ui-load-recovery` | force-stop 後新程序、IME 停用。明示合成的已知 ON 快照與 owned 空 tmp 目錄使啟動 fail closed；移除該空障礙並重新讀取只恢復可檢視狀態、RAM 仍停收，明確 Stop 才完成 OFF 保存。不是任意斷電測試。 |
| `analysis-ui-controls`／`analysis-ui-data` | 在上述同一 App 候選重跑完整同意／取消／保存開關與資料管理，全部通過，最終清除為空 OFF／consent0。 |
| `analysis-ui-hints`（2026-12-23 新增） | 以合成字表驗證「推測」與「推測想打」的完整文字與畫面：已分類的配對不顯示、紀錄檔不變、沒有字表或字表損壞時只顯示原紀錄。同一模式另驗證檔案內容相同時不重寫快照，被外力換掉或損壞時補存。裝置腳本因此共 14 個模式。規則與 Windows 共用 `shared/testdata/analysis/hints-v1.tsv`，修改時兩平台與此檔要一起更新。 |

實際測試均為唯一 API35／x86_64 模擬器、一般 App UID、專用標記與精確合成字表。UI 五檔獨立規格與品質 review 均 CLEAR；App254／core／cli／Debug gates 通過。模擬器測後正常停止，WSL 保留。這些是分批元件證據，未宣稱新組合完整 E2E、app100、Doctor ZIP 排除或 release 成本驗收。

## Doctor ZIP 排除分析內容

後補 `analysis-doctor-exclusion` 已在同一 App 候選、一般 App UID 通過。先以真實分析控制器取得啟用／確認配對／停用 ACK，使一筆專用合成配對實際存在，再經真實 Doctor 控制器與 writer 的 MARK／PREPARE／SAVE 取得 ZIP bytes。目的地是明示的記憶體測試 sink，此項沒有重跑 provider／DocumentsUI。

獨立解壓後 entries 恰為 Doctor 的 manifest、mark 與 events 三項；解碼事件包含兩筆剛產生的完整 lifecycle 正向控制，manifest 次數與標記時間相符。所有 entry 都沒有唯一分析配對文字、分析格式 header 或分析檔名；分析 snapshot 解碼結果及實際檔案 bytes 完全不變。成功前確認 Doctor 停用與分析清除的 ACK，未清除既有 Doctor 歷史。

測試對既有 Doctor 收集／pending clear／preview 會先拒絕。本輪起初被專用模擬器先前留下的健康 ON 設定擋下，未列為通過；確認無 pending clear 或 preview 後，從實際設定頁停止收集並保留紀錄，再完整重跑通過。事件新舊以完整 immutable record 身分比較，避免歷史淘汰改寫列數造成誤判；獨立規格及品質複審 CLEAR。

本輪 App SHA-256 仍為 `22a0c7257144c0b5c32937f4061d4929de1250878e8498a990f9bfa4d944628f`，test APK 為 `472ad831a75075380ed792f0dda9d861decf748a2bc1e0df4952fac3c1a4a7d7`；裝置已安裝 bytes 雜湊逐一核對。成功碼 `-1`，EC 19,028 bytes，僅屬此元件測試，不代表完整 E2E 或 app100。
