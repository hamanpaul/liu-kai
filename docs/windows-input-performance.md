# Windows 輸入速度與負載驗證

Windows 的匿名 Doctor 記錄與宿主實際輸入結果分開判讀。Doctor 可以量測輸入法已收到的事件、各階段耗時與程序資源；若 Windows 沒有把某個鍵送進輸入法，Doctor 無法憑空還原該鍵。實際文字以宿主控制項讀回值為準。

## 最終固定來源的六組比較

基線為 `main@0a1a239`／產品 0.1.2，候選為 `0.1.3-test-20261202-r1`（MSI 70.1.15）。在同一 Windows 11 26100 沙盒、同一標準測試帳戶，以相同來源／編譯器／EXE、256 字語料與 768 組呼叫逐組執行六個預定 cohort，各六 phase、三對 OFF／ON；36 phase 的完整文字均通過。Doctor 比較時 Analysis 固定 OFF；Analysis 比較時 Doctor 固定 ON。每 phase 前後另以新 Settings 程序讀 UI 和持久控制狀態，核對實際 DLL／宿主身分。

| 條件 | 三對 ON−OFF KeyDown p99（µs） | OFF 跨輪幅度（µs） | 最大 wall 差 |
| --- | --- | --- | --- |
| 基線 Doctor，idle | -468.8／+441.0／+152.7 | 382.6 | 0.165% |
| 基線 Doctor，受控 busy | -0.6／+363.3／-46.2 | 246.2 | 0.250% |
| R1 Doctor，idle | -93.0／-1445.5／+163.2 | 1386.2 | 0.205% |
| R1 Doctor，受控 busy | -287.8／+31.7／-19.1 | 471.7 | 0.125% |
| R1 Analysis，idle | -473.4／-393.7／+133.7 | 617.1 | 0.165% |
| R1 Analysis，受控 busy | +78.2／-10.0／+117.0 | 56.3 | 0.125% |

18 對均通過原定 500 µs 增量、5% wall 差及實際派送間距資格。原始分布、樣本數、每輪負載、配對間隔及收據 SHA-256 見 [固定比較數據](windows-input-fixed-pairs-2026-12-02.json)。同步工具 EXE SHA-256 為 `3e9f4d03ad48fc497c056038dd9c5432d1d716ca471a473a55818315cd5d1d40`；來源／verifier hash 亦在數據檔中。每個 busy phase 的兩個 BelowNormal 工作程序均有真實 CPU 活動、達到原 0.5 核資格並正常退出，實測合計約 2 核；沙盒配置 4 GiB／24 logical CPU，這不等同整機滿載。

跨版本相同 mode／負載的實際間距亦通過既有可比資格，wall 差為 -0.208% 至 +0.373%。絕對 p99 及 OFF 跨輪波動完整公開；500 µs 是記錄開關增量門檻，不是跨版本每個 p99 的等價界線，負增量也不能證明因果上的加速。R1 Doctor idle 第一對曾在送鍵前遇到焦點前置失敗：未啟動 phase 5 子程序、最後請求仍為 4 的證據保留，僅繼續同一宿主尚未送出的 phase 5，未重跑 OFF；因此該對相隔 914,085 ms，不能作為精確的因果效能比較。其餘原生失敗沒有被覆寫或挑選。

Analysis busy 的第一個宿主未取得 TSF manager／context，尚無 request 或原生語料即回 `NOT_COVERED`；一次正常選用流程也未使其就緒，原宿主正常關閉且目錄／hash 全部保留。只允許一次同 EXE 的新宿主初始化；新宿主起初不在前景、尚無 DLL，恢復其自有控制項焦點後，原程式自行讀回 manager／context／profile／DLL 就緒，才開始第一組原生量測。六個 phase 均在這一個已就緒 PID 完成，不混用宿主、不重跑任何已執行語料。兩次啟動的前置失敗仍具名保留，不能由量測通過宣稱首次初始化已修復。

這組驗收限定於同步 TSF API 與直接派送間距，`PASS_SYNCHRONOUS_BOUNDARY` 不涵蓋 OS 路由或畫面 paint。真正 OS 輸入另由同一 R1 的 idle／busy 各 20 案及一小時 732 案全文 oracle 證明；全文讀回輪詢上界與 paint 分開。較早工具、舊版 FAIL、未知歷史根因及未測宿主仍保留在下列紀錄，不以後來 PASS 消除。

## 較早 R1 工具的歷史觀察

2026-12-02 的 `0.1.3-test-20261202-r1`／MSI `70.1.15` DLL SHA-256 為 `d83e1dee68fd056d9eac8e34770b041c902d480cd83cfee7b8c43f4b81e77275`。以下資料都屬同一產品 DLL；後續只改了測試工具的讀回計時及負載執行緒讓出點，未重建產品來取代失敗結果。原始檔位於私人的 `diagnostics/windows-issues-20261130/guest-output`，公開紀錄列出具名收據與限制，不包含輸入內容或私人診斷。

| 項目 | 結果及範圍 | 原始證據 |
| --- | --- | --- |
| Doctor OFF／ON | 三對同步 KeyDown p99 增量 −536.1／+435.5／−135.0 µs；每 phase 770 筆、260 字全文相符 | `final-r1-contiguous-doctor-pairs.json` |
| Analysis OFF／ON，Doctor 固定 ON | 三對增量 +197.8／+293.2／−281.3 µs，同一同步邊界及完整文字 | `final-r1-analysis-keydown-pairs.json` |
| 真 OS 輸入，idle | 20／20；全文讀回輪詢上界 62.612–192.495 ms | `final-r1-readback-matrix-idle-independent.json` |
| 真 OS 輸入，受控 busy | 20／20；每案負載 0.994–1.023 CPU 核心；讀回上界 63.887–190.687 ms | `final-r1-readback-fixed-matrix-busy-independent.json` |
| 一小時文字與資源 | 3603.919 秒、122 輪／732 案，三宿主、20／40 ms 六條件各 122 案 | `final-r1-one-hour-02/soak-result.json` |

同步三對沿用 p99 增量 500 µs、wall 差 5% 的原門檻；Doctor 三對的 wall 差均小於 0.21%。兩個摘要的 `numeric_result=PASS` 與 `acceptance=NOT_COVERED` 同時保留：它們只量 TSF 同步呼叫，不能單獨證明 OS 路由、出字或繪製延遲。讀回測試在最後 key-up 與成功取得完整預期文字之間量 QPC，屬輪詢觀測上界；不是逐鍵 paint 延遲。實際鍵間距由每鍵 QPC 重算，不以設定的 20／40／80 ms 代替。

第一批 R1 Doctor 三對曾有 +1230.4 µs 的 FAIL（`final-r1-doctor-keydown-pairs.json`），OFF 跨輪幅度 1845.4 µs，原檔保留。之後預先限定一次六 phase 連續執行，避免在配對中插入其他工作；沒有修改輸入、分析器或門檻。原先有一對相隔 545,737 ms，這不足以證明失敗成因，因此不將新 PASS 宣稱為歷史 FAIL 已被因果解釋。

原 busy 驅動另有可獨立重現的 GC 等待缺陷：純 SpinWait 使固定 GC 測試逾時，只加入 `Thread.Sleep(0)` 後同一測試通過。MAI 修正共用測試類別，Neon 複審 CLEAR，原單一 BelowNormal 忙執行緒與 0.5 核資格門檻不變。舊矩陣的 10／20 部分結果以 `STOPPED_PARTIAL` 保留；新矩陣才是完整忙負載通過。此修正沒有變動輸入法。

同一小時長駐程序首末十分鐘 private memory 中位數：ctfmon 5.977→6.023 MiB，收集程序 4.988→5.344 MiB；handles 各為 532→526、150→150。每案重開的 fixture 不能用來排除單一宿主的長期洩漏。WPF 測試有 focused-view-ready 前置，歷史立即送鍵失敗仍保留；Terminal／WSL、主機安裝及畫面 paint 不在此批沙盒量測內。

R1 固定 Doctor ON 三個時間窗亦以原離線 parser 通過，KeyDown 各 770 筆、資源各 151–153 筆；首窗 EngineAction／SettingsReload p99 19／152 µs，EditRequest 邊界 7816 µs。巢狀階段不相加、不同分布 p99 不相減，不能把 RequestEditSession 邊界直接當作純等待或 Doctor 開銷。整段歷史超過既有慢窗口上限的拒絕結果另保留，未放寬 parser 限制。

完整時序、先前版本與未涵蓋分支見 [驗證紀錄](windows-input-reliability-validation.md)。下方較早候選結果保留為歷史，不取代本節對 R1 的判定。

## 離線摘要

在 repo 根目錄執行：

```powershell
python scripts/analyze-windows-input-performance.py C:\path\to\doctor.zip > C:\path\to\summary.json
```

也可將 `events-v1.jsonl` 當第一個參數，並以 `--performance C:\path\to\performance.jsonl` 指定同次匯出的資源檔。工具固定驗證 schema、大小、ZIP 白名單、CRC、序號與時間順序；壞資料會失敗，不會當成零事件成功。輸出保留各 phase 的樣本數 N、nearest-rank p50／p95／p99／max、result、明示缺段與 drop，以及慢事件前後 250 ms 的事件和資源上下文。

`cpuDelta100ns` 是單一 producer 在採樣區間的 CPU 時間差，不是整機 CPU 百分比。`privateBytes` 與 `workingSetBytes` 是採樣值；missing bit 對應的零只是欄位占位，不是量測到零。不同 phase 的 p99 不能相加成端到端延遲；事件缺段、scope／focus／epoch 切換須在比較前檢查。

## 宿主基準的判定

基準在同一份 Windows Sandbox 安裝檔及 DLL 上，逐次執行且保存每次原始 receipt。每次需核對宿主種類、實際 profile、前景與焦點、唯一載入的 DLL 雜湊、每個 SendInput 結果、實際鍵間距及控制項最終全文；任何一項不符都保留為 FAIL 或 NOT_COVERED，不重送鍵覆蓋結果。矩陣要求每案原始 runner／fixture JSON 存在、fixture 文字與 DLL 雜湊相符，並能從完整、嚴格遞增的按鍵起點導出實際間距。跨輪延遲只配對相同宿主、語料、設定鍵間距與負載的案例；以基線或關閉記錄的那一輪為參照，實際鍵間距的中位數差須不超過 5 ms 或參照中位數的 10%（取較大者），nearest-rank p95 差須不超過 10 ms 或參照 p95 的 20%（取較大者）。不符時標為 `NOT_COMPARABLE` 並保留兩輪原始結果，文字正確性仍分別報告。這是比較資格，不是輸入法延遲的絕對門檻。

沙盒中可用 `windows/native/tests/run-input-performance-matrix.ps1` 執行固定 20 案。它先以既有宿主契約編譯測試程式一次，接著串行執行 WinForms、原生 RichEdit 與 WPF 的基本中文、11 字母英文、同音、單次注音、Shift 切英文；每個宿主使用 40 ms 設定並另跑 20 ms 基本輸入，RichEdit 補 80 ms，WinForms 補一次切走再返回。`-LoadProfile busy` 會在該輪期間啟用一個沙盒內低優先順序的忙執行緒，結束時停止。每案記錄 guest CPU 使用率與測試工作程序平均占用的 CPU 核心數；busy 案若連 0.5 核心的明確活動都未達到，該輪不會 PASS。`idle` 只表示未啟用自建負載，guest CPU 仍需與配對輪比較。每案保留原始 runner／fixture JSON；總表保存每個 `SendInput` 鍵起點相減的實際間距。若任何案例或證據檢查失敗，總表也失敗，原始結果不會被重跑取代。

WPF 六案使用 `focused_view_ready` 模式：宿主的焦點、前景與 profile 就緒後，等待 TSF focused document、top context 及 view 對應的 HWND 與身分連續 250 ms 穩定，再送鍵。其餘十四案維持立即送鍵模式。WPF 的等待樣本與時間保存在 fixture receipt；原本立即模式的冷啟用 FAIL 仍單獨保留，不能用就緒模式的 PASS 覆蓋。

例如在已安裝且已核對 DLL 的沙盒中，先以既有的 `guest-settings-state-receipt-v1.ps1` 獨立讀回目前 Doctor／Analysis 設定，保留它的原始 `result.json`，再執行一輪。此 observer 會以新 Settings 程序讀回兩頁 UI，並核對同帳戶持久控制檔；必須得到 `liukai-settings-state-receipt-v1`、`outcome=PASS` 與 `matches_expected=true`。矩陣使用同一帳戶及 session，且該帳戶需能讀寫 `C:\LiuKaiOutput` 映射；實際收據的 `expected_doctor`／`expected_analysis` 必須與下面的參數一致。

```powershell
& C:\LiuKaiSource\windows\native\tests\run-input-performance-matrix.ps1 `
  -SourceRoot C:\LiuKaiSource -PacketRoot C:\LiuKaiPacket `
  -OutputRoot C:\LiuKaiOutput\candidate-doctor-on-idle `
  -ExpectedDllSha256 '<已安裝 DLL 的 64 位小寫 SHA-256>' `
  -ConditionLabel candidate-doctor-on `
  -StateReceipt C:\LiuKaiOutput\candidate-state\result.json `
  -ExpectedDoctorEnabled $true -ExpectedAnalysisEnabled $false `
  -LoadProfile idle
```

這個入口在矩陣開始與結束時核對原 observer 的 schema、成功結果、預期布林值、兩頁新程序 UI 讀回、持久控制標頭、Settings SHA、帳戶及 session，並核對收據 bytes 未變。每案前後只重讀同帳戶的 Doctor 與 Analysis 即時控制標頭，確認目前開關及健康狀態；已安裝 DLL 的雜湊另由每案真宿主 runner 核對。入口不自行切換設定；每輪前後仍須另以新 Settings 程序確認 live 狀態及安裝身分。邊界檢查不構成連續監看，若開關在兩次檢查之間關閉又開啟，仍可能未被觀察。缺少每輪前後的獨立證據時，OFF／ON 比較不得判為通過。沙盒的正常選用與冷切換依每案 profile 收據判讀，不以案例名稱推定為冷啟用。

對照組在相同宿主、語料、鍵間距及負載下成對測：基線 Doctor 關／開、候選 Doctor 關／開，以及候選 Analysis 關／開。完整 80／40／20 ms 速度階梯只在固定 RichEdit 宿主跑；其他宿主保留 40 ms 語料與 20 ms 基本輸入。所謂慢窗口與 Doctor 的 500 µs 增量門檻，都只比較同一事件邊界及有完整樣本的對照。宿主送鍵至全文可讀與同步 TSF 耗時分開記錄，不以程式設定的 timer 間距代替實際時間。

一小時串行輸入與資源趨勢是發版前的長期觀察；既有資料的合成單元測試與元件測試不能替代這個實機沙盒觀察。基準結果會另附來源、安裝檔及 DLL 雜湊、沙盒資源、負載、各回合原始 receipt 與缺口。`diagnostics/windows-issues-20261130/guest-output/standard-analysis-std3-matrix-*` 已有七組條件、每組 20 案的沙盒收據，全數 PASS，且每組只有一個相同的產品 DLL 雜湊。離線唯讀核對的實際送鍵間距中位數依序落在 47.26–47.38 ms；idle 的平均 guest CPU 約 6.0–6.2%，busy 約 13.6–14.0%，busy 各案自建負載至少 1.253 CPU 核心。這只說明該矩陣的文字與負載資格；候選 Doctor ON＋Analysis ON 的 idle 20 案及完整同邊界開銷驗收仍有缺口，不能把送鍵間距當成出字延遲。

2026-12-02 在另一個安裝相同 RC1 DLL 的沙盒，固定 RichEdit 宿主完成 `diagnostics/windows-issues-20261130/guest-output/rc1-keydown-idle-v3` 的三對 Doctor OFF／ON。每輪 770 筆同步 KeyDown、文字正確、相同 PID／DLL，配對總耗時差均小於 0.4%。三對 p99 增量為 **+1,046.0／−1,212.7／−895.2 µs**；OFF 三輪 p99 本身相差 710.1 µs。離線分析器的 `numeric_result=FAIL`、`acceptance=NOT_COVERED` 均保留，不用兩個負增量抵銷第一對超過 500 µs 的結果。這些樣本顯示背景變動足以影響 p99，尚不能把第一對差異歸因為 Doctor；它只量同步 `ITfKeystrokeMgr::KeyDown`，未包含逐鍵實際送鍵間距、busy 負載與 Doctor queue／事件範圍。第一次前置檢查因 Doctor OFF 控制檔不存在而 `NOT_COVERED`，第二次因 PowerShell 用預設編碼讀 UTF-8 中文 JSON 而 `NOT_COVERED`；兩次均在送鍵前停止且原收據保留，第三批僅修正私人測試工具的編碼讀取後才完成六輪。

同批 Doctor ON 原始檔已另存於 `diagnostics/windows-issues-20261130/guest-output/rc1-keydown-doctor-records`，並用 repo 離線摘要器解析。三個 ON 時窗各有 770 筆 KeyDown、770 筆 EditRequest／EditApplied、770 筆 EngineAction 與 CandidatePublish；三個 OFF 時窗沒有這些 Doctor 事件。全部原始事件共 17,036 筆、五個 producer／epoch 串流，序號缺口、宣告缺段及 drop 各為 0；資源檔有 6,385 筆、九個串流，序號缺口為 0。ON 事件合併後的 p99：KeyDown 7,807 µs、EditRequest 7,003 µs、EditApplied 3,016 µs、EngineAction 34 µs、CandidatePublish 3,729 µs、SettingsReload 496 µs。這些巢狀階段不可相加；較慢的樣本主要落在編輯要求與候選發佈路徑，不能由此斷定 Doctor 增加了多少時間。離線摘要中的 `textReadable` 與 `paint` 均為 `notMeasured`，因此本批仍不構成端到端速度驗收。

針對熱路徑另查到，每個可處理按鍵原本都重新讀取、解析設定檔並同步語言列。候選修正以檔案身分、時間與大小判斷設定是否變更，未變更時略過完整讀檔與語言列同步；設定變更、刪除後重建及暫時讀取失敗後重試都有測試。沙盒中把略過條件刻意停用的測試副本會在重複按鍵斷言失敗（`guest-output/rc1-settings-reload-red01/receipt.json`）；正常候選的焦點測試與完整 TSF activation diagnostics 套件通過（`guest-output/rc1-settings-reload-focused01/receipt.json`、`guest-output/rc1-settings-reload-test04-receipt.json`）。外部程式若以完全相同的檔案身分、大小與時間戳就地覆寫設定，也可能無法被辨識；產品本身的設定儲存採原子替換。

RC2 測試安裝包（`diagnostics/wix-rc2-20261202-01`）在同一沙盒、同一標準帳戶及固定 RichEdit 宿主完成一對 Doctor OFF／ON：兩輪各有 770 筆同步 KeyDown 樣本，文字完整性與前後獨立設定狀態核對均通過，Analysis 均維持關閉。原始收據在 `diagnostics/windows-issues-20261130/guest-output/rc2-keydown-pair1`。OFF／ON 的 nearest-rank p99 分別為 7,462.8／6,948.7 µs，這一對增量為 −514.1 µs，符合本對的 500 µs 增量門檻。這是單一 idle 配對，不能取代基線三對、候選 Analysis 三對、busy 負載與端到端出字延遲驗收；RC1 三對中的 +1,046.0 µs 失敗仍保留。RC2 升級時 Burn／MSI 套用成功，但因舊 DLL 待重新開機刪除而回傳 3010；沙盒未重開，這次安裝不能記為無重啟完成。

正式候選 `0.1.3-test-20261202` 已於同一沙盒重開後安裝，Burn 回傳 0；安裝 DLL SHA-256 為 `32e985856288aa2d98add987822b9b8081d6bc4fe5a0fc216f75a0256bc06041`。固定 RichEdit 宿主在相同 PID 6424、相同 DLL、相同語料與 idle 條件下完成一對 Doctor OFF／ON，各有 770 筆同步 KeyDown 樣本、260/260 字元全文相符、零呼叫失敗，兩輪 Doctor 控制標頭在開始與結束時均符合預期；ON 另由已安裝設定頁確認實際收集中。原始檔在 `diagnostics/windows-issues-20261130/guest-output/current-candidate-targeted-rich-pair-01`，開關 UI 收據在 `.../current-candidate-targeted-doctor-enable-01/result.json`。nearest-rank p50 為 4,629.6／4,546.9 µs，p95 為 5,753.8／5,842.9 µs，p99 為 **6,494.6／6,526.2 µs**，本對 p99 增量 **+31.6 µs**；總耗時 37,953／37,813 ms。這是候選版的一組固定宿主、同步 KeyDown 邊界的開關比較；未量到宿主繪製、端到端可讀文字延遲或 busy 條件，不能擴張成所有輸入情境的效能結論。

同一 RC2 的 Doctor ZIP 真實匯出暴露離線分析器檔名契約錯誤：產品固定輸出 `doctor/performance-v1.jsonl`，分析器原先只接受 `doctor/performance.jsonl`，因此先前實際匯出會被拒絕。MAI Code 2 MAX 在同一測試先得 RED、改成固定產品檔名後 GREEN；分析器測試模組 36 項通過，白名單沒有接受舊別名。修正後對 `diagnostics/windows-issues-20261130/guest-output/rc2-wpf-cold-doctor-25/doctor-rc2.zip` 的唯讀解析成功：35 筆匿名事件、1 個事件序列缺口、1,689 筆資源樣本且資源序列無缺口。這份 ZIP 包含失敗 WPF 冷輸入時窗，但事件不含 PID 與原始鍵值，也未保證未知 scope 的早期逐鍵事件；不可用來證明未記錄的鍵沒有到達 TIP。

## 較早候選的改善排序與回歸門檻（歷史）

1. **先守住實際文字完整性與可量測邊界。** #20 的冷啟用仍有真實缺字案例，不能用 Doctor 回呼數或 SendInput 成功掩蓋。三宿主的候選版矩陣須保持完整文字與 DLL／profile／焦點身分一致；發生缺字即保留 FAIL，不以重試覆蓋。宿主全文可讀與畫面繪製仍分開報告。
2. **優先定位 edit session 與候選發布長尾。** RC1 Doctor ON 的 KeyDown p99 為 7,807 µs，其中 EditRequest、CandidatePublish 各有 7,003、3,729 µs 的 p99，而 EngineAction 為 34 µs。這些階段可能重疊，不相加，也不將候選發布直接判為唯一根因。先以同宿主／同語料／同負載的事件 ID 關聯最慢窗口，再決定是否改動 COM 或 UI 路徑；單憑 EngineAction 的低分布不做字典重構。
3. **量化記錄開關的增量。** 固定 RichEdit 的同一同步 KeyDown 邊界以 p99 增量 500 µs、文字全等及相同宿主／DLL 作為本次 Doctor 開關配對門檻。候選版的一對為 +31.6 µs，符合此門檻；RC1 三對之一 +1,046.0 µs 的歷史失敗仍保留，不能推論所有宿主都沒有 Doctor 開銷。Analysis 開關與 busy 負載、逐鍵實際送鍵間距、端到端可讀文字及繪製延遲仍是具名缺口；不以更多重複的固定 RichEdit 配對掩蓋這些未量到的邊界。任何前置身分不合格的配對列 `NOT_COMPARABLE`，不算通過。

## 一小時沙盒輸入與資源觀察

同一候選版安裝並核對 DLL 後，使用上述矩陣產生的 `prebuilt` 目錄，再啟動獨立的觀察程序。它不會安裝、切換 Doctor／Analysis 或修改輸入法設定。每回合串行執行 WinForms、RichEdit、WPF 的基本真實輸入，各用 20 ms 與 40 ms；WPF 使用上述 focused view 就緒模式。每案的 runner／fixture 原始 JSON 保存在各自目錄，不會以重試結果覆蓋。每 250 ms 輪詢同 session 測試程序、fixture、`ctfmon` 與設定程式的 private bytes、working set、handle count，附 PID、session 與程序啟動時間，供同一程序的趨勢判讀。每案必須至少取得一次 runner 與一次 fixture 資源樣本；缺樣本時不會 PASS。

在沙盒內執行；`<hash>` 須是已安裝 DLL 的 64 位小寫 SHA-256，且先確認矩陣的 `prebuilt` 契約收據屬於同一份來源：

```powershell
& C:\LiuKaiSource\windows\native\tests\run-input-soak.ps1 -Action Start `
  -SourceRoot C:\LiuKaiSource -PacketRoot C:\LiuKaiPacket `
  -PrebuiltDirectory C:\LiuKaiOutput\candidate-doctor-on-idle\prebuilt `
  -OutputRoot C:\LiuKaiOutput\candidate-soak-on `
  -ExpectedDllSha256 '<hash>' -DurationSeconds 3600 `
  -StateReceipt C:\LiuKaiOutput\candidate-state\result.json `
  -ExpectedDoctorEnabled $true -ExpectedAnalysisEnabled $false

& C:\LiuKaiSource\windows\native\tests\run-input-soak.ps1 -Action Status `
  -OutputRoot C:\LiuKaiOutput\candidate-soak-on
```

`Start` 會在沙盒內啟動獨立背景程序並立即回傳；可由 `sandbox-control.py exec` 的每次 600 秒上限分次呼叫 `Status`，直到 `soak-result.json` 的 `outcome` 為 `PASS`、`FAIL`、`STOPPED` 或 `NOT_COVERED`。需要中止時呼叫 `-Action Stop` 並持續查 `Status`；它會在當前案例結束後停止，不會強制結束其他程式。`cases.jsonl` 記錄每案原始 receipt 路徑及資源樣本數，`resources.jsonl` 保留各次資源採樣；`soak-result.json` 提供心跳、工作負載起點與經過秒數、已完成回合與案例及錯誤。一小時計時從 DLL／契約／完整狀態預檢完成後才開始；每案邊界只核對同帳戶的即時控制標頭，結束時再完整核對狀態收據。工作程序消失而結果仍是 `RUNNING` 時，`Status` 顯示 `CRASHED`。少於一小時的試跑只會得到 `NOT_COVERED`，不構成發版驗收。可在本機執行 `-Action SelfTest` 檢查收據拒絕漏字與時長判定；該測試不會啟動沙盒或送鍵。

每案 fixture 會重新啟動，因此這份資料能觀察重複啟用／輸入的資源趨勢與持續存在的程序，不能單憑不同 PID 的記憶體數值證明或排除同一宿主程序內的長期洩漏。`PASS` 表示一小時輸入與每案最低資源採樣覆蓋；記憶體／handle 成長及容量是否可接受，仍須先固定判定方法後分析原始趨勢，不能以 `PASS` 代替。正式判定仍需對照 Doctor／Analysis 的獨立 live OFF／ON 狀態證據、負載條件與完整矩陣；觀察程序不代替這些驗證。

## Windows Terminal 與 WSL 真實宿主

[#13](https://github.com/hamanpaul/liu-kai/issues/13) 的最後缺口：用已發布的安裝檔，在真正的 Windows Terminal 裡可重複地量測 PowerShell 分頁與 WSL 分頁的輸入效能與文字正確性，並能做長時間的記憶體與資源觀測。

### 怎麼觸發

`.github/workflows/windows-terminal-hosts.yml` 在 GitHub 代管的 `windows-latest` 執行：

- **手動**（`workflow_dispatch`）：`tag` 為要測的 Windows 發行標籤，留空表示最新的 `windows-v*`；`minutes` 為長跑分鐘數，預設 `0` 只跑短測，上限 330。`minutes` 大於 0 時只跑長跑，不含短測，才能放進 GitHub 單次工作 360 分鐘的上限；單次執行必須連續，不把兩次拼成一次。
- **pull_request**：只在此 workflow、`windows/native/tests/run-terminal-hosts.ps1`、`terminal_hosts_*` 輔助程式或 `scripts/windows-terminal-hosts.py` 變更時，跑短測。

安裝檔以該發行附的 `SHA256SUMS.txt` 驗證；Windows Terminal 1.25.3551.0 與 Alpine minirootfs 3.22.1 固定版本並固定 SHA-256。結果（`summary.json`、每個宿主與間隔的 Doctor ZIP、`resources.csv`）上傳為 artifact。量測腳本開頭檢查 `GITHUB_ACTIONS` 與 `RUNNER_ENVIRONMENT=github-hosted`，不符就拒絕執行，避免在個人電腦安裝輸入法或送鍵。

### 量什麼

短測的宿主共四個：Terminal 的 PowerShell 分頁、Terminal 的 WSL 分頁、記事本（#13 指定的比較對象），以及宣告為一般欄位的文字框（`terminal_hosts_textbox.cs`，欄位種類為 `IS_ALPHANUMERIC_HALFWIDTH`），作為延遲對照。執行機是 Windows Server，數字不能和上文沙盒的舊數字直接相比，所以對照組是必要的。

- 每個宿主各測 100 ms 與 30 ms 兩種按鍵間隔，每種 1,080 次按鍵（至少 1,000 個 keyDown，讓 p99 有足夠樣本）。
- 宿主讀回的全文與預期逐字比對，任何一字不同即失敗。
- 每個宿主與間隔的 Doctor 資料先清除再測、測完分開匯出，以 `scripts/analyze-windows-input-performance.py` 驗證並摘要（`scripts/windows-terminal-hosts.py` 只做彙整與判定）。Doctor 匯出沒有 keyDown、序列缺漏、宣告缺段或丟筆時明確失敗，不當成零延遲。
- 依 Doctor 的 `producerId`，每個程序的前 10 個 keyDown 列為「啟動段」逐筆列出耗時，其餘再算 p50／p95／p99／最大值。Terminal 第一個分頁的前幾鍵曾出現 26243、554、9650、27314、29056 µs，之後最大 2128 µs，所以只切第一鍵不夠。
- 記事本沒有宣告欄位種類，Doctor 不留每鍵資料：只驗全文正確，摘要標明沒有延遲資料。

長跑在同一個 Terminal 程序內連續進行：每分鐘輸入一小批並逐字比對；每分鐘記錄 WindowsTerminal、ctfmon 與 Doctor 收集程序（`LiuKaiSettings`）的 private bytes、handles、累計 CPU 時間成 `resources.csv`，結束時列出首末十分鐘中位數。Doctor 記錄上限 32 MiB，所以只匯出最後 900 秒。任何程序中途消失、pid 改變或取樣不連續都記錄並失敗。

短測與長跑都有門檻，超過即失敗，摘要 JSON 會帶出門檻與實測值：

- **延遲（短測，只套用有延遲資料的宿主，逐宿主逐間隔判定）**：啟動段以外的 p99 不得超過 10,000 µs；啟動段任一筆不得超過 100,000 µs。剛好等於門檻算通過。沒有啟動段以外的樣本不算通過。
- **資源成長（長跑，逐程序判定 private bytes 與 handles，不含累計 CPU 秒）**：每小時成長 =（最後 10 分鐘的中位數 − 從第 T／2（取整）分鐘起 10 分鐘的中位數）÷（(T − 10 − T／2（取整）)／60），T 是實際取樣分鐘數。private bytes 不得超過每小時 1 MiB（1,048,576 bytes），handles 不得超過每小時 20 個；剛好等於門檻算通過，下降不算失敗。只用後半段是因為前段是暖機，首末相減會把暖機當成成長。
- **未評估**：T 小於 120 分鐘時整段多半還在暖機，不評估成長；摘要的 `growth` 以 `status: notEvaluated` 與原因明說，不代表通過，整體結果仍依其他檢查決定。取樣不連續、程序消失或 pid 改變時同樣不計算成長，原有的失敗照舊。

### 邊界

- 按鍵由 `SendInput` 產生，不是實體鍵盤。
- 不量畫面 paint；Doctor 的 keyDown 是同步 TSF 回呼耗時，不是出字延遲。
- WSL 是 WSL1（Alpine），不是 WSL2。
- 執行機為 Windows Server，且為共用的虛擬機，背景變動可能影響 p99。
- Terminal 需在 `settings.json` 設 `defaultInputScope` 為 `alphanumericHalfWidth`，Doctor 才會記錄每鍵資料；預設的 Terminal 欄位種類不會留下每鍵資料。
- 輸入法以一般完整性等級執行（Doctor 收集程式只接受該身分），由 `terminal_hosts_medium.cpp` 啟動。

### 數據

條件：發行標籤 `windows-v0.2.1`、GitHub 代管執行機映像 `windows-2025-vs2026` 版本 `20261213.340.1`（Microsoft Windows Server 2025）、2027-01-02。

#### 短測

執行編號 53193377081；單位 µs；「啟動段最大」是每個程序前 10 個 keyDown 的最大值，p50 之後各欄只含其餘 keyDown，也就是 `summary.json` 的 `rest`。

| 宿主 | 間隔 ms | 全文 | keyDown 筆數 | 啟動段最大 | p50 | p95 | p99 | 最大 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| wt-powershell | 100 | 相符 | 1,086 | 37,187 | 1,573 | 2,029 | 2,198 | 3,512 |
| wt-powershell | 30 | 相符 | 1,086 | 7,886 | 1,507 | 2,043 | 2,210 | 2,619 |
| wt-wsl | 100 | 相符 | 1,086 | 7,896 | 1,741 | 2,783 | 3,295 | 5,616 |
| wt-wsl | 30 | 相符 | 1,086 | 11,704 | 2,200 | 3,288 | 3,786 | 7,341 |
| notepad | 100 與 30 | 相符 | 沒有延遲資料 | — | — | — | — | — |
| textbox | 100 | 相符 | 1,080 | 11,477 | 1,878 | 2,567 | 2,891 | 5,729 |
| textbox | 30 | 相符 | 1,080 | 9,340 | 1,356 | 2,540 | 4,489 | 6,372 |

啟動段逐筆（依宿主@間隔）：

- wt-powershell@100 [37187, 427, 4519, 20005, 35127, 561, 1896, 579, 2416, 2422]
- wt-powershell@30 [7886, 482, 2059, 1596, 1717, 438, 2288, 546, 1858, 1538]
- wt-wsl@100 [7896, 442, 1998, 1841, 1849, 523, 2182, 481, 1910, 1634]
- wt-wsl@30 [11704, 613, 2601, 2621, 2682, 796, 2618, 690, 2316, 2091]
- textbox@100 [11477, 800, 2342, 4431, 2055, 499, 2287, 622, 2197, 1950]
- textbox@30 [9340, 455, 2053, 1531, 1558, 583, 1913, 473, 2261, 1684]

#### 各階段

同一次短測，以 `scripts/analyze-windows-input-performance.py` 離線分析各 Doctor ZIP；單位 µs，格式 p50／p99／最大。這裡的 keyDown 含啟動段，所以 p99 和上表不同。階段互相包含，不可相加。

| 宿主@間隔 | keyDown | candidatePublish | editRequest | candidateUpdate | settingsReload | engineAction |
| --- | --- | --- | --- | --- | --- | --- |
| wt-powershell@100 | 1,574／2,337／37,187 | 1,393／2,026／36,864 | 152／557／945 | 103／148／241 | 108／169／195 | 9／29／66 |
| wt-powershell@30 | 1,513／2,231／7,886 | 1,352／1,960／7,609 | 132／588／822 | 84／141／214 | 75／133／180 | 7／19／60 |
| wt-wsl@100 | 1,741／3,359／7,896 | 1,527／2,934／7,615 | 181／963／3,155 | 109／210／364 | 80／186／282 | 9／31／770 |
| wt-wsl@30 | 2,212／3,791／11,704 | 1,995／3,453／11,377 | 186／1,096／1,550 | 116／285／638 | 73／197／375 | 10／54／251 |
| textbox@100 | 1,885／2,935／11,477 | 1,611／2,609／11,063 | 268／822／1,471 | 153／273／1,417 | 67／136／178 | 9／19／95 |
| textbox@30 | 1,357／4,588／9,340 | 1,164／3,156／9,057 | 208／1,786／2,996 | 108／1,831／2,874 | 63／134／365 | 7／16／43 |

#### 長跑

執行編號 53193396133；連續 330 分鐘、330 批、6,600 字全部相符，三個程序都沒有中斷或更換 pid。

| 程序 | 指標 | 首十分鐘中位數 | 末十分鐘中位數 | 後半段每小時成長 |
| --- | --- | --- | --- | --- |
| WindowsTerminal | private bytes | 21.21 MiB | 22.36 MiB | 0.16 MiB |
| WindowsTerminal | handles | 699.5 | 689 | -0.77 |
| WindowsTerminal | 累計 CPU 秒 | 18.90 | 1,513.18 | 全程平均約 7.8%（以單一核心計） |
| ctfmon | private bytes | 6.68 MiB | 7.54 MiB | 0 |
| ctfmon | handles | 462.5 | 486 | 0 |
| ctfmon | 累計 CPU 秒 | 0.15 | 0.19 | 約 0% |
| LiuKaiSettings | private bytes | 1.83 MiB | 2.25 MiB | 0 |
| LiuKaiSettings | handles | 187 | 186 | 0 |
| LiuKaiSettings | 累計 CPU 秒 | 0.73 | 55.73 | 全程平均約 0.3% |

暖機：ctfmon 在第 10 分鐘後持平；LiuKaiSettings 約第 110 分鐘後持平；WindowsTerminal 的 private bytes 到結束仍緩慢線性上升。

長跑最後 15 分鐘的按鍵耗時（離線分析 `doctor-long-tail.zip`，不是 workflow 的判定項目；892 筆 keyDown）：p50 1,289、p95 1,685、p99 1,796、最大 1,848 µs，沒有比短測慢。該 ZIP 的事件缺段與丟筆都是 0；manifest 的 `sequenceGap` 92,429 是記錄到達 32 MiB 上限後淘汰的舊記錄（`docs/doctor.md` 已說明缺漏數包含淘汰），不是漏記。

#### 記憶體成長對照

為了判斷 WindowsTerminal 記憶體成長的來源，另做了對照量測。條件：GitHub 代管的 Windows Server 執行機，Windows Terminal 1.25.3551.0，windows-v0.2.1；按鍵間隔 30 ms，每分鐘 20 行，60 分鐘共 1,200 行。扣掉前 10 分鐘，對「行數－private bytes」做線性迴歸，下表為每行成長的 bytes，± 為斜率標準誤。每組只做一次。量測用的對照模式在臨時分支執行，沒有併入 main。

| 組別 | 每行成長（bytes） |
| --- | --- |
| liu-kai 打中文、開 Doctor | 2,117±40 |
| liu-kai 打中文、不開 Doctor | 2,063±36 |
| 微軟注音打中文 | 3,486±110 |
| liu-kai 已載入、英數模式打英數 | 491±21 |
| 沒有安裝 liu-kai、直接送出中文字 | 482±20 |
| 沒有安裝 liu-kai、打英數 | 586±24 |
| liu-kai 在文字框宿主打中文（宿主是文字框，不是 Terminal） | −12±7 |

打中文的各組每行都是 20 個中文字，英數組每行 60 個字元。微軟注音組每行都組出 20 字，其中固定一字選成「妳」，其餘各組全文逐字相符。

來源：微軟注音組為[執行 53263863410](https://github.com/hamanpaul/liu-kai/actions/runs/53263863410)，其餘六組為[執行 53257315805](https://github.com/hamanpaul/liu-kai/actions/runs/53257315805)。另有較早一次 150 分鐘、每分鐘 10 行的量測（[執行 53240431832](https://github.com/hamanpaul/liu-kai/actions/runs/53240431832)），同樣算法得到 liu-kai 開 Doctor 打中文 2,167±16、沒有安裝 liu-kai 打英數 576±9，和上表接近。

可以得到的判讀：

- 成長主要跟輸入行數有關。依據是每分鐘 10 行與 20 行兩次量測的每行成長幾乎相同（2,167 與 2,117、576 與 586）；若主要跟時間有關，兩者應該相差約一倍。只看上表無法分開行數、按鍵數與時間，因為各組的輸入速度固定。
- 開不開 Doctor 看不出差別。
- 只載入輸入法而不組字時，和沒有安裝時相近。
- 在 Terminal 裡組字才明顯增加；微軟注音也一樣而且更多，所以不是 liu-kai 特有。
- liu-kai 在文字框組字沒有成長。

上述 330 分鐘長跑每分鐘只有 1 行，用同樣算法是每行 3,655±34 bytes，比對照組高，表示另有一小部分跟時間或按鍵間隔（該次 100 ms）有關，原因沒有拆開量測。所以每小時成長會隨輸入量改變；上節長跑表的「每小時 0.16 MiB」是那個輸入量下的數字，門檻也是以每分鐘 1 行訂的。

限制：

- 七組對照各只有一次（開 Doctor 打中文、沒有安裝打英數這兩組另有較早一次可比較）。
- 微軟注音組沒有設定 Terminal 的 defaultInputScope，和其他組不同。
- 沒有取得配置的呼叫來源，只能確定與組字有關，不能指出是哪個元件配置的。

#### 結論

- **瓶頸**：按鍵耗時大部分是候選窗發布（candidatePublish）；查字（engineAction）p50 約 0.01 ms。最慢的 37 ms 出現在第一個 Terminal 程序的第一鍵，同樣落在候選窗發布。
- **改善順序**：先是候選窗第一次建立與發布，其次 editRequest；不需要為了速度動字典。
- **門檻依據**：延遲 p99 目前最差 4,489 µs，10 ms 約為 30 ms 最短按鍵間隔的三分之一；啟動段目前最差 37,187 µs。成長門檻約為目前最差值的數倍。樣本只有少數幾次共用虛擬機的執行，門檻是防止退步的警戒線，不是使用者體感的保證。
- **WindowsTerminal 記憶體**：在 330 分鐘內緩慢上升、沒有收斂。後來的對照量測（見上節「記憶體成長對照」）顯示，成長主要跟輸入行數有關，而且在 Terminal 裡組字才明顯增加；微軟注音也一樣而且更多，所以不是 liu-kai 特有。這不能證明是 Windows Terminal 的缺陷或洩漏，也不能證明 liu-kai 沒有任何洩漏；因為沒有取得配置的呼叫來源，只能確定與組字有關，不能指出是哪個元件配置的。每小時成長量會隨輸入量改變，「每小時 0.16 MiB」只是每分鐘 1 行下的數字。
- **未涵蓋**：沒有涵蓋連續 8 小時，因為 GitHub 代管執行機單次工作上限是 360 分鐘。
