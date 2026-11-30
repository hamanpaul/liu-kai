# Design

沿用既有單一 writer queue、Doctor snapshot ownership、完整 ZIP 與 SAF。實作範圍與操作見 [本機回報](../../../docs/local-error-report.md)，本輪計畫見 [交付計畫](../../../docs/superpowers/plans/2026-11-29-android-local-report.md)。

只有一份記憶體草稿及 app-private pin；摘要不含輸入文字、例外訊息、URI 或 Analysis，原 ZIP bytes 不變。畫面重建讀取同份快取；程序消失後明示失效，遺留資料須明確捨棄。回報包為 `summary.txt` 加 `doctor/<原檔名>`。

有效手動 H 只交接一次；到期或驗證失敗時保留 exact H 的清理責任。清理失敗另有明確 cleanup-only 位元，PIN／SAVE 不得因其他操作錯誤覆寫而解鎖。Clear 與 epoch 驗證涵蓋已 pin 資料。沒有 journal、DB、額外 executor、登入或網路狀態框架。

測試與原始證據界線見 [定向驗證](../../../docs/local-error-report-validation.md)；App100 仍由 [31](https://github.com/hamanpaul/liu-kai/issues/31) 另行驗收。
