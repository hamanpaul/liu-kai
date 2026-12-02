# Windows 輸入可靠性驗證

## 最終沙盒驗收與交付狀態

R1 產品 DLL 未再修改。固定來源的六組比較／18 對全部通過同步邊界門檻；同產品另有真 OS idle／busy 各 20 案、一小時 732 案、普通／私密欄位隔離、設定管理與真 I/O 失敗，以及 repair／uninstall 後只重啟客體的維護保留證據。完整原生入口 `final-canonical-staged-02` exit 0，Neon 最終程式複審 CLEAR，獨立交付稽核未發現新 P1／P2 或 CI 漏接。詳見 [效能結果及分層界線](windows-input-performance.md) 與 [公開數值／hash](windows-input-fixed-pairs-2026-12-02.json)。本節是提交前驗收結論；遠端 PR／CI／GitHub review／merge 仍以其實際狀態為準。

#20 依原 issue 允許的核實宿主條件分支交付：當前正常選用的 WinForms、RichEdit 與有明確 focused-view-ready 前置的 WPF 完整文字通過；已證實的 sink 註冊／失敗清理及跨 context composition 缺陷有固定 RED→GREEN。歷史約 5 ms API0 首鍵先進宿主字元路徑的成因不能推定與 WPF 相同，立即 WPF FAIL 也未被就緒模式覆蓋。未加入產品 sleep、重送鍵或人工攔截來掩蓋失敗。

PR 36 的第一次 Windows CI 在宿主拒絕契約停止：caller 把 WorkDir 放在 repo 內，使 probe 的 OutputRoot 先觸發 source/output 重疊保護，尚未到預期的非 guest 帳戶拒絕。相同路徑關係已獨立重現。MAI 僅改 `run-input-host-tests.ps1` 的合成 source／packet fixture，保留五個 probe 的輸出位置、全部斷言、雜湊與負向案例；來源 SHA-256 為 `f8abac16d7c04743c8a619ee7bda9b5d62c32938515ffaaef33f0c6de97b838d`。相同巢狀 WorkDir 的本機純契約與既有沙盒內一次性標準帳戶各通過 46 案，Neon 窄範圍複審 CLEAR。沙盒原包裝器誤先建立子目錄的前置 FAIL 保留，修正為只建立父目錄後驗證通過、測試帳戶已移除。此處沒有實際 OS 輸入，不取代上面的文字矩陣；完整新來源 CI 仍以 PR 的最新結果為準。

第二次 Windows CI 已通過上述 guard，後續 `immutable-preview-save-retry` 在過早檢查成功文字時失敗。假請求會先增加計數，取消鈕在忙碌期間亦停用，兩者不足以證明 UI 已處理回覆。沿用既有 ReplyStep 阻塞事件，沙盒實際編譯成功後於 `!completed_while_reply_held` 得到語意 RED（測試來源 `26a303b3603c612b7107977c582b3676a3b5a7427d67e969f824bf0cb8dfc2bd`）；回覆先釋放再斷言，未留下等待程序。MAI 僅將同檔案三個有相同歧義的終止等待改用既有 `analysis_ready`，保留全部原斷言與受控負向。完整 16 項 Analysis UI 契約在沙盒標準帳戶通過，Neon 複審 CLEAR；GREEN 測試來源為 `8b7b4a8d0f06448da7698d5b9c5a326c27f596bf3b7fc1f03f94db61fa4003d3`。RED／GREEN 的產品 UI header 均為 `9dd98188e0ec30dad46c0c6cb40e2ed8ff87a74ded02989aec065556acd675d3`，沒有改產品或逾時門檻。GitHub review 指出的三份新規格 Purpose 佔位亦已補齊。

具名限制：本機桌面、Terminal／WSL、另一 interactive session、逐鍵 paint、八小時洩漏觀察與原主機高負載未涵蓋；另一測試帳戶 HKCU enable 葉的嚴格卸載檢查 FAIL，以及較早管理員 linked-token 的 Doctor 維護失敗均保留。本次交易帳戶的卸載與三類資料保留通過，不宣稱全帳戶清理。Windows JVM Directory.force 的平台限制由 https://github.com/hamanpaul/liu-kai/issues/34 追蹤，不算本地測試通過。其餘分時紀錄內的「待驗」只描述當時狀態；由本節明列補齊的項目不需重跑。

## 20:18 UTC 及較早的交付紀錄

**20:18 UTC：R1 一小時、idle／busy 各 20 案、Doctor／Analysis 各三對 idle 同步量測及本次交易帳戶的維護核對已完成；跨版本／負載配對與交付尚未完成。** 產品 DLL 維持下列 R1 雜湊；新增文字讀點與忙負載修正均只修改測試工具。同步配對的 `numeric_result=PASS` 不取代原分析器的 `acceptance=NOT_COVERED`：OS 路由、讀回與負載資格由各自矩陣證明，尚無 paint 或跨所有宿主的延遲保證。

- `final-r1-readback-fixed-matrix-busy-independent.json` 獨立核對 20／20 完整文字、QPC 與負載；19:15–19:16:35 UTC 的原 worker 已退出。每案忙執行緒平均 0.994–1.023 CPU 核心；全文讀回輪詢上界 63.887–190.687 ms。idle 原 20 案的範圍為 62.612–192.495 ms。不同語料不混算 p99，未冒稱畫面繪製延遲。
- `final-r1-contiguous-doctor-pairs.json` 同一 PID 4452 的六個連續 phase，各 770 筆 KeyDown、260 字全文通過。原 500 µs／5% wall 門檻未改，三對 p99 增量為 −536.1／+435.5／−135.0 µs；wall 差均低於 0.21%。先前第一對 +1230.4 µs 的 FAIL 保留，未被覆寫；原配對間隔達 545,737 ms，此處僅排除本測試自身的長時間插入工作，不將間隔當作已證實的失敗根因。
- `final-r1-analysis-keydown-pairs.json` 的三對數值通過及一小時趨勢見下方原始紀錄。最終 readback／busy 套件已分別取得固定 RED→GREEN 與 Neon 限定複審 CLEAR；新負載回歸接入既有 `test-release.ps1`，沒有重複加入已由 P0 執行的五套工具測試。
- 維護前快照的第一版被標準帳戶 Analysis ACL 拒絕，第二版確認尚無一般設定檔；兩次均未啟動安裝器，失敗保留。透過真正 Settings「確定」保存預設設定後，`final-r1-lifecycle-v3/01-installed/result.json` 核對三類既有資料且雙次指紋相同。標準帳戶資料由其本人讀取，ACL 未改。Repair／Uninstall 原交易各回 3010；MSI／Burn log 皆為套用成功且要求重啟。各僅重啟沙盒一次，另存 continuation，沒有重跑交易或改寫原要求 exit 0 的 FAIL。`02-repair-resumed`／`03-uninstall-resumed` 均 PASS，開機時間確實改變，資料指紋皆為 `a36d2dd1d330e0867cd58065ad66cd559ebf026aa66701f9a00119ea2af26dcc`。卸載後本交易帳戶的 MSI／Burn／COM／TSF／程式檔及 pending cleanup 均不存在。

下列分時紀錄保留當時的結果與限制；其中已被本節明確補齊的「待驗」不代表需要再跑一次。

### 20:18–21:05 UTC 的待驗項目及具名限制

2026-12-02 21:05 UTC，來源已繫結的新固定工具完成基線 `0a1a239`／產品 0.1.2 的 idle、busy 各三對。`fixed-pairs-baseline-doctor-idle-comparison.json` 的 p99 增量為 −468.8／+441.0／+152.7 µs；`fixed-pairs-baseline-doctor-busy-comparison.json` 為 −0.6／+363.3／−46.2 µs。原 500 µs、wall 5% 及鍵間距可比資格均通過；busy 每 phase 都有兩個 BelowNormal 工作程序、約 2 CPU 核心，結束均正常退出。這是同步 TSF／直接派送邊界，不是 OS 送鍵或 paint。候選版的四組配對尚待完成。

此次新工具由 MAI 先固定獨立 verifier（SHA-256 `01d6dfaf5d16f8fb830a5f64c5150e3c3abe1a52c3761740afa92900886b6316`），原 C++ 實際 256 字／768 組呼叫正確，但因缺 QPC／全文檔取得 exit 1；只新增被動記錄後，同一 verifier 在原沙盒案例通過。九個具名資料破壞案例均被正確拒絕，Neon 限定審查 CLEAR（`neon-fixed-perf-passive-review`）。最終 C++ SHA-256 `436e0035dd34d7f442aa79338482e28e5da9e84a4a948fc47f148b1333c5175e`、EXE `3e9f4d03ad48fc497c056038dd9c5432d1d716ca471a473a55818315cd5d1d40`。原計時、送鍵、語料、1200 ms 結束等待及 500 µs 門檻未變。移植輔助程式漏帶 namespace 的前置編譯失敗發生在任何子程序／輸入案例前；完整沿用原區塊後重新開始，原失敗及原 protocol 保留。

`final-r1-gui-source-binding.json` 對先前 GUI／I/O／匯出實測所用的 390 檔來源逐檔核對：373 檔不變、17 檔變更、零缺檔；其中 11 個 GUI／Codec／Controller／Store／Host／Runtime 檔案完全一致。產品差異只有 `analysis_transport.hpp` 與 `tsf/service.cpp`，已另由 R1 固定 RED→GREEN、完整 canonical 與真實普通／私密宿主核對；不將它們冒稱未變。其餘差異為測試入口／夾具與 README。因此可沿用不受影響的人工確認、分類、刪除、清除、固定預覽與真 I/O 失敗證據，不需要重跑同一批 GUI 操作。

原計畫的 baseline／candidate 低／高負載同邊界三對不能由不同邊界的 20 案矩陣補成通過。舊私有 `rich-perf.exe`（`775c50…`）的現存 C++ 前身是 256 字語料，而既有 EXE 收據為 260 字；精確建置來源鏈尚未證實，舊數據作歷史觀察保留，不擴張為完整可重現配對驗收。已凍結且可重建的 128 輪 C++ 來源為 SHA-256 `84bc25407aaa36b623f0a5838469f1687261a0baf3f9fd8631b7b07e1a5b8ee6`；補驗將在同一工具／語料下比較基線與 R1，門檻不變。

額外以另一位標準測試使用者執行的 `final-r1-standard-native-status.stdout.json` 顯示 COM／TSF API／category 均已不存在，但原來透過公開 API 啟用的 HKCU profile 葉仍在，嚴格 registry absence 回 `0x8007051a`、exit 1。該 FAIL 保留，不宣稱跨所有帳戶清理完成；與三類使用者資料保留分開判讀。本次不擴修其他帳戶登錄或改弱 native status。

### 17:50 UTC 及較早紀錄

**17:50 UTC 成品進度：最後候選的一小時文字／資源驗收通過；效能仍有一對未達門檻，整批尚未完成。** `0.1.3-test-20261202-r1`／MSI `70.1.15` 的 setup SHA-256 為 `0455fff6ad8d19e02ba7c2fe8e6f870ebb561ead9c1797cf11370598026734c7`，DLL／Settings 為 `d83e1dee68fd056d9eac8e34770b041c902d480cd83cfee7b8c43f4b81e77275`／`3a83f714d61fe03c0fa52c408b9b6409032d5e87ceca2cb829214e9da4165a86`。`final-r1-standard-prepare-02` 核對原標準帳戶的合併 COM，使用既有 Windows profile-enable API 助手啟用。原 `...prepare-01` 誤用需 HKCU COM 擁有權的舊 CLI，前置失敗保留，不算產品輸入失敗。

`current-content-host-ordinary-06`／`private-06` 各完成 24 次 OS SendInput 事件、完整文字與新版 DLL 核對，兩案 PASS。普通欄位使合成碼 `lkcurqvz` 次數從 2 增為 3；私密欄位執行前後 snapshot bytes 相同且不含私密合成碼，SHA-256 為 `4b934bdbd6ff764b3d0c9a23e96302f48dd02b2e75f1015eab1ca58a981a0750`。不同 interactive session 的具名未覆蓋分支仍保留。

`final-r1-one-hour-01` 的第四案原生文字與 18 次鍵事件均通過，但必要的前置點擊因 Settings PID 7012 遮蔽而未執行，runner 正確拒絕通過。正常關閉已核對的設定視窗後，`final-r1-one-hour-02` 沿用相同產品、fixture、語料、速率、3600 秒及原斷言；16:00:59–17:01:03 UTC 完成 3603.919 秒、122 輪／732 案，三種宿主與 20／40 ms 六個條件各 122 案，全部完整文字與 DLL 身分通過。獨立核對包含 47,050 筆資源及 6,670 筆 fixture 樣本；worker 7724 已退出，不以啟動收據推定完成。原 FAIL 保留。

`final-r1-one-hour-02/resource-trend-audit.json` 記錄相同長駐程序的首末十分鐘中位數：ctfmon private memory 5.977→6.023 MiB、handles 532→526；收集程序 4.988→5.344 MiB、handles 150→150。這是本次一小時樣本的趨勢，不宣稱已排除所有長期洩漏；每案重開的 732 個 fixture 也不能用來證明單一宿主長期無洩漏。其後由新 Settings 程序讀回的 `final-r1-settings-initial-onon/result.json` 再次核對 Doctor／Analysis 均為 ON。

`final-r1-keydown-doctor-idle` 使用同一 PID 6432、同一 DLL 完成原定三對 OFF／ON，各輪 770 筆同步 KeyDown、260 字完整文字及 2,322 筆呼叫樣本通過。原 nearest-rank p99、500 µs 增量及 5% wall 比較方法未改；三對增量為 +1230.4、−759.3、+18.9 µs，**第一對未達門檻**。OFF 輪 p99 跨輪幅度 1845.4 µs；此變動尚未有充分負載／逐鍵時序證據歸因，不將它逕稱排程雜訊，也不以其餘兩對通過取代 FAIL。原始資料與核算為 `final-r1-doctor-keydown-pairs.json`；這只量測同步 TSF 邊界，非 OS 送鍵至文字讀回或繪製延遲。完成後僅正常關閉該已核對的測試視窗，沒有終止產品或其他應用程式。

原 Task 7 的完整文字可讀時間先前欠缺讀點，已由 MAI 在隔離來源補上：只包住既有成功讀回完整預期字串的呼叫，記錄前後 QPC，不改送鍵、輪詢、語料、焦點或輸入結果。固定測試先取得缺 helper 的 RED→GREEN；Neon 發現同 QPC tick 可被誤拒後，新增正向案例取得實際 exit 1，再只修改四個 `>` 為 `>=`，相同測試 exit 0。缺資料、反序、讀點早於最後 key-up、錯誤字串仍拒絕。Neon 限定複審 CLEAR 後整合四檔，收據為 `readback-integrated.json`。輸出明記 polling observation upper bound，不冒稱 paint／純單鍵延遲；產品 DLL 不變，因此不重跑未受影響的一小時測試。新增讀點的實際宿主驗收仍待完成。

`final-r1-keydown-analysis-idle` 以同一 PID 2400、相同產品完成三對 Analysis OFF／ON，Doctor 全程保持 ON。各輪同樣核對 770 筆 KeyDown、260 字及 2,322 筆呼叫樣本；p99 增量 +197.8、+293.2、−281.3 µs，原 500 µs 同步邊界數值門檻通過。OFF 跨輪幅度仍有 1284.3 µs，不宣稱精確因果估計或完整端到端／忙負載驗收；完整結果為 `final-r1-analysis-keydown-pairs.json`。該已核對 fixture 已正常關閉。

新增讀點在主機依 `run-input-host-tests.ps1` 原入口完成原生 helper／C# 編譯、46 項契約及主機拒絕檢查，exit 0；結果為 `readback-host-contract-01/host-contract-result.json`。先前誤在 guest 執行此「主機拒絕」入口時，編譯與 46 項契約通過，但得到 guest 路徑前置拒絕而非預期的非 guest 拒絕，原外層 FAIL 保留，不修改斷言或計作產品失敗。最終 fixture SHA-256 `cf8e1401a13c78b197a195a74379b2d6af2d248f54ad33cb378c74ad63f09f51` 已繫結來源後，供原定有限矩陣讀點驗收使用。

`final-r1-readback-matrix-idle` 於 17:57:31–17:59:00 UTC 完成既有 20 案矩陣，worker exit 0、程序已退出。三種宿主各含 basic／long English／homophone／phonetic／Shift 40 ms 與 basic 20 ms，另含 RichEdit 80 ms 及 WinForms focus-away/back；WPF 沿用已核實的 focused-view-ready 條件。全部 OS 送鍵、完整文字、profile 與 R1 DLL 核對通過。`final-r1-readback-matrix-idle-independent.json` 從每個原始 fixture 的 QPC 重算文字讀回上界與實際鍵間距，並保存原始檔雜湊。個案讀回上界範圍 62.612–192.495 ms；不將不同語料混成單一 p99，也不將名義 20／40／80 ms 冒稱實際間距。

忙負載沿用同一矩陣與既有單一 BelowNormal 工作執行緒；目前 `final-r1-readback-matrix-busy` 尚未完成，不計作通過。18:09 UTC 唯讀 Status 核對 worker 1348 的實際建立時間與帳戶，已完成七案、沒有文字或證據錯誤。原始時序曾顯示第六案的子程序已退出、live-state 檢查也已返回，外層仍長時間沒有保存結果；唯讀執行緒快照當時沒有仍在執行的輸入宿主子程序。這是尚未歸因的測試驅動等待，不據此宣稱輸入法漏字、CPU 飽和或 Analysis 讀檔故障。保護性停止因程序恢復進度而未執行，後續仍觀察同一 PID，不另開重跑。原始證據為 `final-r1-busy-readonly-wait.json`／`final-r1-busy-readonly-timing.jsonl`；結果檔在執行中預設 `FAIL`，只有完整 terminal receipt 才能裁定本批結果。

升級另有沙盒管理員帳戶的既有維護限制：舊 MSI 在 Doctor 啟用時取得 linked token 失敗，回 `0x80070520`；保留 shell 的對照亦失敗。經設定頁停用該管理員帳戶的 Doctor 後，同一 setup 成功套用、回 3010，已只重新啟動客體。舊 Resume 仍記錄相同 token 失敗，不宣稱 active-Doctor 升級已修復。原標準帳戶的 Doctor／Analysis ON 則由新版 Settings 與 live 控制標頭獨立核對。收據為 `final-candidate-r1-20261202-upgrade*` 與 `final-r1-existing-admin-doctor-off-02`。

**15:24 UTC 核對：最後兩項已重現 P1 及跨文件設定順序 P2 已修正；完整原生回歸通過，成品驗收仍待完成。** C1／C3 的三個測試先在舊程式得到 RED，固定測試來源後，`guest-output/analysis-p1-green-01/child-result.json` 記錄三案編譯與原生退出碼全部為 0。修正保留首次 ensure 前已知的 scope／focus，並在驗證既有 mapping 的安全屬性前只作真正的原子讀取，不以 RMW 讀取 header。該組外層 runner 因後續 TSF 預期 RED 的 stderr 處理而失敗，此 FAIL 保留，不將整組誤報為 PASS。

跨文件切換時，Test／Down 原先在不同時點重新讀取設定，可能對 Shift+Comma 作出不同消費判斷。`focus-settings-order-red-01` 保留舊程式的真實失敗；相同測試與 runner 固定後，`focus-settings-order-green-01/child-result.json` 記錄 runner exit 0。修正僅調整跨文件判斷與設定重讀順序。最終 `analysis_transport.hpp`／`tsf/service.cpp` SHA-256 分別為 `3ff26fef4e14979e96e52aacc5e881236f672f688a11ced4225a8ad492729234`／`3cc89af29b8022a58f760c549e987d923b5d732f251b4fc981cdc3fcca02fbcc`。agy Neon 完整讀取此次 C1–C6 與 TSF 設定順序範圍後回覆 CLEAR，無可達 P1／P2；收據為 `neon-final-c1-focus-review-file.stdout.txt` 與對應 manifest，並非整批成品驗收結論。

最終來源逐檔核對後的完整原生入口 `final-canonical-staged-02/result.json` 於 15:01:46–15:14:12 UTC 完成，guest exit 0、`release_preflight_passed=true`。此結果包含上述新案例與既有原生、Doctor、封裝、卸載和 recovery 回歸；不代表已完成成品長測或遠端 CI。

歷史 RED：`guest-output/analysis-p1-red-01` 在新的 canonical 標準帳戶、原產品 `analysis_transport.hpp` SHA-256 `7b499b5b35a5abcd45f4752a151bace30d46de871064c8a61a336ffca15413d3` 上三案編譯均成功、原生退出碼均為 1；第一案失敗於 initial publisher／immediate capture，後兩案回 `0x8007000b`，沒有先拒絕不可信 DACL。臨時帳戶已移除。

因此 `current-candidate-one-hour-03` 已透過原 Stop 入口正常停止；其最終結果為 `STOPPED`、1,134.647 秒、229 個已完成案例，沒有文字失敗。`current-candidate-one-hour-03-status.json` 確認 worker 已不存在。這批仍是原候選資料，不構成一小時通過；待根因修正及複審後才執行最終候選驗收。先前的局部 CLEAR 不代表這兩項舊 finding 已核銷。

本節為最新狀態；下列歷史紀錄中的「待驗」保留當時狀態，不應據此重跑已有相同程式與條件的測試。

- **#20 可進入 PR 交付。** 當前非診斷候選 DLL 的十次短間隔 WinForms 冷啟用、RichEdit 同字串對照均通過；WPF 立即送鍵失敗與檢視未就緒的差異由配對測試記錄。agy Neon 在 `neon-issue20-final-bounded.stdout.txt` 回覆 CLEAR，無必要補測缺口。此判定不宣稱舊 WinForms 漏鍵與 WPF 有相同根因，也不宣稱消除所有宿主的立即送鍵問題。
- **#12 backend 與設定頁現有測試通過。** `analysis-backend-standard-01` 在既有沙盒標準帳戶通過傳輸 9、控制 9、宿主 5、整合 14 案；`analysis-settings-current-01` 的整個設定頁測試及設定程式編譯均以 guest exit 0 結束。WDAG 管理員 token 的 controller enable 失敗保留，不能將其當成一般標準帳戶的產品失敗。已安裝成品 GUI、收集、匯出等實測見下方各自收據，尚須核對來源差異後作整體交付判定。
- **#13 當前候選的同邊界 Doctor 配對通過。** p99 增量 +31.6 µs；歷史 RC1 一小時 666 案及負載矩陣確有完整原始 PASS，使用的 DLL 與目前候選不同，不能直接當成當前候選的長期驗收。Analysis 延遲配對、當前候選 phase／resource 報告及既定剩餘驗收仍待完成。
- **整批尚未完成。** 完整 `test-release.ps1 -DoctorEphemeralTestUser` 已在同一沙盒通過，最終候選重新封裝中；成品驗收、PR、CI、GitHub review 與 merge 仍未完成。

### 沙盒檔案安全測試的路徑條件

`final-canonical-current-01/result.json` 的完整 Release 檢查在 Analysis controller Enable 斷言失敗。其 WorkDir 位於 `C:\LiuKaiOutput` 映射資料夾。隨後在同一個一般測試帳戶、同一 Store 二進位執行完全相同的 open／enable 操作：客體本機 LocalAppData 回傳成功；映射路徑則回傳 `AnalysisStoreFailure::UnsafeAcl` 與 `0x80070005`。原始對照為 `guest-output/analysis-root-probe-01/result.json`。這證明映射檔案系統不符合此項檔案安全驗證所需的條件，不應更動產品 owner／ACL 檢查來讓它通過。

完整檢查已改用客體本機 `C:\LiuKaiTestLocal\final-canonical-local-01` 作 WorkDir，輸出日誌與最終結果另存至 `guest-output/final-canonical-local-01`。測試來源與斷言未改；原映射路徑失敗仍保留。執行結束前，不宣稱完整檢查通過。

### 目前已安裝候選的單筆刪除

目前已安裝 Settings SHA-256 `d16591cc1657c34961699bc6257c9fa2befad876196dd0f264c10f7af440f0fc` 在原合成資料標準帳戶開啟 Analysis 頁，讀回兩筆舊觀察並經真實同意視窗啟用。以沙盒畫面選取 `lknoqyzz` 並按「刪除觀察」後，清單從兩筆變為一筆，`lknoqvzz` 仍保留。由同帳戶另行讀回的 snapshot 有且僅有一筆 OBS，已刪碼不存在，SHA-256 為 `8ed0f931e274f3d8bccae9bbc53b142c3c04e503d09451e333e54603030109e5`；收據為 `guest-output/current-candidate-single-delete.json` 與 `.tsv`，程式啟動身分為 `current-candidate-standard-settings01.json`。這完成目前候選的真 GUI 單筆觀察刪除；不替代配對分類或新內容收集的驗收。

同一個已安裝 Settings 程序後續由第一方整合夾具完成合成配對管理。`current-analysis-ui-management-02` 的兩次確認實際產生一筆 `平麼 → 什麼 / UNKNOWN / count=2`；該夾具因 PowerShell 將單列陣列展開為字串而誤判失敗，未執行分類或刪除。`...-03` 從這筆既有資料繼續，透過實際 ListView 選取、分類 ComboBox 及按鈕將分類改為 TYPO；次數 2 與 first/last seen 均未變，之後單筆刪除落盤為 0 筆。原始分段 snapshot 與 `...-03/result.json` 保留，後段結果為 PASS。這驗證已安裝控制項與真後端，不是實體鍵盤輸入；表單資料以直接 `WM_SETTEXT` 設定。

第一版夾具曾因跨程序使用 `SetWindowTextW`／`GetWindowTextW` 而把快取文字誤認為 Edit 控制項資料；直接 `WM_GETTEXT` 後證明原欄位實際為空。依 [Microsoft SetWindowTextW 文件](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-setwindowtextw) 改用跨程序 `WM_SETTEXT`／`WM_GETTEXT` 後，配對確認即成功，產品程式未修改。原 `current-analysis-ui-management-01` 與 `current-analysis-ui-observe-01` 的失敗及讀回仍保留，不計作產品 RED。

`final-canonical-local-01` 完成所有標準帳戶原生／Doctor 測試，亦通過提升權限的 symlink 分支、61 項 setup log 及 23 項 install readback。它在 `package-install-windows-tests.ps1` 停止，因該測試需於來源的 `windows/build` 建立夾具，而 `C:\LiuKaiSource` 映射為唯讀。這次完整檢查的 FAIL 保留。後續將相同來源逐檔核對 SHA 複製到可寫客體根目錄（`guest-output/final-canonical-source-01.json`），由 `final-canonical-staged-01` 執行原完整入口，於 2026-12-02 12:52:19–13:04:59 UTC 完成，guest exit 0、`release_preflight_passed=true`。包含標準帳戶原生／Doctor、實際 symlink 分支、封裝、卸載與 recovery 契約。`current-source-privacy-evidence-01.json` 核對當時 390 個來源檔案均與工作樹相同；此為該來源快照的完整原生檢查，並非遠端 CI 或其後測試夾具修改的驗收。

## 當前安裝成品的內容分析與匿名診斷隔離

`current-content-host-ordinary-04`／`private-04` 在同一標準帳戶、當前非診斷候選 DLL，以明確的 `IS_TEXT`／`IS_PRIVATE` 欄位各執行 24 次真實 OS SendInput 事件；核對 profile、唯一 DLL 雜湊、每鍵焦點及完整文字後均 PASS。此組 Analysis 開啟、Doctor 關閉；一般欄位的無匹配合成碼 `lkcurqvz` 保存一次，私密欄位合成碼 `lkprvqvz` 不保存，私密案例前後 Analysis snapshot 位元相同（SHA-256 `1f42363f8d33c0518546181eba1960243d8212baa92613186bab5041e5adfe83`）。

由實際設定頁同意開啟 Doctor 後，`ordinary-05`／`private-05` 在雙功能開啟時仍 PASS；一般觀察累計次數為 2，私密案例保持 snapshot 位元相同（SHA-256 `800365c6c5cb229d77efecabfffef1f11fe909c2b8a05b8039b774d34df655ce`）。宿主透過公開 API 為既有合成帳戶啟用已安裝 profile，未更動安裝者身分檢查或機器 COM；這些案例不宣稱涵蓋自然冷切換。先前送鍵前置不成立的 01–03 回合不計作輸入通過或產品失敗。

`current-doctor-privacy-final-03/result.json` 確認從當前已安裝設定頁實際儲存 Doctor ZIP，SHA-256 `b0a213200bc6c4efdc2ea234d6a0c1ea6a58ce24e9daa2815d1630c806733311`，含 445 筆匿名事件及 12,362 筆資源記錄。ZIP 與同帳戶原始 Doctor 紀錄均未找到兩個合成碼或合成錯字對內容；另嚴格 UTF-8 解碼及解析所有 JSON 字串後亦無命中，Analysis 的正向觀察則存在。原 ZIP 前後保留不足的區間仍由預覽明示，不能用於完整效能序列宣稱。

此匯出沿用 `final-02` 建立的同一份固定預覽，`final-03` 只完成其檔名填入與儲存。先前夾具讀取隱藏視窗標題逾時，以及檔名子控制項尚未建立的前置失敗均保留；它們不是產品 RED。另一份舊預覽因人工診斷延遲而過期，原錯誤及正常設定頁停用／再啟用的恢復 PASS 存於 `current-doctor-expired-recovery-01`，恢復期間 Analysis 位元未變。不以新預覽成功抹去該過期紀錄。

當前版本的一小時測試首輪 `current-candidate-one-hour-01` 在送鍵前停止：外層允許合成標準帳戶，內層 runner 仍只接受 WDAGUtilityAccount，回傳 `guest_environment_required`，完成案例數為 0。這是已定位的測試入口契約不一致，不能稱為產品漏字或一小時通過；修正後的同語料驗收另存新結果。

## 2026-12-02 後續原因核對與成品補充驗收

原忙負載程序最終在觀察時段內只完成 10／20 案，已完成案沒有文字錯誤；18:19:59 UTC 經 PID／建立時間／帳戶／命令核對後停止，並確認程序不存在。`final-r1-busy-original-bound-stop.json` 為 STOPPED_PARTIAL，不計作完整忙負載通過，也不抹去原部分結果。

先對驅動等待執行沒有輸入法呼叫的獨立因果對照：原靜態 volatile 純 SpinWait 忙迴圈使第一次明確 GC 等待超過 30 秒；每輪只加入 Thread.Sleep(0) 後，十次 GC／finalizer 等待在 158.843 ms 完成。parent 的 `input_method_loaded=false` 是宣告、未盤點模組，不以該欄位作 DLL 未載入的實測證據。此對照證實負載工具有足以阻擋 GC 的缺陷，不宣稱每次歷史等待均有相同原因。

實際共用類別的固定回歸也取得 RED→GREEN：原迴圈在首個 before_gc 由受控程序 helper 判定 15 秒逾時；只加入讓出點後，同一測試完成十次 GC、正常退出，獨立 500 ms 區間提供 1.008077 核負載，Join 確認執行緒停止。收據為 `busy-load-red-unit-01`／`busy-load-green-unit-01`。單一 BelowNormal 背景執行緒、CPU 資格門檻、語料、速率、輸入 oracle 與 500 µs 門檻均保留，產品 DLL 未改。新單元另以含空白的 WorkDir 重現參數引號缺漏；修正片段後主機及 guest 的相同契約通過。既有五套 oracle／host／process／evidence 套件已由 Doctor P0 間接接入 CI，本次只需新增負載回歸入口。

R1 的普通宿主 06／07 為不同 PID（3132／7148），同一失敗碼次數 3→4，皆核對相同產品 DLL；private 07 前後 snapshot 位元相同，SHA-256 為 `3f9090607aa807b141111c2be97148b08bd97c04b23bfbe2600daa8406d3f9e7`，獨立核對為 `final-r1-two-host-content-independent.json`。正常設定頁停用 Doctor、保持 Analysis 開啟後，ordinary／private 08 再次通過：普通次數 4→5，私密前後位元相同，SHA-256 為 `c7bb418dbfe28276c6fcda27b2acee8d73f8c4831705f5e660f881ce3a849c51`。這完成當前成品的跨程序聚合與 Analysis-only 實測，不替代不同 interactive session 的具名未覆蓋分支。

R1 的兩個原有真正冷選用樣本 `final-r1-first-key-true-cold-winforms-01`／`02` 也通過：起始為 Microsoft 注音，各僅一輪正常 Win+Space，觀察到產品 profile 後執行原 18 個語料鍵事件，完整輸出「中對嘸」、DLL 與冷前置均正確。沒有追加探針、語料補送或重跑；有限樣本不代表所有宿主初始路由均有保證。

Doctor 正常停止後，`final-r1-anonymous-raw-02` 以合成標準帳戶逐檔核對複製前／後 SHA，保存 32 個匿名 JSONL 段。嚴格 UTF-8／JSON 字串掃描 82,712 列，四個合成內容 canary 均無命中，Analysis 正向控制存在。其中 R1 有 67,017 筆事件及 6,896 筆唯一版本 producer 可歸屬資源，舊候選資料未冒稱 R1。整段歷史在預設 10 ms 門檻超過既有 128 個慢窗口上限而被明確拒絕，原因保留於 `final-r1-offline-derived/whole-history-rejection.json`，工具上限未放寬。

改以原 C++ 結果的三個 Doctor ON 固定起訖時段分別分析，門檻與上限不變，正式離線 parser 三段皆通過。各段有且只有一個 KeyDown producer，均保留 770 筆 KeyDown，與外部樣本一致；資源各 151–153 筆，見 `final-r1-doctor-fixed-windows/audit.json`。第一段 EngineAction／SettingsReload p99 為 19／152 µs，RequestEditSession 邊界為 7,816 µs；後者包含宿主／COM 及內部提交，不等同純等待。父子邊界不相加、不同分布 p99 不相減。這將本批長尾定位到 edit-request 邊界，仍不足以歸因 Doctor 開關差異；第一對 500 µs 數值 FAIL 保留。

## 2026-12-02 補充核對（尚非發版驗收）

目前工作樹的 #12 Analysis 字錄 11 案、Store 14 案、backend 四套共 37 案、設定頁 16 案及 Engine Analysis 測試，以及 #13 Doctor 效能契約 9 案、離線摘要 36 案，均在 Windows 使用固定工具鏈通過；`git diff --check` 亦通過。這些是元件／離線測試，不能替代已安裝成品的 GUI、隱私及實際輸入驗收。

另在同一 Windows Sandbox 安裝僅供診斷的 `0.1.3-rc2-focus-diag5`，已核對安裝 DLL SHA-256 `a003f67f23fbf566a0f181bac07c0abb9f2db5885cd8e26686fac33bd34805e9` 與使用者 COM 註冊。一次從微軟注音正常切入、25 ms 間隔的冷 WPF TextBox 測試預期「中對嘸」，實際為「 對嘸」；18 次 SendInput 均送達，產品 profile 與 DLL 已核對。該程序有一次焦點與按鍵文件重置，但重置文件的 `TF_SS_TRANSITORY` 與暫時性父文件計數均為零，因此「WPF 暫時性文件造成重置」假設沒有得到支持。此摘要沒有事件排序，不能斷定重置導致首字缺失。主要的 [#20](https://github.com/hamanpaul/liu-kai/issues/20) 仍是普通 WinForms TextBox 啟用問題；這個 WPF 對照不能代替其驗收，且診斷版不可發行。

## 2026-12-02 RC1 沙盒驗收狀態

固定 `0.1.3-rc1` 安裝包 SHA-256 `a2027851f193321e9935c33504c2ca89c45f70866129df918d57baf0dbbce81f` 已在同一 Windows Sandbox 安裝。七組 Doctor／Analysis 組合各 20 個真實 OS 輸入案例共 140/140 通過；Doctor ON、Analysis ON 的一小時測試為 3636 秒、666 個案例通過。這些結果只證明輸入文字與受控負載，不能代替下述 GUI、隱私與延遲驗收。

已安裝的設定頁在沙盒標準帳戶完成 Analysis 關閉、同意提示拒絕／接受、人工配對拒絕／接受；接受後 `12997 → 12998` 顯示並保存一筆。唯讀觀察 `diagnostics/windows-issues-20261130/guest-output/rc1-analysis-pair01/result.json` 確認相同帳戶、已安裝二進位、配對一筆。其外層 runner 因子程序退出碼讀回為 null 誤報 `NOT_COVERED`，原始收據保留。以 `SetInputScope(IS_DEFAULT)` 的 WinForms 輸入框輸入合成無匹配碼後，宿主文字為空、產品 DLL 已載入，但 Analysis 觀察仍為零；Doctor 匯出只有健康與停用事件，沒有逐鍵資料。**尚未證實該宿主的 TSF 欄位種類為 Ordinary，故不能把此結果判為產品缺陷或正向驗收通過。**已保存的本機沙盒 Doctor ZIP 為 `diagnostics/windows-issues-20261130/guest-output/rc1-analysis-doctor01.zip`。仍須一個已證實 Ordinary 的宿主完成正向事件、敏感欄位負向、固定預覽／匯出及清除驗收。

Microsoft documents that SetInputScope with IS_DEFAULT removes the input-scope association. The earlier WinForms test host used that value, so its zero Analysis rows do not establish a product failure. The follow-up disposable WinForms host explicitly used IS_TEXT (57) before focus and after the control joined the visible form; both calls returned S_OK. In a fresh Sandbox, the pinned 0.1.3-rc1 setup installed successfully under WDAGUtilityAccount (Burn exit 0, DLL and Settings SHA-256 matched). A disposable standard Medium account with SID ending -1000 enabled Analysis through its own consent UI. With the installed product profile active and the pinned DLL loaded, CUA key input `lknoqvzz` plus Space left the field empty; the host capture reported OBSERVED. After GUI refresh, Analysis showed one unmatched observation, and that account's snapshot contained exactly one `OBS\tNO_MATCH\tNO_MATCH_AT_CONFIRMATION\tLIU\tTRADITIONAL\tlknoqvzz...` row. The copied snapshot SHA-256 is `9021d5ef335d2cd8f19e8052659dcd38f251a4020408c729cd915acaa9831e61`, matching `diagnostics/windows-issues-20261130/guest-output/rc1-istext-snapshot.json`; host proof is `guest-output/rc1-analysis-host-istext02/capture-002.json`. The snapshot parent runner reported exit 1 despite its child's one-row receipt; retain that wrapper failure separately and rely on the direct file/hash/GUI evidence rather than calling the wrapper PASS.

The same standard account then used a second visible WinForms host with explicit IS_PRIVATE (61), both SetInputScope calls returning S_OK. The installed product profile and pinned DLL were active in `guest-output/rc1-analysis-host-private01/capture-001.json`. CUA sent only synthetic `lksecqvz` plus Space; after refresh the Analysis GUI still displayed the original single row. Before/after copied snapshot bytes and SHA-256 were identical, with no private canary, as checked against `guest-output/rc1-private-snapshot.json`. The Settings GUI fixed preview showed the ordinary row and no private row. Saving that preview to the disposable account's Desktop produced `guest-output/rc1-analysis-istext-export.tsv`; its receipt `guest-output/rc1-analysis-istext-export.json` reports 132 bytes, one observation, ordinary canary present and private canary absent. The exported bytes and SHA-256 `9021d5ef335d2cd8f19e8052659dcd38f251a4020408c729cd915acaa9831e61` match the source snapshot exactly. This covers one private-scope exclusion case and the fixed-preview/export path, not every sensitive host or the clear path. See https://learn.microsoft.com/en-us/windows/desktop/api/inputscope/nf-inputscope-setinputscope and https://learn.microsoft.com/en-us/windows/win32/api/inputscope/ne-inputscope-inputscope.

A third visible WinForms process in the same disposable standard account independently declared IS_TEXT (57) before and after focus, both S_OK. The installed product profile and pinned DLL were active. CUA entered only synthetic `lknoqyzz` plus Space; `guest-output/rc1-analysis-host-istext03/capture-001.json` reports OBSERVED with empty host text, same account SID, product profile, and pinned DLL SHA-256. After refreshing Settings, its Analysis list showed both `lknoqyzz` and the earlier `lknoqvzz`, each with count one, and reported two total observations across three connected processes. The same account's copied `guest-output/rc1-two-host-snapshot.tsv` contains exactly those two OBS rows and no private canary, with SHA-256 `8791be4afbb1c5c571b78bf832ac4749c313292ad3e90162ee3e447d568a6256` matching `guest-output/rc1-two-host-snapshot.json`. The parent runner reported exit 1 because its child process exit code was not available through that wrapper; the child receipt and copied bytes are independently valid.

The same account then closed and reopened the installed Settings executable without changing the store. `guest-output/rc1-istext-standard-settings9.json` identifies the reopened Settings process and the installed Settings SHA-256. The fresh Analysis page still showed `lknoqyzz` and `lknoqvzz`, count one each, with two observations and Analysis disabled at generation 2. This covers Settings-process restart and persisted readback. A later Sandbox GUI run completed the clear cancellation, confirmation, and readback; see the #12 GUI section below.

2026-12-02 follow-up: the separate `0.1.3-test-20261202-wpfdiag` diagnostic build showed an empty Analysis page under WDAGUtilityAccount and the status `輸入分析寫入端點未受信任`; the clear control was disabled. That account/build state was unsuitable for repeating the earlier standard-account GUI test and does not establish a final-candidate trust defect. The later `analysis-settings-gui-gui1` run had already completed a bounded cancel/confirm/readback on synthetic data. Its source manifest and the current worktree have byte-identical SHA-256 values for `tools/analysis_settings_ui.hpp`, `tools/settings_main.cpp`, `tools/settings_window.hpp`, `analysis_host.hpp`, `analysis_store.hpp`, and `analysis_controller.hpp`; another clear-path GUI run would add no coverage of changed logic.

The diagnostic package was uninstalled in the same Sandbox and returned Windows Installer restart-required code 3010. Only the Sandbox guest was restarted; its VM identity remained `1b16885e-8a6e-44ba-b990-a01b6509b9ed`. After reconnecting, `guest-output/install-normal-after-reboot-20261202-01/result.json` reports the pinned normal candidate setup SHA-256 `6ed7a894c98968cd1b904c2754defacbabd49a2df67f5d9ba53690f35bbf3f66`, Burn exit 0, installed DLL SHA-256 `32e985856288aa2d98add987822b9b8081d6bc4fe5a0fc216f75a0256bc06041`, installed Settings SHA-256 `d16591cc1657c34961699bc6257c9fa2befad876196dd0f264c10f7af440f0fc`, and matching HKCU COM path. This establishes a clean installed candidate for remaining acceptance; it is not a #13 performance or #20 input PASS.

The same installed candidate subsequently completed one fixed RichEdit Doctor OFF/ON comparison in the single Sandbox. Each phase had 770 synchronous KeyDown samples, 260/260 correct text, the same PID and loaded DLL, and verified Doctor control state. The nearest-rank p99 values were 6,494.6/6,526.2 µs, a +31.6 µs increment within the selected 500 µs paired threshold. This is #13 evidence for that specific boundary, not a general end-to-end latency claim. See `docs/windows-input-performance.md` and `guest-output/current-candidate-targeted-rich-pair-01`.

The earlier candidate WinForms run labeled "cold" actually began with the product profile already selected. A new, single true Microsoft Bopomofo → product Win+Space run in a fresh WinForms process (`guest-output/current-candidate-true-cold-winforms-01`) verified that starting profile and transition, sent all 18 key events, and produced the full `中對嘸` on the pinned candidate DLL. Its wrapper's overall `FAIL` comes solely from the subsequent attempt to restore the prior profile: `ActivateProfile(TF_IPPMF_FORSESSION)` returned success but independent readback remained on the product. The input fixture and runner both reported `PASS`; preserve the cleanup failure separately. A second attempt stopped before any input because the same profile preparation returned success without switching from product to Microsoft (`...-02`); its `NOT_COVERED` is not a text failure. Setting Microsoft as the Windows default then launching a new process also began on the product (`...-03`), so its successful warm input is not a second cold PASS. Do not repeat these unqualified controls or infer that #20 is closed from one qualified pass. [Microsoft's `ActivateProfile` documentation](https://learn.microsoft.com/en-us/windows/win32/api/msctf/nf-msctf-itfinputprocessorprofilemgr-activateprofile) defines `TF_IPPMF_FORSESSION` as current-desktop scope, but the Sandbox readback is authoritative for these attempts.

Neon 的一次限縮驗收審查判定 #20 **HOLD**：既有三次冷 WinForms 收據中，失敗回合的第一個 `C` 先進入宿主 `WM_CHAR`，之後輸入法才收到第一個 `TestDown`；這證明按鍵未進 TIP，尚未證明它是宿主 TSF context 未就緒，或是產品啟用競態。單次現行候選 WinForms 通過不構成穩定性證明；現行候選 WPF 立即輸入仍有 FAIL。RichEdit 候選版效能配對雖驗證全文與 DLL，語料不同，不能充作 #20 同語料對照。下一個有辨別力的驗證是在既有宿主送出首鍵前唯讀記錄 TSF focused document／context／view 狀態，將同一候選版的立即輸入與明確就緒輸入比較；在此之前不關閉 issue，也不將獨立的 `AdviseKeyEventSink` 失敗清理修正稱為首鍵問題的根因修復。

A separate read-only Sandbox inventory (`guest-output/analysis-endpoint-readonly-20261202-01.json`) found WDAGUtilityAccount SID ending `-504`, while the only observed Analysis pipe belonged to SID ending `-1000`; one old `0.1.3-rc2` Settings `--doctor-once` process was still running. This supports treating the current GUI as an unsuitable account/build state, but does not by itself identify which endpoint validation condition failed when the GUI was open.

2026-12-02 static check for the earlier WPF `TF_E_NOLOCK` event: `Service::apply_edit` in the current worktree also returns `TF_E_NOLOCK` itself when an existing composition belongs to a different `ITfContext`. The historical Doctor event contains the result code but not the failing branch. Therefore it does not establish that Windows denied the edit lock, nor justify an asynchronous retry of `RequestEditSession`. The diagnostic-only stage build has not reproduced that specific error and does not identify its branch. Keep the WPF failure unresolved until the exact branch is supported by existing or bounded evidence.

2026-12-02 re-read of the frozen #20 three-run lifecycle evidence (`diagnostics/windows-issues-20261130/issue20-lifecycle-v4-results.json`): all three runs had the same activation/sink/focus status fields, zero modifier bits, CapsLock on, and no native recorder drops. Runs 1/2 passed with first TIP TestDown at C+5.4122/C+6.49 ms; run 3 failed with first TestDown at C+33.451 ms, after I was sent at C+28.143 ms. Activation had ended C−12.8607/C−4.9343 ms for the passes and C−6.5599 ms for the failure. A simple fixed "time since ActivateProfile returned" threshold cannot separate pass 2 from failure 3; do not introduce a guessed delay or claim activation timing alone is the root cause. The failure still proves a routing/callback boundary difference in that fixture, not which component caused it.

2026-12-02 current-source canonical check: `run-doctor-tests.ps1 -UseEphemeralTestUser` ran in the existing Windows Sandbox with the pinned `C:\MsysCI\bin` toolchain. The outer `wsb exec` client reached its 600-second timeout without an exit receipt. A subsequent read-only process query found the original parent, standard-user child, and phase-hook compiler no longer running; the phase-hook executable had finished building. The copied standard-user stdout ends with `doctor_standard_user_tests_passed=true`, has 0 `FAIL` lines, and has SHA-256 `39112dee58b2ad4a077e29f8007449bc214c8d61ca7546ce2ae3ccda28001331`; stderr is empty. Preserve this as a standard-user suite PASS, not as a parent-run PASS, because the parent's exit code and its final elevated symlink branch were not captured by this attempt. Raw files: `diagnostics/windows-issues-20261130/guest-output/doctor-canonical-20261202-01.{stdout,stderr}.log` and `doctor-canonical-status-20261202-03.json`.

The missing final elevated `clear-staging-symlink` case was then run exactly once from the compiled executable produced by that same source run. Its separate Sandbox receipt `guest-output/doctor-canonical-symlink-20261202-01.json` reports executable present, exit 0, and `clear-staging native symlink preservation exercised`. The two constituent parts are verified, but the original parent invocation still lacks its own exit receipt; do not relabel it as a one-shot canonical PASS or as #13 end-to-end performance acceptance.

The post-run read-only account inventory `guest-output/doctor-canonical-cleanup-20261202-01.json` reports no remaining `LKDoc_*` test account.

#20 的冷 WinForms 正常選用對照得到「中對嘸」，立即 `ActivateProfile(flags=0)` 對照得到 `c後對嘸`；兩者的選用方法與首鍵時距不同，不能將差異歸因單一機制。被漏掉的首鍵到達 TextBox 前，尚無產品 TIP key callback 的證據；目前沒有可辯護的最小產品修正。#13 的本候選版同條件延遲門檻與最終 Neon 審查仍待完成。上述缺口解決前不標記 #12／#13／#20 完成，也不發 PR。

本文件區分產品啟用契約、模擬按鍵元件測試與 Windows 真實按鍵路由。任一層通過，都不能代替其他層；[#20](https://github.com/hamanpaul/liu-kai/issues/20) 尚未結案。

## 元件與測試程式的契約

`windows/native/tests/run-tsf-activation-contract-tests.ps1` 驗證失敗 HRESULT、同一 manager 重試、成功重複啟用與資源清理。它使用測試擁有的 COM manager，並非 Windows 實際送鍵。

舊直接回呼測試曾依賴「系統拒絕註冊按鍵接收器，產品仍回報成功」；現在由共用 `tsf_test_manager.hpp` 明確持有測試用按鍵接收器，原生 TSF context、edit、compartment 與 UI 仍由 Windows 提供。這些測試驗證引擎、文字提交及資源生命週期，不證明作業系統會將每個鍵送到輸入法。

`run-input-host-tests.ps1` 驗證受控宿主及其安全檢查；`run-input-host-oracle-runner-tests.ps1` 驗證文字判定與 PowerShell 相對路徑。這些純契約測試接入 `run-doctor-p0-tests.ps1` → `run-doctor-tests.ps1` → `test-release.ps1`，由 `windows-installer.yml` 執行。互動輸入案例另在沙盒執行，CI 契約通過不計為互動案例通過。

## 普通 TextBox 的實際輸入

`run-input-sandbox-tests.ps1` 僅允許沙盒使用者，實際測試普通 `System.Windows.Forms.TextBox`，保留控制項、前景、焦點、輸入法 profile、載入 DLL 雜湊、送鍵數與完整文字。

- `default_or_hotkey`：讀回實際 profile；需要時在測試擁有的前景視窗以 Win+Space 切換，最多八次。修飾鍵已按住、焦點不符、選用未成立或送鍵不完整時不輸入測試文字。
- `activate_profile_flags_0`：獨立的程式 API 對照。`ActivateProfile` 回傳值、實際 profile 與輸入框文字分別記錄；不把 API 成功視為文字成功。[Microsoft API 說明](https://learn.microsoft.com/en-us/windows/win32/api/msctf/nf-msctf-itfinputprocessorprofilemgr-activateprofile)
- 基本字串為 `ci`＋空白、`a`＋空白、`oek`＋空白，需完整得到「中對嘸」，九組鍵共 18 次 down/up 事件。輸入法選用的快捷鍵事件另計，不混入文字送鍵數。
- 不先打暖身字、不在失敗後重打、不以 Shift 修正模式後覆寫失敗結果。前置條件缺失與真實文字失敗分開記錄。

2026-11-30 的固定發行版 0.1.2，在乾淨 Windows 11 Sandbox 中正常選用後，20 個新程序全部得到完整文字：十次一般輸入、十次切走再返回。首例由微軟注音透過真實快捷鍵切入，其餘開始時已選用本產品；這不是二十次跨輸入法切換，也不能據此推論所有機器零漏字。沙盒前端畫面擷取異常，字串由實際控制項讀回，視覺繪製尚未覆蓋。

獨立的另一個乾淨沙盒，以同一發行版安裝後僅置換最小啟用失敗清理修正版 DLL，按相同條件亦通過 20/20；首例同樣由微軟注音切入。發行版 DLL SHA-256 為 `c4c84caf9c0650c889224b7173997ed30a9bb530000d6e7acaf48a47eb03e21c`，修正版為 `ac865cefd8f807c9e08a54e34a85062fa6ce4184c6fd9a05b69264bdcabd423d`。後者是隔離修正的測試 DLL，尚非發布的安裝檔。

程式 API 對照曾留下「c後對嘸」及整體按鍵回呼少兩次的被動計數，與已確認的「註冊失敗卻回報成功」是不同情況。該計數不是逐鍵 Doctor 紀錄；尚不能單獨確定首鍵的原生路由邊界。後者有獨立修正前失敗／修正後通過的契約測試；不得用該修正宣稱首字漏失的根因已排除。

兩份舊失敗紀錄中，首 C 分別在 ActivateEnd 後約 5.307／5.493 毫秒送出。這排除「首鍵早於該回呼結束」，不代表原生輸入路由已就緒。`readiness_monotonic_ns` 是相對於測試 stopwatch 的時間，不能直接減去送鍵或 Doctor 的絕對 QPC。

後續同一個隔離修正版 DLL 上，固定原測試程式的一次 API0 控制與新增一次首鍵前唯讀 profile／focus 觀測都得到「中對嘸」及 18 次送鍵。兩次皆經既有前景點擊恢復，首 C 晚於點擊約 264／267 毫秒；舊失敗沒有該點擊，且使用另一份被動診斷 DLL，因此不是單一變因對照。新欄位 `readiness_observation_*_qpc_ns` 與 `pre_first_corpus_observation` 明記絕對 QPC，觀測結果不作新的送鍵門檻；控制本已通過，不能聲稱新增快照修復問題。

另一次沿用既有前景啟動器的被動訊息重播得到完整文字；API 請求時間戳卻證實 TIP 早在請求前約 203.686 毫秒就已啟用，屬於暖啟用。後續只在沙盒暫時選用已啟用的微軟注音，子程序獨立讀回該身分後才呼叫產品 API0，並確認 ActivateEnd 位於同次請求內；這次真正冷切換重現「C後對嘸」，18 次送鍵完整，TIP 被動計數為 16、成功 edit 為 8，沒有 gate／英文／未處理或 edit 失敗計數。首 C 晚於 ActivateEnd 約 5.892 毫秒，送鍵前 profile 與原生焦點均正確。

冷案例的自建 TextBox 在首 C 送出後約 20.908 毫秒收到 `WM_KEYDOWN`、23.192 毫秒收到 `WM_CHAR`；`I` 於 27.190 毫秒送出，其後才觀察到首次組字開始。觀測只保存訊息碼、角色與 QPC，未保存訊息 payload；46 筆紀錄沒有截斷或觀測錯誤。16／18 是整體計數，尚不能單獨識別哪個按鍵缺少 TIP 回呼，也不能將這段排程時間或大寫 C 判作根因。微軟注音前置狀態與診斷 DLL 均已還原；使用者預設輸入法設定未變。

Claude Opus 第五輪對抗否決再加 document／context 快照，因為它無法證明路由判斷當下的狀態。限定為現有被動摘要中的首個 TestDown／KeyDown、既有 key-focus 與 thread-manager 回呼時間，固定三次冷切換、所有結果保留且不補跑；不新增訂閱或 binding getter，不重送首鍵、延後出字、強制焦點或以 sleep 當修正。沒有焦點／binding 事件只代表沒有觀察到該事件，仍不等於原生路由已就緒。

這組固定三次已完成，使用同一私有診斷 DLL 與子程序；三次均獨立確認微軟注音前置身分及 ActivateEnd 位於 API 請求內，修飾鍵皆為零、CapsLock 皆開啟，未補跑或替換結果。前兩次得到「中對嘸」，最後一次重現「C後對嘸」。失敗次的 C 於送出後 22.8785／25.1256 毫秒進入自建 TextBox 的 `WM_KEYDOWN`／`WM_CHAR`；I 於 28.1430 毫秒送出，而該摘要的首個 TestDown／KeyDown 為 33.4510／35.2674 毫秒。key-focus TRUE 早於 C 約 6.8992 毫秒、既有 thread sink 訂閱成功，未觀察到輸入期間的 context push／pop。此證據把失敗分流至該次原生派送與 TIP 回呼的邊界，尚未證明 Windows／宿主／產品的根因，不能只據回呼缺席宣稱產品所有實例均未收到首鍵。

三次之後已停止新增探針；只分析既有 native／生命週期與宿主實作。靜態核對確認 Recorder 是此 DLL 內共用的函式 static，並非每個 Service 各存一份；不能以「另一個 Service 的獨立摘要覆蓋首鍵紀錄」解釋本次差異。每 PID 檔案與發布時機仍不能取代完整 OS trace，兩次通過也不能算修正。每次均還原沙盒原 DLL 與桌面 profile；未在本機安裝。診斷改動經 MAI 實作及 Neon 窄範圍 CLEAR，關閉時的產品邏輯不變、純量測試與編碼邊界通過，均不代表 #20 或整批功能已驗收。這些證據尚未解釋正常 Win+Space 的全部情況，#20 維持未完成。

第六輪對抗後，另完成原計畫正常選用的固定功能驗收，未再增加探針：凍結的正式 0.1.2 非診斷 DLL（SHA-256 `c4c84caf9c0650c889224b7173997ed30a9bb530000d6e7acaf48a47eb03e21c`）在同一沙盒的十個新普通 TextBox 程序，皆獨立確認起始為微軟注音、經正常 Win+Space 觀察到產品 profile 切換，完整輸入「中對嘸」、18 次送鍵及身分 oracle 全部通過。不是十次已選用的暖案例，沒有替換或重試。既有公開宿主及 25 ms timer 不變，未新增延遲或就緒 gate；原有「選用觀測完成至首 C」間距為 6.3649–33.6508 ms，並非熱鍵開始至首鍵的精確時間，也不證明原生路由就緒。測試後原沙盒 DLL 與 profile 已還原。

這十次只驗證上述正式版／宿主／正常選用條件，沒有驗收當前整批功能候選包，不能與私有診斷 DLL 的 API0 失敗直接作單一變因因果推論，也不代表一般失敗率或正常選用百分之百可靠。已知 API0 冷啟用仍未修復；WPF／RichEdit 與重入的原驗收仍待完成，#20 不因正常選用這次通過而關閉。

## 2026-12-02 RC1／RC2 沙盒補驗

RC2 測試包在同一沙盒的普通 WinForms TextBox 中，正常選用、API0、焦點返回、Shift、RichEdit 及 WPF 各一案皆通過真實 OS 送鍵及完整文字核對。API0 的 40 ms 與後續 25 ms 鍵間距兩案，首鍵分別在 `ActivateProfile` 返回後約 316.6／298.1 ms 送出；兩案都經過前景恢復。25 ms 第一次執行被另一量測視窗占住前景，在送鍵前以 `timeout_phase_readiness` 停止，不能算輸入失敗。這些通過案例與歷史 5 ms 左右的漏首鍵案例不是相同宿主時序，不證明 #20 已修。原始收據在 `diagnostics/windows-issues-20261130/guest-output/rc2-winforms-*`，其中 `rc2-winforms-api0-25` 同時保留前置失敗和通過紀錄。

同一 RC2 DLL 的 WPF 25 ms 基本案例，若起始就選用嘸．改，完整得到「中對嘸」；明確先切到微軟注音、由案例以正常 Win+Space 切回時，Doctor OFF 得到「中對九」，Doctor ON 得到「C中對九」。兩個冷案例各送出 18/18 個 OS 事件，測試程式讀回起始微軟注音、切換後產品 profile、前景／焦點及相同 DLL 雜湊；均為真實輸入失敗，不可由暖案例覆蓋。原始資料在 `guest-output/rc2-wpf-immediate-25`、`guest-output/rc2-wpf-cold-25` 與 `guest-output/rc2-wpf-cold-doctor-25`。Doctor ON 後匯出的固定 ZIP `doctor-rc2.zip` 有 35 筆匿名事件、1 個宣告的序列缺口；失敗時窗中只有兩個 KeyDown operation，事件不含 PID，不能獨立核實其歸屬與未記錄按鍵。由於早期回呼可能因 scope 未確認而不記錄，不能從 ZIP 的事件缺席推斷特定按鍵未進 TIP，也不能直接將「九」歸因於字表或引擎。#20 的候選包冷 WPF 路徑仍然失敗，需在同一失敗條件下定位 TSF 回呼、edit 結果與焦點文件變化，才能提出最小產品修正。

同一個 Windows Sandbox 中，安裝的 0.1.3-rc1 DLL（SHA-256 `33eaa21d87068b104448c93b65c2e02610fd71b324699e59c0e5275c8f9642d4`）完成一小時的真實宿主輸入 soak：3636.339 秒、111 輪、666 個 OS 輸入案例全部通過，資源取樣 47,087 筆。此結果只覆蓋該沙盒、固定宿主與按鍵序列；短時私有位元組取樣有回落，尚不能證明長期沒有記憶體洩漏。

一次全新 WPF TextBox 冷選用案例，自微軟注音經正常 Win+Space 切到產品後，18 次送鍵與文字「中對嘸」均通過，且驗證了安裝 DLL 身分；但外層前景監視器在成功聚焦後看到多個可見視窗而回報 FAIL，未保存足以歸屬視窗的證據。因此保留外層失敗，不把這次案例當成完整的 WPF 控制器驗收。

另一組固定順序的全新 WinForms TextBox 對照，正常 Win+Space 路徑得到「中對嘸」，程式 `ActivateProfile(flags=0)` 路徑得到「c後對嘸」；兩路徑各送出 18 次按鍵、確認同一安裝 DLL 與測試前後 profile。API0 首 C 在啟用返回後約 5.259 ms 送出，正常路徑在就緒後約 26.246 ms 送出；順序與間距同時不同，故只可確認「API0 後立即送鍵」這個已測宿主條件會失敗，不能單獨歸因於 API 形式或特定毫秒門檻。兩臂外層監視器均因程序退出競態而回報 FAIL，原始失敗紀錄保留。#20 的一般宿主可靠性與完整候選驗收仍待收尾。

## WPF 失敗分類與後續順序

2026-12-01 補充：原 WPF 結果中的 `COMException E_UNEXPECTED` 發生在 `TextServicesHost.DeactivateThreadManager`／Dispatcher 關閉。共用輔具先對借用的 thread manager 執行 Deactivate，WPF 隨後再次執行；Main 的例外處理又覆寫了已落盤的輸入失敗。該次 sidecar 的 `original_exit_code=1` 證明原測試先已失敗，因此撤回將整個案例分類為啟動失敗的說法。

輔具現在讓 WPF 框架管理其 TSF 清理，已有主結果時把後續例外寫入獨立 sidecar。兩個新增契約先於舊實作失敗，再於修正版通過；同包 43 項契約全部通過。沙盒沿用原 `basic/default_or_hotkey/steady` 案例：微軟注音起始、正常 Win+Space 選用、正確 DLL／profile，18 次 SendInput 全部成功，但最終為 `中對 `，預期為 `中對嘸`；結果為 FAIL。這次清理不呼叫輔具 Deactivate，沒有後續例外 sidecar，原始失敗保留。啟動時的 `host_proof` 不是失敗時焦點證據；略過原生呼叫的 HRESULT 初始值不是新的 API 失敗。

原生 RichEdit 子 HWND 在相同基本案例得到完整 `中對嘸`，並完成原生類別／系統 msftedit／樣式／身分核對；這不替代 WPF、focus 返回、重入或最終整批候選包驗收。WPF 清理／主結果保留的最終差異已完成指定 Neon 限定審查 CLEAR，保留每次結果必須使用新目錄、sidecar 須以 `post_result_phase` 判讀的限制；沒有因此改判 WPF 輸入。Opus 第七輪接受既有證據的靜態分析、否決立即追加 Doctor 探針。先完成 #12／#13 元件後，以同批候選 DLL 在 #13 E2E 保留一次原 WPF Doctor ON 對照；#20 保持 OPEN，不以缺少 Doctor 事件宣稱掉字根因已知。

## 多實例分析與儲存回歸的目前證據

2026-12-01：#12 的四個原始多實例／既有 mapping 失敗案例已在沙盒標準帳戶轉為通過；兩個 mapping 案例實際走到 `ERROR_ACCESS_DENIED` 後採用既有物件的分支，保留原身分與權限判斷。修正了大小檢查誤將同一實體頁內的 `size+1` 視為不同 section 大小的錯誤：wire Storage 固定為 24576 bytes、4096 對齊，既有欄位 offset 不變，短 section 控制改為實際少一頁；header 宣告的邏輯 ABI 大小仍精確核對。

其後同一凍結產品來源通過 transport 9、controller 9、host 5、host integration 14、TSF adoption 11，共五套 48 案。新增的確定性競爭案例讓真正的另一個 queue 在第一個 claim 讀到 FREE 後取得 slot，驗證原 CAS 輸掉後能取得下一格；輔助回呼僅存在於測試宏內，宏關閉的產品預處理輸出已逐 byte 相同。以上未完成真 UI、完整宿主輸入與四類真實 OS 負資格驗證，也不代表 #12 已完成。

#13 的 pending 恢復半初始化問題以同實例公開操作取得 RED；補回未完成的 metadata bootstrap 後，同一案例、完整 21 案、既有儲存／匯出均通過。標準帳戶因 1314 未覆蓋的符號連結保留分支，已用同一份 canonical 二進位在沙盒適當權限補驗通過。另三個追加案例已各自到達預定語意失敗點：staging 修復誤清後來同 HRESULT 的 append 錯誤、pending 完成誤清已可見的 TornTail、TTL 整段刪除中斷後遺失耐久缺段計數。這三項已以完全相同的三案轉為 GREEN，完整 24 案與既有儲存／匯出亦通過；標準帳戶 1314 的符號連結缺口再以同一 canonical 二進位補驗通過。儲存的指定最終審查、事件關聯、冷載入、資源採樣與完整效能驗收仍待完成。

## #12 分析設定 GUI 的沙盒實測

2026-12-01，`analysis-settings-gui-gui1` 在 Windows Sandbox 的可見、非提權標準帳戶視窗完成下列操作，並逐步讀回控制項狀態。證據位於 `diagnostics/windows-issues-20261130/guest-output/analysis-settings-gui-gui1/` 的 `prepare.json`、`observe-*.json` 與 `finish.json`。客體編譯成功；322 檔來源清單 `source-manifest.json` 的 SHA-256 為 `e708f4d6b054832ca2b9c1c8261700091748cd1c1847756d82a0652ce9cf38b4`，測試 `LiuKaiSettings.exe` 為 `104812069839dbd9caac0cb87bfab4b5b4753eee8cf3aaffe947bffca5d5779a`，十份觀測均記錄相同 EXE 雜湊。

- 分析預設關閉；拒絕同意後仍關閉，確認同意後勾選與狀態均切為開啟。
- 合成配對拒絕確認後維持 0 筆，確認後變為 1 筆。
- 固定 TSV 預覽建立後，取消檔案選擇仍保留預覽與配對且未產生匯出檔；再次儲存成功，檔案 SHA-256 與取消前的固定預覽完全一致。
- 拒絕清除維持 1 筆及啟用狀態；確認清除後配對與觀察皆為 0、資料世代由 1 增至 2，分析停用；已另存的 TSV 仍保留。結束後測試程序與臨時帳戶已清理。

遠端鍵盤輸入尚未驗收：配對欄位使用 `SetWindowTextW`／`WM_SETTEXT` 填入合成文字，儲存檔名由客體內 `SendInput` 輸入，不能將這些結果算成遠端鍵盤或中文輸入通過。這次連接程式與觀察筆數始終為 0，證據涵蓋設定 GUI 流程，未替代真實內容事件收集、OS 負資格、完整宿主輸入與整批候選驗收；#12 尚未因此結案。

## #13／#20 冷啟動與重入元件驗證

2026-12-02，先以原程式在 Windows Sandbox 的原生 TSF 測試經過實際斷言重現三類失敗：同一 context 中斷後沿用舊操作 ID、不可用的 `OnTestKeyUp` 留下待配對 ID，以及冷載入事件未寫入。修正後，同一沙盒以凍結來源執行 A–M 十三個 Service 案例與一個 Runtime `DictionaryLoad` 對帳案例，全部通過；其中包含不同 context、重入、Doctor 關閉及 Unknown／Sensitive 控制。這是 TSF 元件回呼測試，不是作業系統實際送鍵。

同批 Runtime／資源案例在沙盒以同一測試來源完成編譯並通過 21/21，stderr 為空；最終 `doctor_host.hpp` 連同 27 個依賴標頭亦通過 MinGW 語法編譯。前者驗證資源採樣、缺值、儲存及事件對帳的元件契約，後者僅驗證編譯。這些結果不能取代 WPF／RichEdit 實際輸入、固定速度與負載矩陣、一小時觀測、真實 OS 權限負例或正式候選安裝／卸載。#12／#13／#20 均不因這些元件結果而結案。

## 同批候選安裝與權限負例

2026-12-02 的單一 Windows Sandbox 建置保留三次不同失敗：第一次在 Settings 編譯時把單一連結選項展成無效命令列；第二次在 PowerShell 5.1 不支援的 `Path.IsPathFullyQualified` 停止；第三次成功產出 EXE，安裝卻因 `package/manifest.json` 以 `EF BB BF` 開頭，嚴格 UTF-8 讀取報 `Invalid JSON primitive: .` 而在部署前退出。最終封裝改寫無 BOM JSON，並於建置階段用安裝端相同的嚴格解析先檢查。第四次診斷候選 `fc-20261202-p3` 成功建置、安裝及獨立註冊讀回；Setup SHA-256 為 `e89d0e0e912299823588076f4d1b973b4c56f2ff9a08159c4009f21c50c6f01d`，註冊 DLL 與 Settings 均和這次建置產物雜湊相同。這是尚未提交的診斷版，不能當成正式 Release 驗收。

#12 的真實 token 測試另以沙盒的一般帳戶完成 mapping、permit、offer/read、Store 保存與重開；elevated、low integrity、AppContainer 三種負資格均在建立 mapping 前拒絕，正控制的 Store 雜湊在負例後不變。另一個登入工作階段在所掃描的 86 個程序中沒有符合「同 SID、medium、非 elevated、非 AppContainer、不同且非零 session」的 token，結果保留為 `NOT_COVERED`（客體結束碼 77），不可用 session 0 或多重負例冒充通過。測試帳戶與 AppContainer profile 均已清理；此測試不是完整宿主送鍵。

同批候選的 Doctor 設定頁實測仍回報「背景端點未受信任」，因此尚未啟用實際收集，也尚未執行與 Doctor 同版的 WPF 對照。原先 WPF「中對 」失敗仍有效，須在修正端點問題後保留並重測。

後續定位到這次端點拒絕是實際 pipe owner 為 Administrators SID，與同一使用者的 token SID 不符；server PID、映像、session、DACL 及 medium label 的讀回均符合原契約。新增 `pipe-explicit-user-owner` 測試在原標頭的 owner 斷言真正失敗；只在 Doctor pipe SDDL 補上已取得的使用者 owner，維持原 ACL 與低完整性拒絕規則，同一測試轉為通過。修正版診斷候選 `fc-20261202-p4` 在沙盒建置、升級安裝與檔案雜湊核對通過；安裝後真實設定頁由「收集未進行」切換並讀回「收集進行中」。這證明端點可在該沙盒帳戶啟用，尚不等於 WPF 同批輸入或完整 Doctor 回歸通過。前三次 WPF 對照皆在送鍵前停止：第一次因診斷腳本誤只接受 `--doctor-collector` 而未接受實際 `--doctor-once`，後兩次因沙盒控制程序與受限排程工作均為 High integrity、不是案例要求的 Medium integrity；三次 `wpf_attempts=0`，不能當作輸入法成敗。

隨後以沙盒臨時標準帳戶完成真正 Doctor 開啟及 WPF 輸入。第一次該帳戶 WPF 前景留在沙盒 Explorer，18 次文字送鍵尚未開始，分類 `NOT_COVERED`。第二次僅由已核對帳戶 SID／session／路徑／雜湊的高權限沙盒控制程序把測試 WPF HWND 設為前景，Doctor 同帳戶收集通過、正常 Win+Space 選用產品、18/18 次 SendInput 被接受；最後文字卻為三個空白，預期「中對嘸」，分類 `FAIL`。同程序 36 筆匿名 Doctor 事件顯示七個 operation 的 `DoEditSession` 已進入，但 `apply_edit()` 每次回傳 `0x80040201`（TF_E_NOLOCK）；`OnKeyDown` 隨後不攔截該鍵。最初送鍵未落在已保存的回呼時間範圍內，Doctor 可能尚未完成連接，匿名事件也沒有鍵值，不能據此判定哪些鍵未進入 TIP。這項跨帳戶啟動的標準使用者視窗與原 WDAG 同帳戶 WPF 失敗條件不同，不能據此宣稱原「中對 」的共同根因。兩次測試的臨時帳戶、設定檔及工作目錄皆已清理，安裝的 p4 診斷候選仍留在沙盒。

同帳戶配對對照第一次先跑 WinForms：真輸入已得到「中對嘸」和 18/18 次 SendInput，但測試後輸入法 profile 還原讀回失敗，下一個 WPF 案例在前置檢查停止。第二次改先跑 WPF：WPF 本身 `PASS/COVERED`，文字「中對嘸」、18/18 次送鍵、24 筆同程序 Doctor 回呼；後跑的 WinForms 亦 `PASS/COVERED` 且文字相同，但 Doctor 收集檔未能對應到該短命程序，故整體診斷結果 `DOCTOR_NO_CALLBACKS` 而非全綠。兩次配對的帳戶、profile、測試檔均清理成功。這些完整保留的通過與失敗證明 WPF／Doctor 行為不穩定；`TF_E_NOLOCK` 是其中一次的直接編輯失敗，尚不能當作每次掉字的唯一原因。後續須採固定案例與完整記錄，不得用重跑通過覆蓋原失敗。

預先固定的 v5／v6／v7 三批各以全新標準帳戶在同一候選 DLL 上依序跑 WPF 與 WinForms，批間沒有更換原始碼或補跑：WPF 功能結果依序為 `FAIL`（三個空白）、`PASS`、`PASS`，三次均送出 18/18 事件；WinForms 三次的原始 fixture 都 `PASS/COVERED`、完整「中對嘸」，但 helper 的 profile 還原或 Doctor 歸屬判定未全綠。v5 WPF Doctor 沒有同程序回呼，不能用它判定編輯失敗點；v6／v7 WPF 有回呼。三批帳戶、設定檔與工作目錄皆移除。這組預先固定結果重現 WPF 的間歇性失敗，且未解決原 WDAG 帳戶的歷史失敗；#20 仍開放。

## Doctor 的用途與限制

[#13](https://github.com/hamanpaul/liu-kai/issues/13) 的效能時間與狀態沿用匿名 Doctor 事件；Windows 未送進 TIP 的鍵無法由 TIP 的 Doctor 紀錄補出。應把宿主送鍵、TIP 回呼、edit 結果與完整文字對照，不能將「沒有 Doctor 事件」直接解讀為引擎掉字。

[#12](https://github.com/hamanpaul/liu-kai/issues/12) 的錯字對與失敗字根包含內容，沿用宿主基礎但保留原議題要求的獨立同意；一般匿名 Doctor 紀錄不能推斷使用者原本想打哪個字。

沙盒自動化的帳戶權限也須核對。2026-11-30 的直接元件測試中，兩項依賴 Doctor mapping 的案例失敗；該執行 token 的預設 owner 為 Administrators，與 token user 不同。以原 `UserSecurity` 建立物件後，實際讀回的 owner 與 token user 不符，`ProcessProducer::ensure()` 回傳 `E_ACCESSDENIED`；收集程序的單一 writer mutex 也受相同 owner 檢查阻擋。

修正僅將兩個具名物件的 owner 明確設為已取得的 token user，保留原 DACL 與嚴格 owner／ACL 檢查。五項真實 API 契約在原沙盒通過，原本失敗的 UI-less 與分析採用案例亦在同一沙盒轉為通過，並完成 Neon 靜態審查。這證明初始化障礙已修復，尚未代表完整 Doctor 功能或安裝檔已完成交付。

完整 P0 在目前桌面帳戶重跑時，曾於 collector 等待事件失敗：該 producer 的 owner 驗證成功、事件寫入一次，但 collector 的 `eventsRead=0`、`queueDropped=1`。其他原生 fixture 結束後，完全相同二進位單次對照通過。原失敗保留；尚未證明與既有收集程序／測試並行有何因果關係，不能以後一次通過覆蓋整體 P0 失敗。發行前仍須完成隔離環境與既有 canonical 檢查。

事件契約修正後，凍結 `phase-foundation-reviewed-v1` 的完整 canonical 標準帳戶驗證已通過 P0、store、runtime、host 與 settings，隨後在 installer 的 `upgrade-enabled-retarget-medium` 停止，並非程序逾時。原始失敗保留；標準帳戶已清理。私有副本僅在原斷言前印出既有八個結果欄位，單次選定案例再次失敗：HRESULT 為 S_OK、disposition 為 StopNotNeeded、helper exit 為未啟動值，same-user／medium integrity 均正確。靜態對照顯示測試 owner 使用 root-derived writer scope，而安裝 preflight 使用無 scope 名稱；Run 值已刪時會誤判沒有 owner。此處須對齊測試隔離名稱，不能放寬安全檢查或把 StopNotNeeded 算成啟動 helper 成功。正式產品仍使用無測試 scope 的 canonical 名稱。這個失敗未修前，完整套件與外層受權限保護的 symlink 補驗都不能標為全綠。

後續已在 `BOSHIAMY_DOCTOR_INSTALLER_TESTING` 路徑讓 launcher 與 preflight 共用同一份 HostOptions 的 writer scope；原 installer 測試檔與斷言未變。原失敗案例及完整十二項 installer 案例各在新的標準帳戶通過，並完成 Neon 窄範圍 CLEAR。未定義 TESTING 的預處理輸出僅差三個已逐一核對的換行，其餘位元完全一致，沒有新增正式產品 scope 介面或改變安全判斷。

同一份凍結 store 測試二進位的原 canonical 特權補驗 `clear-staging-symlink`，另在沙盒適當權限下實際輸出 `clear-staging native symlink preservation exercised` 並成功結束，補足標準帳戶 1314 的具名缺口。以上為分段驗證；當前新增宿主契約仍處於 TDD RED，整批候選與完整 canonical 尚須待實作後重跑，不能合併成當前 CI 已全綠的宣稱。

後續程式核對確認命令列 collector 與正式 runtime 原本使用不同的鎖名，卻可接管相同 producer 佇列；後來接管者更換 epoch 時，先前已接受的舊事件可能被丟棄。這是獨立確認的排他缺口，尚不能反推原失敗程序的確切接管者。兩個入口現在共用既有的 `Global\LiuKaiDoctorWriter-<SID>` 鎖及 runtime 的嚴格 owner／DACL 驗證，保留明確指定 scope 的隔離用途。

`doctor_collector_ownership_tests.cpp` 使用真實跨執行緒取得與交接，驗證雙向排他、釋放後接手、固定鎖名、scope 隔離及拒絕不可信 DACL。沙盒先保留不同鎖名造成的三項失敗，再以共用鎖但舊權限檢查的程式重現 9 通過／1 失敗，最小共用實作修正後同一測試來源為 10 通過／0 失敗。測試只建立全新且由自身持有的測試物件，不修改既有物件權限；此破壞性權限案例僅在隔離測試帳戶執行。

沙盒的 canonical `run-doctor-tests.ps1 -UseEphemeralTestUser` 已在新的標準帳戶通過 collector 讀取事件與上述排他契約。第一次完整執行另停於新 process 測試的冷啟動計時：原 1500 毫秒判定包含 PowerShell 啟動時間。測試改由子程序退出前的 QPC 記號量測至父程序返回，維持原門檻、逾時分類與自然退出斷言；完整修正版仍須以 canonical 結果驗收，不能把個別通過當成整套通過。

後續 canonical 執行已完整通過 P0（含 28 項宿主契約、冷啟動 process 契約與 UI-less 案例），臨時帳戶亦已刪除。整套 Doctor 接著於 `doctor_event_tests.cpp` 編譯停止，原因是本批 #13 測試先引用了尚未實作的五個階段事件；這是未完成項目，不是既有 CI 的無關故障。共用鎖與計時修正已完成 Neon 範圍內審查，未宣稱整套 Doctor 全綠。

上述五個事件代碼與 codec 已補齊；既有 runtime 案例另實際重現「佇列寫入成功，但舊 collector 只接受 1–13 而沒有保存新事件」。最小轉換修正後，同一份沙盒測試保存五筆普通欄位事件並核對 phase、callback source、相同 operation ID 與 64-byte ABI；十筆 Unknown／Sensitive 控制事件均未保存。codec 的新拒收案例亦通過，兩層隱私白名單沒有放寬。Neon 審查僅對這層契約 CLEAR；實際 service timing hooks、冷字表載入與完整效能驗收仍未完成。本機既有 store／export 回歸回傳 0，但 `clear-staging-symlink` 因 Win32 1314 跳過，該必驗分支仍須補驗。

真 Service 的 14–17 階段掛點另以六個元件案例驗證。最初新測試有五個 Settings 名稱未限定的編譯錯誤，以及七個中間組字顯示大小寫預期錯誤；兩者已由 MAI 修正，原始結果保留，不計為功能 RED。相同產品來源在沙盒臨時標準帳戶重新執行，A–D 均完成前置條件後因缺少階段事件而失敗；Unknown／Sensitive 負向與 Doctor OFF／ON／Full 文字等價控制組 E／F 通過，六項皆無逾時。此為真 Service／原生 TSF context 配合測試 key manager 的元件證據，沒有 OS SendInput 或宿主輸入驗收主張；尚未加入產品掛點、冷載入事件或完成整體效能驗收。

14–17 真 Service 掛點的最小產品修正已完成第一輪 GREEN：同一份六案測試及 runner 雜湊完全不變，在沙盒新的標準帳戶六項全數通過，涵蓋持久事件對帳、真 COM HRESULT、同步重入入口 operation、15ms 受控計時、Unknown／Password 零逐鍵事件，以及 OFF／ON／Full 輸入等價。隨後在另一個標準帳戶以相同凍結來源執行原有 activation-contract、test-manager、language-bar 及兩個 UI-less 案例，均通過。這些是元件回歸，未註冊 TIP 或發送 OS 按鍵，不代表完整宿主或效能驗收；指定 Neon 掛點審查經完整快取與呼叫端補充核對後 CLEAR，原兩項依賴省略前提的 P2 已撤回，18 冷字表載入及資源／效能驗收仍未完成。

掛點審查另確認一個既有 operation 關聯缺口：同步重入可改寫 Service 的共用 operation 欄位，使外層 callback 記錄遺失；EditRequest 前發生重入也可能影響原有 edit 記錄的 ID。六案 C 僅驗證新 14／16 的入口 ID，並未驗收這個既有缺口。這不等同輸入文字遺失，仍須在完整 #13 驗收前處理。

多實例分析傳輸另已完成四個真 RED：沙盒標準帳戶的兩個編譯器均成功，inactive-service-teardown、private-ordinary-services、existing-identity-unchanged、existing-wrong-identity 各以原生退出碼 1 觸發具名斷言；後兩案均實際觀察 ERROR_ACCESS_DENIED 後採用既有 mapping 的分支。帳戶為 medium、非 elevated、非 AppContainer、session 1，已清理。這是 C1–C6 修正的前置失敗證據，產品隔離尚未修正。

原 RichEdit／WPF adapter 的 41 項契約及兩個編譯器通過；WPF 啟動／最終焦點分離與 RichEdit DLL 釋放順序已完成 Neon 窄範圍 CLEAR。其後首輪真宿主執行在 RichEdit 送鍵前因 host_proof_rejected 停止，按鍵數為零、WPF 未執行；實際 GetClassName 為 WindowsForms10.RICHEDIT50W.app.0.34f5582_r6_ad1，系統 msftedit.dll 與 SES_USECTF 讀回正確。一次不 Show／聚焦／選用 IME／送鍵的輔具 metadata 檢查確認 RealGetWindowClassW 也回同一包裝名稱；未放寬名稱判斷，改以原生子視窗建構修正輔具仍在實作，未宣稱輸入法故障或 #20 已修。
## #20 WPF edit-session evidence already captured

The existing Sandbox failures `guest-output/wpf-p6-wdag-direct-v2`, `wpf-p7-wdag-direct-v1`, and `wpf-p8-wdag-direct-v1` narrow one WPF path without another diagnostic build. In p6, `DoEditSession` reported a valid write session (`write_hr=0`, `write=1`), but the first failing stage was `SetText` (`stage=5`, `0x80040201`). The recorded routes were `commit_existing` (2) and `update_existing` (5): both use the active composition's range. In p7, that range's `GetContext` succeeded and its COM identity differed from the edit context (`range_identity=2`). In p8, the two contexts also belonged to different document managers (`doc_identity=2`). The corresponding fixture results were all `FAIL`; these are not passing retries.

This shows an old-composition/context-cookie boundary error for those failed writes, rather than a dictionary lookup failure. Microsoft's [GetStart documentation](https://learn.microsoft.com/en-us/windows/win32/api/msctf/nf-msctf-itfcontext-getstart) defines `TF_E_NOLOCK` as an invalid edit cookie; [RequestEditSession](https://learn.microsoft.com/en-us/windows/win32/api/msctf/nf-msctf-itfcontext-requesteditsession) supplies that cookie for the requested context. The current source now retires a composition that belongs to a different key context before requesting the next edit, and its `apply_edit` guard rejects any remaining mismatch. The p6–p8 logs therefore explain a prior failure path, not the later `focus-diag5` cold WPF failure. Any fix must preserve the full-text oracle and rerun the original cold WPF case; a passing warm or delayed case does not clear #20.

The current uncommitted worktree was built as test-only WiX candidate `0.1.3-test-20261202` (MSI 70.1.13) and upgraded in the existing Sandbox. The installed DLL SHA-256 is `32e985856288aa2d98add987822b9b8081d6bc4fe5a0fc216f75a0256bc06041`; HKCU COM registration points to that file. Burn returned 3010, so this is not a no-restart installation result. On this exact DLL, one normal Win+Space WinForms 25 ms corpus and one `ActivateProfile(flags=0)` WinForms 25 ms corpus each passed 18/18 OS events and produced `中對嘸`. In the same Sandbox, the predetermined normal Win+Space WPF immediate 25 ms corpus failed after 18/18 events: actual `中對九`, expected `中對嘸`. Raw receipts are `guest-output/current-candidate-20261202-01-upgrade`, `...-winforms-cold-25`, `...-winforms-api0-25`, and `...-wpf-cold-25`. The WinForms pass does not reproduce the historical immediate ~5 ms activation miss; the WPF failure prevents a broad no-drop claim. No retry was used to replace the WPF FAIL.

The frozen original `normal-selection-v9` WinForms API0 fixture was then run once against the same installed DLL without changing its binary or selection flow; it also produced `中對嘸` with 18/18 OS events (`guest-output/current-candidate-20261202-01-winforms-api0-original`). That frozen fixture does not record the activation-return-to-first-key QPC interval, so its pass cannot establish that it reproduced the historical 5.3–5.5 ms failure window. The older failures remain authoritative evidence; #20 remains open.

2026-12-02 scope check for #20: the issue accepts either reliable first/repeated WinForms input or a verified host condition explaining the difference, with WPF/RichEdit comparison retained. The existing three-run WinForms lifecycle series includes one cold `ActivateProfile(flags=0)` failure where the first `C` reached the TextBox character path before any TIP key callback, while profile, focus, key-sink advice, and all 18 SendInput events were verified. This establishes a host routing boundary for that failure; it does not prove that every original R70/70.1.1 observation has the same cause. Do not claim a product fix for a key that the TIP never received.

A single test-only build from the current source SHA-256 `450a5e8dcb76c01093085a14bbe655fbb7eeb54b3b605b49aab5e11666554ad9` enabled only `LIUKAI_TSF_EDIT_STAGE_DIAGNOSTICS` and produced DLL SHA-256 `4db12d5bf035f384fd9ec858475c2eeda9e28dadea456b8645b843d8830f8735`. Its WiX 70.1.14 upgrade passed file and HKCU COM hash checks in the existing Sandbox (Burn 3010). One predetermined WPF cold 25 ms corpus then failed with actual ` 對嘸` versus expected `中對嘸`, despite 18/18 SendInput events and the expected DLL. No `LiuKaiTsfEditStage-*.log` was found in the caller or WDAGUtilityAccount local temp and Windows temp; the stage logger only writes on failed `apply_edit`, so this absence does not identify which earlier callback or routing step lost the first syllable. Receipts are `guest-output/wpf-edit-stage-20261202-02-upgrade` and `guest-output/wpf-edit-stage-20261202-02-wpf-cold-25`. This diagnostic package is not a release candidate and must not be used for #13 timing acceptance. Stop this WPF diagnostic branch until a bounded test can distinguish first-key routing from an edit failure without another package loop.

The test fixture now samples the current UI thread's TSF focused document, context, view, and view window immediately before its first `SendInput`. This does not change the installed DLL. Against the installed candidate DLL above, a same-source WPF 25 ms immediate run failed with ` 對嘸` after 18/18 events; the first-key snapshot had a manager, document, context, and view, but `GetWnd` returned a null window, so the view did not match the focused editor. With the existing 250 ms stable focused-view gate, the paired WPF run passed `中對嘸` after 18/18 events, and its first-key view window matched the editor. The raw receipts are `guest-output/current-candidate-first-key-probe-wpf-immediate-01` and `...-wpf-ready-01`. The snapshot adds roughly 0.1–0.2 ms before sending, so it may alter very narrow races; the observed failed immediate run still occurred with the probe present. This is a verified WPF host-readiness condition, not evidence that the TIP lost an already delivered key.

Two additional Microsoft Bopomofo → product Win+Space true-cold WinForms runs against the same installed DLL both passed `中對嘸`, 18/18 events, and profile restoration. Their first-key TSF view windows matched the focused TextBox; receipts are `guest-output/current-candidate-first-key-probe-true-cold-winforms-01` and `...-02`. These runs waited roughly 459 ms after activation and therefore do not cover the historical 5 ms window.

The frozen foreground-parent launch pattern was then reused with the current candidate and the new test-only first-key snapshot. Ten predeclared genuine Microsoft Bopomofo → product `ActivateProfile(flags=0)` cold child processes ran with 5.503–18.678 ms activation-return-to-first-key gaps; three were within 8 ms. All ten returned the exact `中對嘸`, 18/18 OS events, the expected candidate DLL hash, and a TSF view window matching the focused TextBox. Their Microsoft starting profile and profile restoration were checked. Receipts are `guest-output/current-candidate-first-key-lifecycle-01` through `...-10`. A same-corpus RichEdit 25 ms comparison on the same DLL also passed `中對嘸` and 18/18 events with a matching first-key focused view (`guest-output/current-candidate-first-key-probe-richedit-01`). Together with the WPF immediate/ready pair, this is a bounded current-candidate host matrix; it does not retroactively identify the missing focused-view state of the frozen WinForms miss or prove a zero failure rate in all hosts.
