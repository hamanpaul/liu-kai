# Android 本輪交付：本機回報與覆蓋驗收

依 2026-11-29 使用者最新定案，issue26 本輪只做錯誤提示、本機預覽與完整診斷包匯出。GitHub 登入、上傳、建 issue、送出 intent／receipt 與去重 journal 保留為後續工作，不帶入本輪 release。完成本輪功能與 issue31 後定版發版。

1. **最小整合與生命週期修正。** 以目前 combined22／13／12 工作樹為交付來源，合入 Doctor 完成確認、用途保護、同份手動快照交接、ZIP pin 及必要測試。保留效能／分析的修改；三方合併用713原檔作base，先備份，衝突不直接覆寫。pending MARK 時重建不能恢復舊問題的快照：有效新標記 request 內先清該頁舊 reference／排入取消，再排 MARK，避免依賴舊 subscription 的成功 callback。先跑既有新增裝置 assertion RED，再最小 GREEN。
2. **完整本機回報。** 重用現有單一 writer queue、明確 snapshot ownership、SAF 與診斷 ZIP。對已有對應快照的真 IO／權限錯誤提供「是否建立本次回報」；無對應結果不造空 log，正常取消／隱私 guard／無候選不當故障。預覽固定的錯誤摘要、版本／平台、檔名、大小／SHA及實際將匯出的內容；回報包包含人可讀摘要與完整原 ZIP，原 ZIP bytes 不變，不含 Analysis。取消保留原診斷，不背景重試。原手動匯出保持既有格式。重建保留同一預覽；檔案失效則明示，不能偷偷重收。回報草稿有界，沿用單一 queue，不新增 DB、executor、登入或通用上傳／狀態框架。純檔案／包裝先 assertion RED→GREEN，真 UI 驗確認／取消／重建／匯出及故障，不以單元測試代替。
3. **針對最終整合來源完成31並交付。** 區分可達缺測條件、保留的 inline 原體與編譯器產生分支；補正常 API／真 IO／生命週期條件，僅做有語義等價與必要性證據的最小清理。禁止反射偽私有狀態、排整類、Generated／降低門檻。用同 production class CRC 的真 EC 對帳；整合完成後才跑一次必要全套，避免改來源後重跑。原 core／CLI、TestPilot、App E2E100、canonical preflight、獨立 review、CI／GitHub review 通過後 commit／PR／merge／release。Android-only 證據不關閉跨平台12／13的完整議題。

實作與 review 限定小批；root 唯一執行 Gradle／ADB／單一 E 槽 AVD，保留 WSL。只在新修改、失敗或未決風險需要時擴大驗證；不做重複長測。原始使用者字表、診斷與 EC 留本機，不進 git。
