# Android 開放議題執行計畫

來源：使用者要求 WSL 移轉完成後自主規劃、以單一 Android 模擬器做 TDD 修正。
基線：`713a466b0c1c2ac9e4debf7ba801fcb0c337990a`。

## 邊界與順序

1. [快打漏字 22](https://github.com/hamanpaul/liu-kai/issues/22)：先固定真正框架 callback 的失敗，再修正共用按鍵生命週期；40／80 ms 的合成及真實字表完整字串必須相等。
2. [效能 13](https://github.com/hamanpaul/liu-kai/issues/13)：沿用 operation ID，分開量測排隊、引擎、候選更新及 InputConnection；保留時鐘域與可觀察邊界，先取得基準再訂 gate。
3. [本機錯字分析 12](https://github.com/hamanpaul/liu-kai/issues/12)：獨立明確同意及有界儲存；使用者確認的錯字對、組字失敗原因／次數、檢視／刪除／SAF 匯出。一般 Doctor 不收內容，也不做自動校正。
4. [錯誤回報 26](https://github.com/hamanpaul/liu-kai/issues/26)：依使用者最新定案，本輪只完成本機回報與完整診斷包匯出；GitHub 登入、上傳與建單延後。執行[本機回報計畫](2026-11-29-android-local-report.md)，再補完 issue31 後定版發版。

12／13／26 是跨平台議題，本次只完成 Android 範圍時，不關閉共用 issue。實機、Windows 或外部認證缺口逐項保留，不能以模擬器結果替代。

## 工作與資源

- 使用隔離 feature worktree；先測試 RED 再改產品碼。最小必要修改，避免另建通用框架。
- 只允許一台 Android AVD：`LiuKaiDoctor35`／`emulator-5592`，根目錄位於 E 槽；不用第二台模擬器或 Windows 沙盒。
- Android 4 GiB／兩核心；Gradle 限兩個 worker、2 GiB heap。核對 Windows 與 WSL 可用記憶體，維持使用者要求的總餘裕；D 槽低於 80 GiB 才進入可核實的回收流程。
- 真實字表與診斷、觸控原始資料留在 ignored 本機產物，不進 repo。

## 22：RED → GREEN → 回歸

- [x] 核對最新 issue、基線、舊調查及 AOSP 15 View 行為；基線 debug／instrumentation／testhost 建置成功。
- [x] 補框架測試：同鍵 DOWN→UP→DOWN 後，上一筆 UnsetPressedState 不可使第二筆漏 click；先在基線看到語意 RED。
- [x] 涵蓋長按、MOVE 滑出、CANCEL、disabled、視窗可見性、失焦、detach、cancelPendingInputEvents 與無障礙 performClick；IME 不可依賴 hasWindowFocus 為 true。37 項框架案例及新 KeyFrame 行／分支／方法覆蓋均通過。
- [x] 以最小共用 widget 修正 debug／release；不靠反射、私有 callback 類名或全域延遲。
- [x] 單一 AVD 上逐字比對 `soft-chinese-fast-order-control`、`real-chinese-fast-order-control` 的 40／80 ms，保留英文、一般中文、長按與手勢回歸。六輪完整文字通過；整合後最終全套仍另驗收。
- [ ] 完整 core／cli／plugin 測試、app E2E 與行／分支覆蓋 gate；獨立 review 後修正並複審。

## 13：量測與回歸

- [x] 純統計／事件關聯先 RED：缺失、重複、負時間、overflow、精確 max、p50／p95／p99。離線 ZIP 分析與大小上限修正已經 TDD／複審。
- [x] 每個 operation 保存自己的 enqueue／callback timestamp，使用同一 monotonic 時鐘域；不把 uptime 的 MotionEvent 時間與 elapsedRealtimeNanos 混算。
- [x] 查表／候選資料、View 更新、InputConnection 返回分開；提交返回不宣稱宿主已繪製。
- [x] 在同一 AVD 比較 cold／warm、Doctor OFF／ON／完全停用，驗證普通／重疊觸控、硬鍵、多候選、同音／注音及安全欄位焦點／載表的實際量測。CPU、PSS、GC、drop 與缺值如實保留；沒有 RSS 量測或資源數值改善宣告。完整來源的全套輸入／覆蓋仍在交付門檻驗收。
- [x] 日常慢事件只留匿名最小資料、有界保留；不收原始文字、字碼、鍵 ID 或座標。格式與 Doctor v1 契約分界明確。
- [x] 按數據寫報告、定位瓶頸或證據缺口、訂合理 gate；不得以 debug tracing 成本當 release 延遲。凍結三對 Release 基準後，最小批次候選已通過相同 cold 資料品質／延遲 gate；資源缺值維持 N/A，完整矩陣及最終覆蓋仍待驗收。

## 12：獨立內容資料

- [x] 聚合模型先 RED：確認的「平麼→什麼」、重複次數、未知／具名組字失敗及最近時間。正常編輯不推斷成確認錯字。
- [x] 在引擎 reset 前提供最小失敗訊號，共用軟／硬鍵入口只計一次，不改出字或排序。
- [x] 普通且允許學習欄位才收集；password／private／unknown 及分析表單自身不收內容。
- [x] 有界、到期、單一背景 writer、原子儲存；停用／清除使舊 queue 失效。
- [x] 設定頁明確同意、檢視／確認／刪除／匯出；不混入 Doctor ZIP、沒有網路。
- [x] 裝置驗證全部使用合成資料，回歸一般輸入、同音／注音及 22；效能開銷實測。

以上是Android元件與功能corpus完成；app100及最終交付仍未通過，不關跨平台issue。JVM62／ART94與最新證據見[分析驗證](../../input-analysis-validation.md)。

## 26：必要裁決與完成條件

以下保留的網路／GitHub 設計是後續範圍；本輪不再索取 client ID 或以它阻擋本機回報。issue 已更新為本機第一階段，保持開啟。下列舊分支的元件證據不代表本次整合來源的驗收；最終來源仍須完成本機 UI、完整回歸與原覆蓋 gate。

已整理[最小實作與驗收計畫](2026-11-29-android-error-report.md)。單次離線送出控制已在獨立本機分支 `feature/26-android-report-submission` 提交為 `cfa9cc8`：17項契約回歸、完整core274／cli9、原行／分支100%門檻、規格／品質複審與canonical preflight通過。該分支另有尚未提交的 app-private Doctor ZIP pin／用途保護／writer 配送元件：48項定向測試、App JVM88／ART88、真API35 controller RED→GREEN與指定SHA冷程序讀回通過，規格／品質review CLEAR。

後續離線 journal 的讀取／immutable intent／獨立 receipt 也已 TDD：讀取15項先14個 assertion RED，新增寫入10項先全部 assertion RED，再使同25項全通過，規格／品質review CLEAR。最新候選完整core274／cli9／App JVM113與API35 ART113通過；同nonce、不同PID冷程序讀回確認intent／receipt／未完成staging守衛。原APK／UID／Doctor／IME已還原並經Android guest重開核對，唯一模擬器正常停止。這些是元件證據，完整公開快照、journal與production effect／UI串接、App E2E100及該批canonical preflight尚未完成。本分析來源尚未整合上述來源；公開預覽與錯誤入口資料交接、登入／網路及GitHub驗收仍待完成，不能關閉共用issue。

- [ ] 使用者確認與無 INTERNET 規定的衝突。INTERNET 是 app-wide 安裝權限，不能宣稱每次由 OS 另授權。
- [ ] 真正可用的 OAuth/GitHub App 公開 client ID、登入設定及完整大型 log 的儲存／權限方案。
- [ ] Android 自身無法在未成功安裝或已解除安裝後執行；列明可觀察入口，不冒稱能處理所有 PackageInstaller 失敗。
- [ ] 不可變預覽快照／SHA；確認前含登入與 DNS 都零請求；取消保留本機資料且不重試。
- [ ] 登入失敗／拒絕／API 錯誤可見；token 不入 log；成功去重、大 log 完整可取得、預覽與送出一致。
- [ ] 合成 transport TDD、裝置流程與有明確目的地的真 API 驗收，不能用 mock 假稱完成。

## 交付門檻

每階段完成後留下原始 RED／GREEN、來源與 APK hash、測試環境及限制，加入 changelog／文件，完成獨立程式審查與對抗審查、canonical preflight，再本機 commit。此次未新增遠端發布要求；測試 APK 如另獲授權提供，沿用 test-apks 規則。
