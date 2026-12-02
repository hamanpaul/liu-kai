# Windows 輸入可靠性 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans task-by-task. 本任務使用者指定 Copilot MAI Code 2 MAX 實作、agy Neon review；不得換模型或默默縮小驗收。

**Goal:** 完成 Windows issue12、13、20 的剩餘功能與根因修正，單一 Sandbox 通過實際測試後 push PR、CI 綠及 GitHub review 修正後 merge。

**Architecture:** 先建立可證偽的真實宿主基線，再作 TSF 根因最小修正。分析內容有獨立同意／有界store／控制barrier，與既有 Doctor 匿名資料共用每使用者宿主的必要基礎；效能沿用既有事件與collector，補少量階段、typed資源／慢窗口與離線摘要。三議題共用測試corpus／身分核對／完整文字oracle。

**Tech Stack:** C++17/Win32/TSF、現有 MinGW toolchain、PowerShell 5/7、.NET Framework WinForms/WPF test fixtures、Python 3.11摘要／契約測試、WiX既有封裝、Windows Sandbox。

**Design:** `openspec/changes/windows-input-reliability/design.md`。2026-11-30 Claude Opus前三輪原計畫已CLEAR；第四輪針對多個TSF實例共用分析mapping提出C1–C6必要修正，本文已納入Task4，尚須實作與驗證。八輪上限未用滿、不追加湊輪。計畫審查通過不代表產品或驗收完成。已取得三份subagent唯讀分析；主分支基線為0a1a2395a5cdb16cc4c74f873dfbcf0d24441f8d。Windows host已原生讀回10.0.26300；歷史26100差異保留，guest仍須獨立核對。

**目前優先序：** 先追#20；#12／#13保留既有工作，先沿用Doctor收證據，不另外建立診斷框架。尚無有效producer／事件時不宣稱已收到Doctor輸入紀錄。正常選用的測試必須核對實際profile，不能假設一次Win+Space必然選到目標；選到其他配置、送鍵數為零或無可讀畫面，分別列為前置未成立或畫面未覆蓋，不能計入通過率。

**第五輪 Opus 對抗（#20 新證據）：** 真正 MS→產品 API0 冷切換已重現首字異常；先前一次 PASS 由請求時間戳確認為已啟用的暖案例。停止以額外 context getter 推斷路由就緒，改為擴充既有私有 scalar 摘要的回呼進入時間，固定 N=3 且全數保留、不替換失敗或非冷前置案例。先靜態確認 DocOFF 仍有既有 thread sink，記錄原有訂閱完成狀態，不新增 Advise／getter。僅觀察 key focus 與 thread manager 的既有回呼、首個 TestDown／KeyDown；不可將 aggregate callback 數當成逐鍵契約，或把沒有事件視為一般 binding 就緒。N 次後停止新增探針，只作已到達分支的 native／生命週期分析；任何分支均不自動關閉 #20，原 C1–C6 與 #13 待辦不變。完整計畫仍未 CLEAR。

**第六輪 Opus 對抗（有限功能驗收）：** 固定三次已得兩次通過、一次首鍵 native 派送早於共享 TIP 回呼；這是定位，不能稱為已解釋宿主差異或修復根因。停止新增診斷探針，僅回到原計畫正常 Windows 選用的功能驗收：既有公開宿主／oracle、凍結的非診斷產品 DLL、原本 25 ms timer，不加等待或新的就緒門檻；預先固定最多十次真正 MS→產品的普通 TextBox 冷選用，首個非 PASS／前置失敗即停止，不替換或延長。每次由子程序獨立確認起始微軟注音及正常熱鍵切換，記錄原有選用觀測至首鍵的 QPC 間距；該間距不是熱鍵開始時間或路由就緒保證。通過仍不把已知 API0 殘留排除於議題，WPF／RichEdit 的原驗收、#12／#13 和最終候選包仍須完成，#20 不自動關閉。十次結果不作一般失敗率或置信度宣稱。

## 執行與證據規則

### 第七輪對抗後的執行順序（2026-12-01）

Opus 第七輪接受只分析既有 #20 證據，否決在量測元件尚未完成時追加 Doctor 探針。先完成 #12 多 Service 傳輸與 #13 collector／Store／事件關聯，再以同一批候選 DLL 在 #13 E2E 中執行一次原 WPF 案例的 Doctor ON 對照；不改輸入、選用、焦點或完整文字 oracle，不以它取代 #20 原驗收。這是剩餘工作的順序調整，沒有縮減三張 issue 的交付範圍。

原 WPF 的 E_UNEXPECTED 已由堆疊確認發生於關閉：輔具先停用借用的 thread manager，WPF 框架關閉時再次停用，且外層例外覆寫了先前結果。輔具修正以兩個語意 RED／GREEN 契約驗證 WPF 自管 TSF 清理及主結果不可覆寫，43 項契約通過。正常選用的原案例再次得到 `中對 ` 而非 `中對嘸`，18 次 SendInput 均成功；清理正常、失敗原檔保留。這是實際輸入失敗，不能再稱啟動失敗或判作通過；首鍵 API0 殘留及 WPF 根因仍未知，#20 保持 OPEN。送鍵成功不能證明 TIP 收到各鍵，啟動期焦點快照也不能證明失敗時失焦。

- 在既有 isolated worktree `E:/agent-work/Liu-Kai/liu-kai-android-analysis`、分支`feature/12-13-20-windows-input`工作，不改main；所有私有輸出在`E:/agent-work/Liu-Kai/diagnostics/windows-issues-20261130`。
- 本機只做原生build／純fixture；註冊、安裝、故障及真宿主試驗只在一個4GiB Sandbox。WSL、Android模擬器與主機IME不動。啟動前讀Win可用RAM、D/E空間及現有VM；Windows≥30GiB、D≥120WindowsGiB。不要把保留WSL變成自動關WSL。
- 實作者每次只完成指定任務、輸出改檔／RED／GREEN真exit code／限制；不得自行push、開PR、改coverage門檻、吞失敗或安裝主機IME。Root獨立執行必要測試並核對字串及artifact identity。
- 每個產品修正：先凍結語意RED，實作，GREEN，Neon review；真finding先補對應RED／控制案例再修，修完重review。reviewer只讀且不寫產品。
- 純fixture／直接TSF呼叫／真OS按鍵／畫面繪製是不同證據；不能互相冒稱。缺prerequisite是NOT_COVERED而非PASS。
- 共用原規格已配置的coverage gate不降低；Task1先盤點Windows CI實際指令與原生coverage能力，不發明不存在的C++100% gate或把Android受接受範圍當成Windows新豁免。實際coverage／未強制OS分支具名列出。

## Task 1: 凍結 current baseline 和一個可重跑宿主套件

**Files:** Create `windows/native/tests/input_host_fixture.cs`, `input_rich_host_fixture.cpp`, `input_host_oracle_tests.cpp`, `run-input-host-tests.ps1`; Modify `windows/native/test-release.ps1` and workflow only for CI-safe pure/helper tests. Windows Sandbox runner在`windows/native/tests/run-input-sandbox-tests.ps1`，不得在CI自動啟動VM。

- [ ] **Step 1: Pure oracle RED.** 用合成expected=`對嘸中abc`，actual為少字、重字、同長換序，各必須非PASS；錯DLL、錯profile、未focus、發送數不完整同樣拒絕。不是只比較length或drop。先凍結產品與測試git diff、輸出原失敗。

```cpp
CHECK(!accept_run(expected, L"對中嘸abc", identity_ok));
CHECK(!accept_run(expected, expected, identity_wrong_dll));
CHECK(accept_run(expected, expected, identity_ok));
```

- [ ] **Step 2: 最小oracle與fixture實作。** WinForms普通TextBox不可換RichTextBox；同包WPF/RichEdit。每run唯一ID與output根目錄，測試限定自己建立前景視窗及合成內容。主WinForms不CoCreate/Activate ThreadMgr、CreateDocumentMgr/CreateContext/AssociateFocus、自建ITextStore、直接sink/KeystrokeMgr或IMessageFilter人工dispatch。只UI-thread TF_GetThreadMgr讀既有manager；S_OK+null明記不fallback。保持ImeMode預設Inherit、不ImmSetOpenStatus或暖身字。profile正常選擇或ActivateProfile flags=0；SendInput發送down/up及scan code、monotonic發送時間，禁止WM_CHAR/貼上/直接寫Text替代。從真控制項讀完整text，等待只針對外部focus/profile就緒，不等首次輸入成功才算開始。明確失敗原因、真focus／thread／TIP／DLL／ImeMode收據，輸出UTF-8 JSON。不作全域hook或擷取使用者窗口。
- [ ] **Step 3: 凍結baseline。** 用main@0a1a2395a5cdb16cc4c74f873dfbcf0d24441f8d同工具鏈build，凍結EXE/source/DLL與hash；正式0.1.2另外作來源核對，不偷換成R70/70.1.1。串行三個新Sandbox重新安裝，各保留真正安裝後首次；另跑20個新程序與focus/TIP返回並記baseline失敗率。Doctor OFF是文字控制，ON只另取診斷。得到`ci `或空白保留raw結果及匿名advice/edit/mode/focus；無法重現才對照歷史版、必要時加入R70→70.1.1升級，但獨立標註。先盤點既有CI/coverage實際gates，無工具不能當成通過。
- [ ] **Step 4: Verify/review。** 每run記`profile_entry=default_or_hotkey`或`activateprofile_flags0`，讀TF_GetThreadMgr在ActivateProfile前／後結果（不用該API時明記not-called）；三次安裝後首次保持同一正常入口，兩類入口失敗率不得混算。純oracle故障mutation全拒絕；三宿主baseline實際結果保留，禁止先把未知失敗寫成根因。Neon review是否繞過真OS路由。

Run (ToolchainBin使用已驗hash的本機既有toolchain)：
`powershell.exe -NoProfile -File windows/native/tests/run-input-host-tests.ps1 -ToolchainBin <verified-bin> -WorkDir <unique-evidence-dir>`。
真註冊測試只由guest `run-input-sandbox-tests.ps1 -Phase Baseline -OutputDir <guest-evidence>` 執行；runner必須驗證guest身分並拒絕host。

## Task 2: issue20 證實根因後的最小修正

**Files:** Modify `windows/native/tsf/service.cpp` and only the necessary existing activation/edit/conversion helper; Test existing `tsf_activation_tests.cpp`, `tsf_conversion_tests.cpp`, `tsf_uiless_input_tests.cpp` plus Task1 real fixture.

2026-11-30 分流：前景父程序對照在微軟注音切入時仍為 `c後對嘸`。唯一補做的同次 v3 診斷樣本得到完整文字／18 callbacks，但啟用前已是本產品，不能當成相同切換前提的修復。停止增加宿主探針。Neon 核對 frozen TSF 程式另確認 `E_INVALIDARG` 被吞成啟用成功、同 manager 重試短路，以及失敗清理不完整；先以 `tsf_activation_contract_tests.cpp` 補 RED，再作最小修正。這些獨立契約缺陷不能解釋已量測 Advise 成功時的首鍵漏送，#20 保持未完成；真實可見選用與有效 Doctor trace 仍缺。

- [ ] **Step 1: 分流證據。** baseline中記錄AdviseKeyEventSink HRESULT/是否收到callback、edit outer/innerHRESULT/是否進DoEditSession、active mode與focus。原有KeySinkAdvice可記匿名health；Unknown不開逐鍵收集。必要診斷不能帶原碼／輸入文字。
- [ ] **Step 2: 根因RED。** 缺sink→activation狀態／teardown／重入；edit拒絕→outer/inner failure不前進Engine，恢復後恰一次commit；mode/focus→首次與通知時序。只選真證據支持的分流，新增對照必須能在原產品失敗。
- [ ] **Step 3: 最小產品修正。** 不先改未證實路徑，不以sleep、重開宿主、強制所有context普通模式或每鍵重建threadmgr解決。若需async，先寫順序／exactly-once／focus取消／舊generation負例，沒有這些不可上線。
- [ ] **Step 4: GREEN/review。** 同一WinForms真路由第一次即成功，20個新程序、focus/TIP返回都核對中／對／嘸；WPF/RichEdit、Shift英中、2048引擎長英文／實際長英文、password/disabled、現有UILess全部回歸。Neon核對未繞過host禁用狀態。

只對sink、edit、mode/focus三個可證偽假說逐一收證；current未重現時進入一次歷史對照與方法審查，不無限重跑相同矩陣。仍無根因／核實條件解釋則停止無資訊增益的#20重跑，向使用者回報已排除假說與所缺具體條件、請其決定下一步；可獨立的12/13工作繼續，但#20未完成、整體目標保持active，不自行新增無限矩陣或以只加測試就merge當作完成。本次使用者指定Sandbox，主機一般桌面明記NOT_COVERED；20次成功保留樣本限制，不宣稱普遍零失敗。

## Task 3: 獨立分析 model、strict codec、bounded store

**Files:** Create `windows/native/analysis_records.hpp`, `analysis_store.hpp`, `tests/analysis_records_tests.cpp`, `analysis_store_tests.cpp`, `run-analysis-tests.ps1`; synthetic golden data放`windows/native/tests/fixtures/analysis/`。實際可共用檔案helper以小型extract代替複製整個Doctor store。

- [ ] **Step 1: RED codec與聚合。** 兩次`平麼→什麼`count=2；分類修改不改count/lastSeen；exact空白/case/Unicode不合併。Android synthetic TSV golden同語意／bytes；壞enum、UTF8、control、重複key、大小、非法count及部分檔不得當成空白成功。
- [ ] **Step 2: 最小typed record／strict codec。** confirmed pair與engine facts分型；Windows reason只有已存在可觀察分支。UNKNOWN保留。64 Unicode scalar cap，非法／超長code為typed unavailable而非截短。飽和count、lastSeen單調、clock rollback age不負。
- [ ] **Step 3: RED store控制。** 2048 keys/1MiB/30day、drop/prune、queued old generation、停止/clear ACK後無舊寫入、真ACL失敗、部分temp／rename拒絕、重開fail-closed、非owned檔不可清除。
- [ ] **Step 4: 最小store。** 每使用者單一權威snapshot與同意/generation，安全ACL／原子替換；clear只analysis-owned檔，failure可見且capture維持撤銷。
- [ ] **Step 5: GREEN/Neon。** 新模組純測試接test-release/CI；disabled與failure分支不能觸及Doctor內容或改一般輸入。

## Task 4: 操作局部觀察與跨程序分析

**Files:** Modify `engine.hpp`, `tsf/service.cpp`, minimum `doctor_host.hpp`/`doctor_runtime.hpp` lifecycle; Create `analysis_transport.hpp`, `analysis_controller.hpp`, corresponding tests。

- [ ] **Step 1: RED語意。** 明確空候選確認／完整注音無候選擷取reset前原碼一次；prefix/Esc/Backspace/非法索引/未完成注音/長英文/Shift直出零。trial copy/OnTestKeyDown/edit failure/重複callback不得寫外部；成功edit一次。observer throw保持原Outcome。

```cpp
const auto before = original_input_result(sequence);
const auto after = with_analysis_observer(sequence);
CHECK(equal_input_behavior(before, after));
CHECK(failed_edit.observations.empty());
CHECK(accepted_no_match.observations.size() == 1);
```

- [ ] **Step 2: 最小operation-local觀察。** 定案為Outcome可選no-match事實，預設disabled的本次capture參數為真才於reset前取得碼；不使用copyable observer或全域callback。stored snapshot、下一次key、英文字直出及trial copy不能攜帶舊事實。DoEditSession成功採用engine後重驗scope/generation，noexcept offer一次；adapter失敗保留原輸入。所有EditRequest／無edit採用點都要查核，不僅普通Space。
- [ ] **Step 3: RED IPC/host。** Analysis ON/Doctor OFF實際落盤；反向零內容；兩host合併同一quota；錯SID/PID建立時間/寬mapping ACL拒絕；elevated、low IL、AppContainer、其他session四個producer資格負例全部零內容。producer在activation一次讀自身token的elevation/IL/AppContainer/session並快取，失敗亦不合格；不可假設owner ACL會擋同user elevated，熱路徑不重查token。queue滿不阻塞；manual command明確ACK/BUSY；停用/clear/focus/Unknown與late回呼無舊內容。
- [ ] **Step 4: 最小host整合。** 現有host在Doctor或Analysis任一啟用存活並維護同一scope快取；只接受同SID／互動session／medium IL／非AppContainer producer，其他fail-closed，設定頁明示適用一般未提升桌面程式。permit只讀host的enabled/generation mapping，host不在即off，producer不讀寫store。獨立owner-only typed IPC、64 observations、16筆/250ms批次；host唯一writer，在批次間處理disable/clear、遞增generation且dequeue拒舊項，persist disabled後ACK，不新增跨程序writer barrier。既有identity helper防誤配，不宣稱同user隔離。不把內容塞匿名EventRecord，不開全域hook。
- [ ] **Step 5: GREEN/Neon。** 病態producer不可讓輸入等待或突破單一store限額；Doctor既有schema/disabled/clear行為保持。維護停止host與保留data測試同步。

**第四輪必要修正（C1–C6，尚未驗收）：** 同程序不同STA的Service共用一個mapping／ring，以16個固定publisher slot保存各自scope／focus；不加static producer wrapper，不用單一全域owner搶占焦點。

- C1：`ALREADY_EXISTS`與`ACCESS_DENIED→OpenFileMapping`共用同一採用既有mapping的驗證路徑。先驗section／view大小，再讀ABI／magic／identity及驗owner／label／DACL，全部成功前不得寫入或claim。creator最後才以release發布ready，opener以acquire讀取；未就緒或不符立即fail-closed，不等待、重試初始化或清空header／slot／ring。
- C2：slot只有其owner可更新；update／release從最後一次自己發布的word作一次strong CAS，失敗即停用該producer的Analysis，不作更新重試。只有claim可掃描最多16個slot。
- C3：claim須發布當下已知scope／focus，或立刻更新自己的slot；只有真的Unknown才發布Unknown，不能要求下次refocus才開始擷取。
- C4：採用每slot單調60-bit generation＋4-bit state，FREE可保留非零generation，不設共用owner分配器。claim／update／release遞增generation，不能歸零或wrap。耗盡時仍須發布與原word不同、不可擷取且非FREE的terminal word，讓既有未讀資料失效。
- C5：移除全域scope／focus欄位及API，不保留測試專用全域publisher。capture／enqueue／commit都必須顯式提供slot token，無預設值。deactivate／destructor只碰自己的slot及handles，不清ring、不寫header／heartbeat。slot及generation只在分析傳輸metadata中，既有64-byte Doctor EventRecord不變；shared writes限於creator發布前初始化、own-slot CAS、ring reserve／commit及單word atomic RMW。
- C6：reader先檢查slot index範圍再索引，不能mask壞索引。slot array用`alignas(8)`，斷言64-bit atomic永遠lock-free，宿主與每個發行DLL架構固定相同size／offset。

必要RED／GREEN須包含真production `ensure`及真OS mapping，不能全靠注入storage：A已知Ordinary且focused後claim、不refocus即可capture；A有未讀資料時，另一STA的B啟用、自己focused再deactivate／destroy，reader仍能交付A舊資料且A下一筆可擷取；A自己轉Private才撤銷未讀資料。另測A先Private、B後Ordinary仍不能替A開啟內容。一般guest token須實際走到`ACCESS_DENIED→OpenFileMapping`分支、header／identity generation／security descriptor不變且slot不同；同名錯identity或未ready mapping須逐byte不變、無claim。確定性控制涵蓋claim CAS輸掉後掃下一slot、第17個producer fail-closed而輸入結果不變、回收後stale CAS／entry拒絕、generation耗盡撤銷，以及壞slot index拒絕。以上通過前不能勾選本Task完成。

## Task 5: 分析設定UI與真匯出

**Files:** Modify `tools/settings_main.cpp`, `tools/settings_window.hpp`, small tab helper; Create `tools/analysis_settings_ui.hpp` and native UI tests; Modify `wix/doctor_lifecycle.hpp` only if existing stop needs Analysis-only awareness。

- [ ] **Step 1: UI RED。** 預設off、獨立同意；pair confirmation一次、取消不增；分類／delete；IS_PRIVATE人工表單不被自收；雙設定視窗不重送；preview後新事件不能改bytes；picker取消/寫失敗不清本機資料。
- [ ] **Step 2: 最小第四頁。** independent enable/stop、兩類deterministic排行榜/count/lastSeen/known-or-UNKNOWN、manual pair、分類、delete、clear-disable、固定TSV預覽與SaveFile。失敗顯示具體原因，UI使用既有Win32模式與繁中資源。
- [ ] **Step 3: Sandbox實測。** 真一般欄位引擎→IPC→store；兩程序聚合；普通/敏感/Unknown；真UI手動pair與所有管理動作；真檔案SaveFile bytes/hash同preview；重開保存；真ACL拒寫→可見失敗→還原→retry。
- [ ] **Step 4: GREEN/Neon。** Doctor ZIP與效能檔掃描合成canary均無分析文字；Analysis-only不被Doctor停用關掉；維護停止host且三份user data指紋保留。

## Task 6: 少量匿名phase、資源與慢窗口

**Files:** Modify `tsf/service.cpp`, `doctor_event.hpp`, `tsf/doctor_transport.hpp`, `doctor_runtime.hpp`, `doctor_store.hpp`; Create one small typed performance context helper and tests。不得增加第二daemon/dashboard。

2026-11-30 儲存子項：MAI 已移除 PersistControl 失敗後的 unchecked bypass，採現有控制檔單筆 pending event 淘汰意圖，刪除後持久化缺段並清 pending；另修復控制暫存障礙解除後的錯誤狀態與事件／控制檔損壞判別。新增 20 項及既有儲存／匯出在單一 Sandbox 通過；主機因權限跳過的符號連結保留條件已在 guest 實際覆蓋。兩次 guest 測試前置失敗（編譯來源路徑找不到 ZIP、guest 工具鏈缺 headers）保留，最終用相同來源及明記的 `__FILE__` 路徑映射通過。此結果僅為儲存子項，Neon 審查及其餘效能驗收尚未完成。

- [ ] **Step 1: RED phase／identity。** 真實少量邊界定案EngineAction（含lookup，非獨立lookup）、CandidateUpdate、CandidatePublish、SettingsReload、冷啟動DictionaryLoad；不以KeyDown減其他分布的殘差冒充查表耗時。測試慢candidate只出現在正確candidate邊界，父子operation同ID且不加總nested duration。clock/diagnostic failure不改輸入。固定64-byteABI靜態斷言與舊schemafixtures留控制。
- [ ] **Step 2: 最小phase。** enum固定白名單、計時在真操作邊界，熱路徑只fixed-size offer與QPC；ON/OFF無無限制分配與磁碟統計。
- [ ] **Step 3: RED context/store。** CPU/private/working-set missing、producer退出/PID重用、queue loss、epoch/focus/sensitive邊界、32MiB/7day共同quota、固定preview與zip清單、舊格式可讀新損壞必拒絕。先固定一種資源檔schema：version/producer/session/epoch/sequence/monotonic interval/CPU delta/private bytes/working set/missing mask，無文字或路徑。
- [ ] **Step 4: 最小context。** collector低頻取已驗證producer資源並保存固定欄位typed樣本，記區間與missing；不做第二套slow-window RAM ring、512 pending或2s合併格式。慢事件前後250ms由offline summary直接切既有事件流及資源檔，跨epoch/scope/focus或drop標缺段。不能塞EventRecord reserved或把資源當duration；ZIP固定白名單同步，舊資料相容。
- [ ] **Step 5: GREEN/Neon。** collector卡住／磁碟失敗／queue滿期間完整文字仍正確，診斷丟失明記。關閉分析與Doctor不同組合皆有control。

## Task 7: 摘要與同工具速度／負載基準

**Files:** Create `scripts/analyze-windows-input-performance.py`, `scripts/tests/test_windows_input_performance_analysis.py`, extend Task1 corpus／runner；Docs `docs/windows-input-performance.md`。

- [ ] **Step 1: RED summary。** 合成0/1/N樣本、nearest-rank p50/95/99/max、overflow、混operation／epoch、缺段、舊格式、未知schema/過大ZIP／壞CRC均明確結果；不把不同分布p99加總。與Android確實共通的percentile可extract小helper加兩端tests，不作通用format registry。
- [ ] **Step 2: 最小summary。** 輸出N、分布、max、result/missing/drop、慢窗口及資源上下文；低樣本與未量測paint延遲明記。
- [ ] **Step 3: 有限pairwise基準。** 三受控host×固定40ms/短burst覆蓋中文／長英文／候選／同音注音／Shift／cold/warm/focus的文字oracle；速度階梯80/40/20ms只在固定RichEdit host跑。latency固定此host/corpus/一速率，baseline/candidate×Doctor OFF/ON三對，candidate另Analysis OFF/ON三對；不作所有維度Cartesian。記事本/Terminal Windows shell可得時作smoke，WSL不操作，缺少明記NOT_COVERED。分記SendInput→text readable與同步TSF，actual interval；直接TSF是具名對照。
- [ ] **Step 4: Evidence-led最小改善。** 明確比較reload_settings讀取次數與耗時、candidate layout/COM、lookup。只有被量測支持才TDD改善；例如cache必須先測設定變更立即生效、失敗保留語意、mtime碰撞/替換，不先改dictionary shared_ptr。
- [ ] **Step 5: 受控gate。** 固定矩陣在普通負載與兩個guest自建忙執行緒負載跑三對，記host/guest負載及排程限制。merge要求文字全等、candidate相同條件不新增退化、原相同邊界Doctor500µs增量gate；比較方法與OFF跨輪幅度先固定再看candidate，缺段/不完整量測不能PASS。原主機高負載無法精確復刻時明記，保留舊FAIL並列已定位熱點或證據缺口與改善優先序；#13不是所有機器零卡頓SLA，不用quiet PASS改寫高負載FAIL，新改動可重現退化則必修。
- [ ] **Step 6: Neon review。** reviewer核對oracle獨立於診斷、actual rate、負載控制、cold/warm、CI可重跑以及所有數據未偷換產品。

## Task 8: 沙盒完整驗收與交付

**Files:** `windows/VALIDATION.md`, `windows/README.md`, new analysis/performance docs、`changelog.d/12-13-20-windows-input.md`, OpenSpec archive、existing CI/preflight config only when necessary。

- [ ] **Step 1: 正式候選build與回歸。** 現有`windows/native/test-release.ps1 -ToolchainBin <verified-bin> -WorkDir <unique> -DoctorEphemeralTestUser`、新純/IPC/UI/host tests、既有WiX封裝抽取驗證；全部實際exit狀態明確。CI安全tests進workflow；互動沙盒只在guest跑。
- [ ] **Step 2: Guest成品安裝／升級／維護。** hash-bound EXE/source/DLL與manifest；Task2/5/7全矩陣；一小時串行工作量的text oracle、資源趨勢與容量；定向故障恢復、clear、存檔。只有guest重啟以完成replacement，再卸載核對註冊/程序/pending/程式檔absence且user三類資料保留。主機不安裝。
- [ ] **Step 3: 最後review。** agy Neon全diff，Root獨立對抗完整requirements/evidence；每個P1/P2實證修正並重review。未驗收事項不打勾，不以tests totals取代requirement。
- [ ] **Step 4: Docs/archive。** 紀錄source/artifact身份、RED/GREEN、實際宿主／負載／速率／限制與原FAIL；OpenSpec tasks只完成項打勾，archive並validate。README介紹獨立分析與匿名效能使用；沒有自動校正或上傳文案。
- [ ] **Step 5: Preflight/PR。** 先寫繁中conventional title/body與完整issue URLs，依`.github/workflows/policy-check.yml` pin執行repo canonical `preflight-ci`（全tags、symlink真值、正確PR title/body/labels/base/head）。不得以舊local policy版本代替，不降低100% gate；Windows-only change不冒稱跑了Android實機，原selected gates依canonical要求跑。沒有WSL依賴可用Windows原生Python/JDK/Git Bash；不擅自啟動WSL。
- [ ] **Step 6: Commit/push/PR/merge。** Conventional Commit與實作者trailer，push此feature，開PR；GitHub review每條核實／修正／回覆／resolve，必要時本機preflight重跑後push，等待最新head所有CI綠再squash merge。#20僅在design Delivery的實際修正／核實條件與Sandbox驗收成立時寫closing reference，否則不開merge PR且不得宣稱整體完成。12/13依跨平台發版policy完整URL連動並更新已完成Windows範圍，不超越本目標自行發布installer。

## 尚待本次對抗／現場證據裁定

1. #20實際根因／核實宿主條件及最低修正範圍，只由Task1/2實測裁定；未重現不可稱已修，不能因此縮小整體目標。
2. 分析內容producer資格、host permit與Analysis-only scope維護已定案，詳設計；不待實作者自行放寬AppContainer或Unknown。
3. 只增加一種固定欄位資源檔，offline slow-window不新增ring/格式。具體嚴格編碼由Task6第一個RED前的契約fixture固定，沿用既有檔案/ZIP helper而非改一般Doctor EventRecord ABI。
4. CI實際coverage與Windows工具前置在Task1先盤點並保留結果；缺檢查不可標PASS。原Android已接受限制不自動成為Windows豁免。

## 官方API約束

WinForms真路由probe遵循 [TF_GetThreadMgr](https://learn.microsoft.com/en-us/windows/win32/api/msctf/nf-msctf-tf_getthreadmgr) 的既有manager讀取，與會初始化／改變TSF狀態的 [ActivateEx](https://learn.microsoft.com/en-us/windows/win32/api/msctf/nf-msctf-itfthreadmgrex-activateex) 分開。按鍵sink與edit HRESULT判讀依 [AdviseKeyEventSink](https://learn.microsoft.com/en-us/windows/win32/api/msctf/nf-msctf-itfkeystrokemgr-advisekeyeventsink) 及 [RequestEditSession](https://learn.microsoft.com/en-us/windows/win32/api/msctf/nf-msctf-itfcontext-requesteditsession)。未觀察到實際分流前，不把API允許的失敗推定成#20根因。
