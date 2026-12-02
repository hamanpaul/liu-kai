# 設計：Windows 三議題整合

## Scope and decisions

使用者要求以 DRY、KISS、YAGNI 完成 Windows 議題12、13、20；指定三個分析 subagent、Claude Opus 最多八輪計畫對抗、Copilot MAI Code 2 MAX 實作、agy Neon review，單一沙盒實測後 PR／CI／review／merge。此文件是待 Opus 對抗的設計，不是已通過驗收宣告。

採用「現有原生資料與宿主的局部擴充」：重用一個每使用者設定宿主、時鐘、身分與安全檔案 helper，分析內容和 Doctor 匿名資料仍分開。相較於新建獨立常駐分析服務，少一套程序與停止協定；相較於把內容塞進 Doctor queue，能保留既有匿名與獨立同意邊界。共用需求以 synthetic fixtures 對齊 Android，沒有建立跨語言共用執行時的需求。

三議題分為可 review 的任務，整合為同一功能分支。先做宿主復現與 baseline；其餘模組用純測試逐層實作。根因不成立時改診斷假說，不先套用 activation／edit fallback 猜測修正。

## Existing evidence

- `windows/native/tsf/service.cpp:958-960` 在 AdviseKeyEventSink=E_INVALIDARG 時仍允許 activation 成功；這可能是 UI-less fixture 的既有處理，不能直接當成 WinForms 根因。
- `service.cpp:1185-1187` 的同步 edit outer/inner HRESULT failure 會回原始鍵給宿主；必須與缺 sink、初始英文模式及錯誤 focus 分流。
- 歷史 `diagnostics/win7-field-base2.txt` 是 WPF/R70 首次空白失敗；不可先把所有首次啟用差異定義成 WinForms 私有問題。
- `service.cpp:1159,1245` 先 trial Engine，edit 成功才採用；任何分析 observer 不能在 speculative copy 直接寫全域資料。
- Windows 普通英文超過五碼及 Shift 英文直出是正常功能，不能照抄 Android-only failure enum 或改成拒絕。
- 現有 Doctor duration 包含 TestDown、KeyDown、EditRequest、EditApplied，但 EditApplied 不包後續候選更新；資源與查表／候選細階段缺失。
- 舊 rich-soak 是35ms timer直接 TSF呼叫，加完整字串oracle；它不是 OS輸入佇列到畫面 E2E，而且工具在 repo 外。
- `windows/VALIDATION.md:94-98` 保留高負載退化和後來低負載受控PASS；兩種結果都要保留。

## 1. 真實宿主與首次啟用

一個測試套件提供普通 WinForms TextBox、WPF TextBox、原生 RichEdit；controller 使用 foreground-only SendInput，每一組都記 editor HWND/thread、active TIP CLSID/profile/language、實際 DLL SHA、focus、發送數及實際文字。共用 corpus、完整字串 oracle、結果 JSON、實際發送時間；不要為每種議題各寫一套 UI automator。baseline固定main@0a1a2395a5cdb16cc4c74f873dfbcf0d24441f8d與candidate同工具鏈build，正式0.1.2只作封裝身分對照；有需要才另外加入歷史R70／70.1.1，不混稱同一baseline。

WinForms主驗收不自建ThreadMgr/document/context/text store，不直接TIP Activate、sink、KeystrokeMgr，不用message filter手動轉送。只在UI thread以TF_GetThreadMgr讀已有manager，S_OK+null明記、不fallback建立。ImeMode保持預設Inherit，禁止預先ImmSetOpenStatus／compartment或暖身字。profile選擇限正常入口或ActivateProfile flags=0；每run記profile_entry，TF_GetThreadMgr在ActivateProfile前後讀值，三次安裝後首次使用同一正常入口，兩種入口失敗率分開。額外flags或RichEdit的明確TSF設定只能另列對照。SendInput不以WM_CHAR、貼上或直接寫Text替代，核對scan code與down/up／modifier及實際文字。

啟用測試依序涵蓋新程序首次啟用、同程序 focus away/back、切換 TIP 後返回、重開程序。預設設定先測，再依觀察比較 inherit_system。不透過換成 RichTextBox、先在其他宿主輸入或重開程序來掩蓋失敗。對照普通／password／disabled 欄位。

baseline 成功或失敗都保留。安裝後首次必須在三個串行新Sandbox各重新安裝取得，不能把一次安裝後20個程序都稱安裝首次；後者另列程序首次。Doctor OFF是文字結果控制，ON另取診斷。採有限的sink／edit／mode-focus三個假說逐一查證；仍未重現或未定位時記錄證據、重新評估方法，#20保持未解且整體目標未完成，不用無限重跑同條件、不以先merge未修#20當作完成。使用者本次明確指定Sandbox驗證，主機一般桌面不測且明列NOT_COVERED；host/guest實際build獨立讀回，不能採reviewer未驗證版本推測。必要的既有診斷優先讀 KeySinkAdvice、edit outer/inner HRESULT、mode/focus 狀態；新增診斷只記匿名固定狀態，不做全域鍵盤 hook、不記原始鍵值。

產品修正必須有已確認分流的語意 RED：缺 sink、同步 edit拒絕或mode時序。完整 activation/deactivation與失敗後狀態契約納入純／元件測試。只有若實測要求才設計非同步edit；必須有同context/generation、一次消費、順序、focus取消與不重複提交保障，不先做通用排隊框架。

## 2. 獨立輸入分析

### 資料與啟用

`%LOCALAPPDATA%\\LiuKai\\analysis` 保存獨立 snapshot，同意與generation以同一權威狀態管理，不再增加settings.conf第二份同意。預設關閉；Doctor同意不代表分析同意。沿用Android資料語意：2048 keys／1 MiB／30天、64 Unicode code points、strict typed UTF-8 TSV、飽和計數、確定排序、明示drop/prune、UNKNOWN分類、clock rollback不倒退lastSeen。舊資料損壞須失敗關閉並保留證據，不替換成空白成功。

人工錯字→正字只有按明確確認才增加次數；分類修改不增加次數或lastSeen。一般刪改不推斷真錯字。引擎觀察只採現有明確no-match分支，於reset前保留原碼；空碼／非法／超限用typed unavailable、不截短。正常prefix、未完成注音、Escape、Backspace、長英文與Shift直出保持零失敗觀察。

### 熱路徑與跨程序

每次實際輸入操作在有效分析permit下，最多在回傳Outcome附帶一個可選的本次no-match事實。它是純資料，不是可複製的有副作用observer；預設不捕捉，只有本次明確capture參數才在reset前取得碼。Engine保存的snapshot不重播此事實，下一個key operation不得沿用；snapshot／英文字直出及trial複製均有負向測試。OnTestKeyDown不捕捉內容；DoEditSession成功採用該edit結果、同context／scope／generation再次驗證後才noexcept offer一次。disabled路徑不建立內容快照，adapter/queue/store失敗不改原文字輸出。

沿用既有每使用者設定宿主管理單一分析store；Doctor或Analysis任一啟用都可存活，兩者同意、generation、clear/export獨立。分析內容只接受同使用者SID、同互動session、medium integrity、非AppContainer的producer；elevated／low IL／AppContainer／SYSTEM不捕捉內容，UI清楚說明適用一般未提升桌面程式。使用獨立owner-only ACL的有界傳輸，不放64-byte匿名EventRecord、不沿用較寬匿名mapping ACL。既有PID／建立時間helper只作防誤配，不宣稱能隔離同使用者惡意程序。permit只來自host發布mapping中的enabled/generation，host不存在即關閉；producer不讀寫store。Doctor或Analysis任一開啟都維護同一純scope快取，熱路徑只讀快取，不能為Analysis-only放寬Unknown。

producer在activation一次讀自身token並快取elevation/IL/AppContainer/session資格；讀取失敗fail-closed，elevated需明確排除，不能靠owner ACL推定。資格負測涵蓋elevated、low IL、AppContainer與其他session，均不得建立內容快照。

observations queue上限64；控制命令另有明確ACK/BUSY，不以丟棄觀察的方式丟人工操作。collector批次最多16筆或約250ms；不在TSF同步磁碟寫入。host是唯一writer，停用/clear先撤銷permit及遞增generation，在批次之間處理控制、dequeue拒絕舊generation、持久化disabled後才ACK；不另做跨程序寫入barrier框架。clear只清分析擁有檔，停用收集；真I/O失敗維持RAM撤銷且可重試。

多個TSF Service／STA可共用同一程序的mapping與ring，但不能共用一個可寫scope／focus狀態。第四輪審查的修正目標是16個固定publisher slot，每slot用60-bit單調generation與4-bit state；不加static wrapper或全域owner分配器。claim採當下已知安全狀態，更新／release只由owner對最後發布word作一次strong CAS；失敗即停用該producer的Analysis。只有claim掃描可嘗試最多16次。回收保留generation，耗盡發布不同的非擷取terminal word，不能wrap或重新FREE；reader先驗slot index，再以完整token重驗。A轉Private或失焦只能撤銷A，B的啟用、焦點通知與destructor不能抹掉A或替A開啟內容。

兩種既有mapping入口（`ALREADY_EXISTS`與`ACCESS_DENIED→OpenFileMapping`）共用同一驗證：讀header前驗section／view大小，再驗ABI／magic／identity及owner／label／DACL；全部通過前不得claim或寫入。creator最後以release發布ready，opener以acquire讀取；未ready或不符立即fail-closed，不能等待或重新初始化已發布的header／slots／ring。slot array對齊8bytes且64-bit atomic須lock-free，所有發行架構固定layout。移除全域scope／focus API，capture／enqueue／commit必須顯式帶slot token；slot metadata不進64-byte Doctor event。deactivate／destroy只更新自己的slot及釋放自己的handles，不寫共用heartbeat或清ring。這些是尚待驗收的修正要求，不是現有實作已正確的宣稱。

### UI與保留

現有設定新增「輸入分析」頁，含獨立同意／停止、兩類排行、人工確認、分類、刪除、clear-and-disable與固定TSV預覽／SaveFile。人工表單設私密InputScope，ambient收集不讀自己表單；顯式確認走控制命令。預覽固定bytes、hash與資料版本，之後的新觀察不改既有預覽。取消／picker或儲存失敗保留資料。

Doctor ZIP、效能摘要與一般log不得包含分析文字／碼。設定頁關閉不關閉已啟用收集；安裝維護停止目前宿主並保留分析、Doctor與設定檔，不改installer架構。

## 3. 匿名效能診斷與改善

沿用Doctor consent、共享queue、collector、store、預覽／ZIP與既有quota。補最少真實邊界：EngineAction、CandidateUpdate、CandidatePublish、SettingsReload、冷啟動DictionaryLoad；外層callback與子phase保留相同operation id與成功／失敗。不再逐個lookup發事件，但EngineAction是直接量測、包含查表的操作；不得把KeyDown減其他分布或殘差直接命名查表耗時。CandidateUpdate在edit內、CandidatePublish在edit後，兩者分開可辨識同步COM／layout與發布。不要將相互包含的duration相加作總延遲。

保留EventRecord既有64-byte ABI，不濫用reserved。新增event code與parser同步；資源只增加一種collector端固定欄位的versioned資源樣本檔，與Doctor現有32MiB/7天及預覽quota共同計帳，validator與ZIP固定清單必須同步且能讀舊資料。資源檔固定包含schema、producer/session/epoch、sequence、monotonic interval起訖、CPU delta、private bytes、working set與missing mask，無文字／路徑。介面契約在Task6 RED前固定；不允許任意JSON或無上限blob。

TSF只做monotonic clock與固定size offer；統計排序與資源查詢在collector/offline。collector約250ms輪詢已驗證producer的CPU delta、private bytes、working set，拒絕／程序消失以missing標示；資源以觀察區間歸因，不捏造某次按鍵的CPU用量。不新增慢窗口RAM ring、512 pending或第二種窗口格式。離線summary直接由既有完整事件流與資源樣本切出慢事件前後250ms，相鄰窗口可在報告顯示重疊但不重複計入總分布。drop／scope變更／clear epoch／停用／focus邊界使窗口標為缺段，不能把不同安全世代串成一窗。

一個離線summary入口讀固定格式，輸出各stage的N、nearest-rank p50/p95/p99/max、結果、missing/drop、慢窗口及資源上下文；schema與大小限制、損毀輸入拒絕，低樣本長尾明示。不得輸出文字／碼／候選。與Android只共用確實一致的解析／分位數函式，平台不同欄位不強塞同一schema。

優先量測`reload_settings`重複IO、候選layout/COM和引擎查表。只在證據成立時作局部改善，例如保留原設定更新及失敗語意的mtime/version快取。不得先假設Engine trial複製整表，現有dictionary是shared_ptr。

## 4. 驗收矩陣

同一個4GiB Sandbox串行；不在主機安裝IME、不重啟主機、不啟動WSL或Android模擬器。開始前Windows可用RAM≥30GiB、D槽≥120 Windows GiB；若低於限制先停止本次自建負載或guest，保留使用者WSL。

必測：

1. #20真實首次／後續路由：三個串行全新Sandbox安裝後首次；每環境三宿主的程序首次、focus/TIP返回及20個新程序重跑。`ci`→中、`a`→對、`oek`→嘸、Shift英中、長英文；獨立證明profile/focus/DLL與文字結果。次數與baseline失敗率一併報告，20次成功不宣稱普遍零失敗。
2. #12真UI人工pair→分類→刪除→固定匯出；普通引擎no-match→queue→同一store；Doctor-only／Analysis-only／雙開；兩宿主聚合、Unknown／敏感、focus失效、停用／clear barrier、真ACL失敗、重開保存、匯出byte相同及Doctor不含合成內容。
3. #13採pairwise而非全Cartesian：三受控宿主在40ms加短burst覆蓋中英、候選、同音／注音、Shift、冷／暖與focus的文字oracle；速度階梯80/40/20ms在固定RichEdit host跑。延遲gate只在此固定host與固定corpus做baseline/candidate×Doctor OFF/ON三對，再在candidate補Analysis OFF/ON三對，不把所有情境乘上所有負載與開關。記事本／Terminal Windows shell只做實際可取得宿主smoke，WSL不操作；缺宿主明列NOT_COVERED，不冒稱已測。記實際發送interval，不把timer設定值當實際速度；Unknown只健康資訊是既定限制。
4. 發送→宿主可讀文字完成（harness量測）與TSF同步callback分開。畫面paint若未直接量測就明確未量，不將commit返回叫作畫面出字。
5. 凍結baseline與candidate做相同高／低負載的有限固定矩陣、文字全等；比較candidate不新增退化，Doctor／Analysis增量gate依相同受控邊界（原Doctor500µs）判定，不新增跨機SLA。原主機高負載不可保證精確復刻，與guest自建負載分開報告。#13原需求是量測／定位或指出證據缺口／改善優先序；原FAIL及未定位長尾仍明示，不聲稱全面消除日常卡頓，不拿低負載PASS改寫高負載FAIL。新產品造成的可重現退化必須修正；舊問題留下可回溯診斷與具名證據／優先序，不設無上限「所有負載零延遲」門檻。
6. 定向恢復／容量／停用；本次改變host生命週期與phase事件，保留一次整合後一小時穩定性，不對每次小修重跑一小時。八小時記憶體觀測維持非阻擋且未測不宣稱通過。故意少字、重字、換序、錯profile、舊DLL、資料缺段必須讓驗收失敗。
7. 候選installer的安裝／升級／卸載與資料保留；依現有維護流程只重啟guest以完成pending replacement，保留安裝與測試原始日誌。

所有公開證據只包含合成資料、工具／source／artifact hash、數值與具名限制。私人字表、帳戶路徑、真輸入／Doctor原檔不進repo。

## Delivery

原生測試加入`windows/native/test-release.ps1`及Windows CI；純Python摘要測試加入既有scripts tests gate。所有TDD RED／GREEN、Neon findings及修正後review保留。OpenSpec archive與docs／changelog同步，依repo pin跑canonical preflight及完整PR metadata，再push／PR。GitHub review需逐條核實、修正／回覆並resolve；CI全綠才merge。#20只有實際修正／核實宿主條件並通過本次使用者指定的Sandbox驗收才能使用closing reference；未重現不是修好。跨平台12/13依既有policy記完整URL，兩端發版條件未滿不得假關單。此目標要求merge，未自行擴成額外平台release或OAuth回報。
