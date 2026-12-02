## 1. 凍結與驗收設計
- [x] 1.1 凍結 main@0a1a239（GitHub main 亦獨立讀回相同 SHA）、基線 setup/DLL、R1 setup/DLL/Settings、固定工具來源／編譯器／EXE 與原 issue 範圍。基線 idle/busy 真實 CPU／逐鍵間距／程序身分由 fixed-pairs 收據保存；不把靜態 sandbox-id.resources 冒稱最新資源。
- [x] 1.2 完成整合 spec／implementation plan 與 Claude Opus 對抗，共七輪。第四輪 C1–C6 核心及原四個 RED 已轉 GREEN；最後核銷發現的舊 C1／C3 P1 亦以固定的三案取得真實 RED→GREEN，跨文件設定順序 P2 以固定案例 RED→GREEN。2026-12-02 最終 Neon 範圍複審 CLEAR，完整原生入口 `final-canonical-staged-02` exit 0。第七輪限制 #20 不再追加探針；成品／效能及交付驗收仍依下列未完成項目執行，不以計畫核銷取代整批驗收。未超過八輪。
- [x] 1.3 由指定 MAI 實作者先補宿主／oracle，Root 核對 baseline、46 項 host 契約及 idle／busy 各 20 案原始檔；`readback-host-contract-01`、兩份 independent matrix receipt 與完整 canonical 入口通過。效能私有 EXE 的精確來源鏈與完整跨版本配對仍屬 4.3，未混算。

## 2. 宿主可靠性（issue20）
- [x] 2.1 依已核准宿主條件分支完成 WinForms／WPF／RichEdit、focus／TIP 返回與重開全文／身分 oracle；R1 真冷 WinForms 兩案、idle／busy 各 20 案通過。WPF 使用已驗證的 focused-view-ready 條件，原立即送鍵 FAIL 保留。
- [x] 2.2 保留正常選用基線與舊 API0 的不同失敗率；WPF 已核實 view HWND 未就緒／就緒的條件差異，`neon-issue20-final-bounded.stdout.txt` CLEAR。這完成已接受的宿主條件分支，不宣稱已證實歷史 WinForms 漏鍵的同一根因。
- [x] 2.3 依 issue 原有的「核實宿主條件」驗收分支完成：已證實的 sink／跨 context 缺陷各作固定 RED→GREEN，Neon CLEAR；R1 真 OS 矩陣涵蓋 Shift、長英文及 focus 返回，敏感／disabled 契約亦通過。WPF focused-view-ready 條件與歷史立即送鍵 FAIL 分列，不宣稱找到了所有歷史 WinForms 首鍵漏送的共同根因。
- [x] 2.4 修正已獨立確認的按鍵 sink 註冊假成功與失敗清理缺陷；產品程式 Neon CLEAR，乾淨舊碼 38 項 RED／修正版 149 項 GREEN，沙盒亦核對。不得據此宣稱已修復 Advise 成功時的首鍵遺漏。
- [x] 2.5 普通 WinForms 正常選用的固定樣本：發行版與隔離修正版在各自乾淨沙盒各 20/20 完整文字通過，分記首次跨 profile 與其餘已選用案例；WPF／RichEdit／TIP 返回及原 API 對照仍未完成。
- [x] 2.6 核對既有 API0 失敗時序與 Doctor 可見邊界；只增加一次首鍵前唯讀 profile／focus 及絕對 QPC，控制組與觀測組均通過，保留其前景點擊／DLL 條件不同及不能推論根因的限制。
- [x] 2.7 完成第五輪計畫限定的三次被動生命週期觀測，保留兩次通過／一次失敗、真正冷前置與相同修飾鍵狀態；失敗時首 C 已進宿主字元路徑，該摘要的首個 TIP 按鍵回呼晚於下一個 I 的送出。停止新增探針，保留每 PID 摘要與正常選用的解讀限制；不據此完成 2.2／2.3 或關閉 issue。
- [x] 2.8 依第六輪有界計畫完成正式 0.1.2 普通 TextBox 正常 Win+Space 的固定十次冷選用功能驗收，全數完整文字／身分通過且未補跑；記錄真正起始身分、非診斷 DLL 與原有時序。不排除已知 API0 殘留，亦非當前整批候選包或 WPF／RichEdit 驗收。

- [x] 2.9 分離 WPF 關閉時的重複 Deactivate 與輸入結果覆寫；兩個語意 RED→GREEN、43 項輔具契約及沙盒原案例確認清理正常且真失敗原檔保留，該最終差異已完成 Neon 限定審查 CLEAR。實際文字 `中對 ` 未通過，根因／完整宿主驗收仍未完成；第七輪決定先完成 #12／#13 量測元件，再將一次 Doctor ON 對照納入 #13 E2E，暫停追加 #20 探針。

## 3. Windows 輸入分析（issue12）
- [x] 3.1 獨立 strict record/TSV、global per-user capped store、控制barrier與synthetic golden測試。2026-12-02 當前工作樹以固定 Windows 工具鏈通過 records 11、store 14、controller 9 案；包含 TTL／容量、generation barrier、原子寫入拒絕及合成資料契約。真實 GUI／輸入驗收仍屬 3.4。
- [x] 3.2 operation-local 觀察、trial/edit 成功提交、安全 permit 與有界 IPC 已實作；C1／C3 舊碼固定三案 RED→GREEN、跨文件 Test／Down 順序 RED→GREEN，Neon CLEAR，`final-canonical-staged-02` exit 0。
- [x] 3.3 共用每使用者宿主、Analysis-only、獨立設定頁、確認／分類／刪除／清除／固定匯出通過元件與已安裝 GUI 驗證；R1 ordinary/private 08 另通過真 OS Analysis-only，Doctor 保持 OFF。
- [x] 3.4 兩宿主聚合、真 UI／真 I/O 失敗／重開／隱私及維護保留沙盒驗收已完成。final-r1-gui-source-binding 證明相關 11 個 GUI／Store 檔案與實測來源一致；改動的 transport／Service 另有 R1 獨立回歸。R1 repair/uninstall 各 3010 後只重啟客體並核對 PASS，三類資料位元相同。不同 interactive session 及另一測試帳戶 HKCU enable 葉保留為具名限制，不宣稱全帳戶清理。

## 4. Windows 效能與完整性（issue13）
- [x] 4.1 phase、typed 資源、慢窗口、ABI／schema 與容量／缺段契約通過完整原生入口；R1 三個固定 ON 時窗各 770 KeyDown、151–153 資源，原離線 parser 通過，原始全歷史上限拒絕保留。
- [x] 4.2 離線摘要、速度／完整文字 oracle 與負向契約已進 repo／CI；完整 canonical exit 0，讀回 46 契約及 busy 真 RED→GREEN 通過，Neon 複審 CLEAR；只追加新 load suite，未重複接入 P0 已涵蓋的五套工具測試。
- [x] 4.3 固定來源六組／18 對 baseline／candidate、idle／兩工作程序 busy、Doctor／Analysis OFF／ON 全部通過原同步邊界、wall 與實際間距門檻；每 phase 768 組／256 字全文通過。公開每輪分布、負載、OFF 幅度、配對間隔與 hash。跨版本 wall／間距可比，保留 idle 第一對焦點前置造成的長間隔及舊工具來源限制；未把負增量或同步結果當成畫面加速。設定快取最小改善已固定 RED→GREEN 並 Neon review。
- [x] 4.4 單一沙盒 idle/busy 各 20 案、一小時 3603.919 秒／732 案、47,050 資源與 6,670 fixture 樣本及趨勢核對通過。GUI／真 I/O 故障復原與資料保留以來源繫結和 R1 canonical／lifecycle 收據核銷；原 FAIL 與具名限制保留，不重跑未受影響的長測。
- [x] 4.5 Doctor event 淘汰交易的新增 20 項測試與既有儲存／匯出回歸，在單一沙盒通過；完整效能功能與 code review 尚未完成，保留先前 RED 與測試路徑前置失敗。
- [x] 4.6 修正已實測的 Doctor mapping／writer mutex 預設 owner 與 token user 不同時的初始化失敗，保持原 owner／ACL 驗證；實際 API RED／GREEN、五項沙盒契約與兩個原失敗元件回歸通過，Neon CLEAR。
- [x] 4.7 完成隔離驗證並保留 `eventsRead=0`／`queueDropped=1` 原始 FAIL；4.8 的雙向排他 RED→GREEN 與後續固定來源完整 canonical 均通過。原事件的確切接管程序仍未證實，列為歷史因果限制；不以後來 PASS 改寫原 FAIL，也不宣稱遠端 CI 已綠。
- [x] 4.8 修正已確認的命令列／正式 collector 不共用鎖及權限檢查缺口；沙盒跨執行緒 RED／GREEN、10 項契約及 canonical 臨時標準帳戶完整 P0 通過，Neon CLEAR。原 4.7 事件的確切接管程序仍未證實；該次執行其後停於當時尚未實作的事件定義，後續見 4.9／4.10。
- [x] 4.9 補齊五階段事件 enum／codec／runtime 轉換契約，保留 schema／64-byte ABI／operation；同一份沙盒正負向測試 RED→GREEN，普通五筆保存、Unknown／Sensitive 十筆拒存，Neon 範圍內 CLEAR。實際 timing hooks、冷載入與完整效能驗收仍屬 4.1 未完成項；符號連結具名分支後續見 4.10。
- [x] 4.10 凍結來源的 canonical P0／store／runtime／host／settings 通過後，修正 installer 測試隔離 scope 漏接；保留原斷言，選定案例與十二項 installer 在標準帳戶通過、Neon CLEAR，非 TESTING 程式僅三處換行差異。原 `clear-staging-symlink` 另在沙盒適當權限實際通過。此為分段驗證，當前宿主／timing hook 實作後仍須完整重跑。

## 5. 交付
本檔記錄封存時的實作與本地驗收狀態；5.3／5.4 的外部交付結果由後續 PR、CI 與合併紀錄追蹤，不預先宣稱通過。
- [x] 5.1 `final-canonical-staged-02` 完整原生入口 exit 0；R1 安裝身分、repair／uninstall 後客體重啟與三類資料保留通過。Neon 最終程式複審 CLEAR，獨立交付稽核未發現新 P1／P2 或 CI 漏接；其他帳戶 HKCU 葉與歷史 linked-token 限制具名保留。
- [x] 5.2 使用／驗證文件、五份 changelog fragment、固定比較公開數據及 source／artifact hash 已同步；OpenSpec 封存為 `2026-12-02-windows-input-reliability`，全七份 spec strict validate 通過。
- [x] 5.3 同 CI pin 與完整 PR metadata 的 canonical preflight 通過，首提交 `76bad0b` 已 push 並建立 https://github.com/hamanpaul/liu-kai/pull/36 。Windows CI 的巢狀 WorkDir fixture 缺陷另以同斷言 46 案本機／沙盒 GREEN、Neon CLEAR 核銷；每次後續 push 仍須依新來源重驗 preflight，CI／merge 以 5.4 的外部紀錄為準。
- [ ] 5.4 等待CI綠、核實修正GitHub review並resolve，重驗後merge；逐張issue更新實際交付範圍。
