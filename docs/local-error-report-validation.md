# Android 本機回報定向驗證

本輪對應 [issue 26](https://github.com/hamanpaul/liu-kai/issues/26) 的本機第一階段，不包含 GitHub 登入、上傳或建單。2026-11-30 使用者已接受[組合候選的覆蓋驗收範圍及限制](android-coverage-acceptance-20261130.md)；原始 FAIL 保留，CI、review 與正式成品交付另行驗證。以下早期候選及未提交狀態保留為當時紀錄。

候選基線為 `713a466b0c1c2ac9e4debf7ba801fcb0c337990a`；本機未提交來源建置的 Debug APK SHA-256 為 `d68067ad298fb1743f615c21715965013fc96d9ba7a7bc1bd1cb79557198021e`。後續只改測試選檔器同步，產品 APK 雜湊保持相同。這不是正式發行成品的來源／簽署驗收。

| 驗證 | 實際結果 |
| --- | --- |
| App JVM | 301 tests，0 failures/errors/skips；僅測試 APK 重建時由 Gradle 明確判為 UP-TO-DATE，沒有冒稱重新執行 |
| Doctor unit on ART | 114 tests，無略過；包含原有回歸、本機回報、真檔案故障與 Java/Kotlin caller 契約 |
| `doctor-export-retry` | 真 DocumentsUI RESULT_OK 後來源清理權限失敗；選否保留相同 H、選窗、TTL 與 bytes，重建／重試成功；來源刪除使預覽失效；明確取消、新 MARK 與 pending MARK 重建皆驗證 |
| 新預覽重建 | 前一筆 SAVE 完成結果不能重播並清除較新的 H；先取得實際 assertion RED，再修快取失效使同一斷言 GREEN |
| `doctor-local-report` | 普通欄位提交失敗有對應診斷；固定摘要／預覽、重建、取消預覽與 picker、真 SAF 另存全部通過；輸出只有摘要與完整原 ZIP，摘要文字與 ZIP bytes 均相同；私密欄位不新增回報 |
| `doctor-local-report-manual` | 真 SAF 權限失敗後明確同意，原 H 交接與 pin；立即重建仍移除原手動引用，固定失敗種類與完整原 ZIP 不變 |
| `doctor-controller-boundaries` | 6 個正常呼叫／真 IO 案例：背景執行緒拒絕、排隊的啟停、serial 過期、讀取權限故障及匯出局部故障；不代表完整 Service 效能測試 |
| `analysis-doctor-cold-controller` | 冷啟動尚未初始化時拒絕 benchmark；初始化後 OFF lease 可用。同一隔離 store 以真失敗 adapter 形成 exact H／pin，再透過正常 Clear 刪除 pin／stage、推進 epoch、清掉 SAVE／HANDOFF 快取；舊 draft 的目的地 validate/open/discard 呼叫皆為 0。原 app 同意檔 bytes 不變，fixture 自行清理 |

2026-11-30 另以 0.1.2／code 4 候選驗證上述冷啟動與 Clear；產品 APK SHA-256 為 `ed7d15f1cda4db310677314cb54b34b140a04b31552f2041c12c3d5aa4f7e6f2`。App JVM 共 302 項，僅測試來源變更時沿用 Gradle 明確的 UP-TO-DATE 結果。完整輸入 TestPilot 118／118、13 個分析模式、37 個按鍵生命週期、115 項 Doctor unit-on-ART、Actions／Status、四個 Doctor 模式及 26 個效能模式全部通過。產品 APK 與產品來源不變，失敗的測試階段修正後單獨重跑，未把不同產品版本的功能結果混為一次全跑。

Actions 的刻意提交／PREPARE／收集失敗現在會觸發本機回報；fixture 驗證正常取消保留、明確捨棄及 raw 保留後，才繼續手動匯出。新訂閱者的 SAVE 重播與後續 PREPARE 分開核對；Status 另外驗證回報提示優先顯示，再清理其自有故障草稿並核對中斷／恢復文字。這些是新流程的整合驗證，沒有繞過產品的單一草稿保護。

Doctor 四模式的 shell 迴圈曾被 ADB 吞讀 heredoc，造成只執行第一模式。現將傳輸 stdin 隔離、要求執行數恰為四；單一 shell 回歸直接執行正式片段，負控制會重現漏跑。修正後四個模式也在同一 AVD 真跑成功並各自保存非空 EC。此 shell 測試使用的合成傳輸 bytes 只存在其臨時目錄，不參與 App 覆蓋率。

後續來源清理退休了未被正式流程採用的四個 Controller 回報包裝方法、其命令分派與舊元件 prototype probe／runner 入口。正式本機回報仍經既有 writer queue、`DoctorLocalReportSession`、WriterCore purpose API 與 ArtifactTarget；單一草稿、失敗回呼及 HANDOFF 重播皆保留。此來源變動須重新建置並驗證，不能沿用上述產品雜湊作為清理後成品的驗收。

清理後候選產品 APK SHA-256 為 `fe3eb73a7aee02513d9f4daab4e4aec18192dafcbfd2b71404e86aa9c252ab00`；JVM 307 項及 ART 120 項全部成功，包含新增五組公開 API／真檔案邊界。此 APK 重新通過 118 個輸入案例、13 個分析模式、37 個按鍵生命週期、Doctor Actions／Status、四個回報模式與全部 26 個效能模式。新增冷啟動案例另驗證錯誤只回覆原請求者，其他訂閱者僅收到合法 HANDOFF 重播；PIN／DISCARD 失敗不改草稿、pin 與原始資料，Clear 後舊 H 也被拒絕。

同一候選的效能回歸曾在 DocumentsUI 導覽點擊遭拒，後續補跑又因舊任務被重用而等待新的 Activity 建立回呼。Java 堆疊確認主執行緒與 writer 閒置，測試執行緒停在 `startActivitySync`。測試 helper 改成重新取得可見、啟用節點並等待實際目錄狀態，該 fixture 啟動時建立全新任務；產品 APK bytes 未變。重新驗證正常匯出、背景銷毀及剩餘模式均成功，未重跑已通過且未變的 118 個輸入案例。此處記錄的是同一產品的完整功能集合，不宣稱沒有中斷的一次全跑。

回報包裝 7 項、新草稿 6 項及追加邊界測試皆先有真正 assertion RED，再以相同斷言取得 GREEN。追加的清理案例涵蓋：TTL 到期釋放 exact H、清理失敗仍保有 owner、再次捨棄失敗不解除 cleanup-only、來源恢復可讀也不能繞過驗證 PIN／SAVE，以及明確清理完成後能繼續。

獨立 review 所提的 SAF 啟動例外、舊 Activity 排隊 callback、到期清理責任及 cleanup-only 防護皆已修正並複審通過。各成功裝置模式的真 EC 已另存與雜湊綁定，原診斷與 EC 留在本機，不進 repo。這些結果不表示 App 的行／分支 100% gate 已通過；該項繼續追蹤於 [issue 31](https://github.com/hamanpaul/liu-kai/issues/31)。

最後一輪測試補到 JVM 309／Doctor ART 122；新增 listener 隔離、真 Back、Clear 完成後真 picker 回傳、Writer 到期／失效與 Session ACK 後清理重試均成功。完整的最終比例、尚未強制的條件與已接受範圍見[本輪覆蓋驗收邊界](android-coverage-acceptance-20261130.md)。

最後複審另以真 Controller public flow 重現「runtime 回報覆寫手動標記」的語意 RED，修正後 GREEN；產品為 `6a3a01a447c0005aa8d2f81715a96e99774f6f99c0b812fd5fc008881bad962a`，JVM310／Doctor ART123及定向回報／重試／邊界回歸通過。原 full-corpus 候選與新產品分開記錄，修正後的 CRC 相符原始計數亦公開，不把舊 class 資料搬成新覆蓋。

補跑本機回報時兩次停在 picker Back／host focus 等待；新增診斷後相同產品原斷言通過，未據此宣稱其根因已重現或修復。測試後續改為在 main 取焦點、避免已回 host 後再送 Back，settle 僅為輔助，成功仍需 picker 消失、host focus及草稿不變。另實際遇到清理已 finish Activity 的臨時 SAF write grant 被撤銷，故將自己 nonce 文件的核對／刪除移至 finish 前；清理失敗仍保留第一個錯誤並嘗試其餘還原。全部產品斷言與權限保持不變。
