# Android 0.1.2 候選：覆蓋驗收邊界

2026-11-30 使用者明確接受本頁的驗收範圍，要求保留並公開原始覆蓋率結果與具名限制，更新 issue 31 與 PR，待 CI 綠及 GitHub review 處理完成後合併發版。這是 Android 0.1.2 本次發行的驗收決定，不把原始 100% FAIL 改成 PASS，也不構成後續版本的自動豁免。

修正前已接受的候選基線為 `713a466b0c1c2ac9e4debf7ba801fcb0c337990a` 的工作樹；產品 APK SHA-256 為 `fe3eb73a7aee02513d9f4daab4e4aec18192dafcbfd2b71404e86aa9c252ab00`，下表保留其完整功能集合與原始覆蓋率。最後複審的小修及新候選證據另列於下節，不混稱相同產品。所有舊紀錄僅保留與當次 class 名稱及 JaCoCo CRC 相符的部分；沒有修改 probe bits、排除整類或降低原始門檻。

| 檢查 | 結果 |
| --- | --- |
| App JVM／Doctor ART | 309／122 項，零失敗、錯誤或略過 |
| 完整輸入／分析裝置模式 | 118／118；13 個分析模式通過 |
| Android framework／Doctor | 37 個按鍵生命週期、Actions／Status、四個回報模式通過 |
| 效能裝置模式 | 26 個通過；picker 測試修正後只補跑受影響模式 |
| 本機 selected CI gates | policy、OpenSpec、Gradle、發行完整性與 TestPilot 全通過；使用 WIP 快照，不含對 App 100% 的豁免 |
| 原始 LINE | 6594 covered／156 missed，97.69% |
| 原始 BRANCH | 3585 covered／496 missed，87.85% |
| class | 186 covered／0 missed |

上表是修正前同一產品的完整功能集合與具名補測，並非沒有中斷的一次全跑。EC／完整 XML／程序與選檔器診斷留在本機；shell 傳輸測試的合成 bytes 不參與 App 覆蓋。

## 最後複審修正

最後獨立 review 找到自動錯誤回報會覆寫使用者手動 `lastMark` 的 P2：手動標記尚未預覽時出現錯誤，捨棄自動回報後可能匯出錯誤的時間窗。真 Controller public flow 在上述原產品語意 RED；最小修正讓 Writer 建立 report 專用 mark，不改手動標記，原流程 GREEN，獨立複審 CLEAR。有／無手動標記、非法時間、既有 owner 拒絕及取消後原選窗亦通過 JVM／ART。

修正後 Debug APK 為 `6a3a01a447c0005aa8d2f81715a96e99774f6f99c0b812fd5fc008881bad962a`。App JVM 310／Doctor ART 123、Cold public flow、本機與手動回報、匯出重試及 Controller 邊界通過；沒有宣稱在新產品重跑上表的全部 118／13／26 集合。後補的導航與清理硬化只改測試，產品 bytes 保持相同。

新 class CRC 重新篩選原 143 份 trace，再加入六份新成功的定向 trace，實際 149 份 task inputs 的[修正後原始計數及缺口方法](validation/android-coverage-post-review-20261130.json)為 LINE 6514 covered／238 missed（96.48%）、BRANCH 3522 covered／561 missed（86.26%）、CLASS 185 covered／1 missed，原始 gate 仍 exit 1／FAIL。XML SHA-256 為 `c569542805aadeb1eae04906e9b0c781cc6989a8aa0116af7a31ef0351421e23`。舊 Controller／Writer 的 ID 不符資料已拒用；本次沒有在新 class 重量測所有原效能路徑，包括 `AndroidDoctorController.WriterCommand.CancelPerformance`，不能以舊候選的 class 全覆蓋推論新候選。

## 本輪已補的具體條件

GitHub review 後另補 `EngineTiming.measure` 的診斷回呼隔離：正常 action 回傳值不被分類回呼的例外取代；action 自身拋錯時保留同一例外且不呼叫分類回呼。兩個 helper 契約案例取得語意 RED→GREEN，23 項 timing 測試、core／CLI 原 100% gate 與 App JVM gate 通過，獨立重審 CLEAR。現有引擎 caller 的分類回呼只讀普通布林值；此為防衛契約，不宣稱實際 getter 曾拋錯。

這筆 Core 修正後 Debug APK 為 `04725d4dfe58eea2a944a7c0e29b5abe6a5c4b2bc4b3a606897b904cf5e65a27`；逐檔核對 App Kotlin class SHA 與上述 149-input 報告完全相同，因此保留該 App 原始結果，不將不同 Core 成品冒稱同一 APK。Core 則由自身單元測試及原 100% gate 重新驗證。

- 正常 Java caller 的 FIFO、例外恢復與 context 契約；冷啟動尚未初始化時拒絕操作、初始化後可用。
- 回報 listener 例外隔離、detach、請求者專屬錯誤，以及有草稿時拒絕重複工作；原草稿、pin 與 raw 保留。
- 真 Back／取消、重建、固定預覽、完整 SAF bytes；picker 期間正常 Clear，等待真正完成回覆後再收實際 RESULT_OK，舊回報零寫入，已另存的包不變。
- 真 Writer H 到期、來源失效、operation 0 拒絕；Session 的 epoch 推進、匯出 ACK 後 pin 清理權限失敗／恢復，以及原 owner／資料保留。
- 公開 stream 生命週期、限額、非法範圍、真檔案／ZIP 變更與清理重試；分析表單實際輸入引號及反斜線，列表轉義與 TSV 原文往返一致。

## 剩餘計數必須分開看

| 類別 | 證據與限制 |
| --- | --- |
| 六個 private inline 保留體 | [靜態對帳](validation/android-private-inline-20261130.json)列出實際 class SHA／CRC、保留宣告、所在 class 家族的 inline markers；234 個 app class 中無直接 invoke。這只支持六個具名方法，不能豁免整個 Controller、UI 或全部未覆蓋分支。 |
| 編譯器產物／協定 invariant | 包含生成的 enum/accessor、sealed command fallback，以及前置驗證成功後不能由現有正常協定形成的部分組合。未用反射改私有計數或狀態來觸發；不把它們冒稱為已執行。 |
| 尚未強制的真實邊界 | 包含效能預覽保持開啟直到真實 15 分鐘 TTL 的情境；既有 expired/foreign saved-state 測試是明示的相容性 fixture，不能等同實際等待。也包含部分底層檔案 delegate 例外、損毀 ZIP 中央目錄 metadata、OS 資源 API 異常／非數字資料及狹窄並行時序。這些不是全部屬於 inline 工具限制。 |

方法計數不能直接相加成互不重疊的 source line；此文件沒有把剩餘 156 行／496 分支全部宣稱為不可達。未強制條件的保護碼仍保留，也沒有以假 provider 或新增私有測試入口湊數。

## 本次驗收決定

使用者已接受上述功能集合、六個具名 inline 保留體的證據範圍，以及仍未強制的真實條件。原始報告、門檻及 exit 1 保留；公開的[覆蓋率原始計數](validation/android-coverage-20261130.json)綁定相同候選、XML 雜湊及 143 份相符 class CRC 的實際輸入，不含輸入內容、字表或 EC。不能僅以六個 inline 方法的例外宣稱整體 100%。

issue 31 依本次已接受的範圍交付；CI、GitHub review、合併及正式成品驗證仍須完成。正式 APK 的來源、簽署及下載雜湊以 Release 的 SOURCE.txt 與 SHA256SUMS.txt 為準，不以 Debug 覆蓋率候選冒充正式成品。
