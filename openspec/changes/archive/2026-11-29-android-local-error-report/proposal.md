# Android 本機錯誤回報

## Why

有對應 Doctor 診斷的錯誤需要可確認、可重試的回報入口，讓使用者自行另存完整資料。依使用者定案，本輪只交付本機回報；GitHub 登入、上傳與建單延後。

## What Changes

- 對有效的儲存失敗快照，或有相符記錄的收集／普通欄位提交失敗，提供本機確認與固定預覽。
- 以同一 writer queue 管理單筆有界草稿，另存摘要及完整原 Doctor ZIP。
- 取消保留原診斷；失敗不背景重試，清理失敗不得解除未驗證資料的封鎖。

## Impact

Android Doctor、設定頁、輸入狀態提示及裝置回歸。APK 維持無 INTERNET、排除獨立輸入分析資料；不處理 App 尚未安裝／已解除安裝的外部失敗。共用議題維持開啟：[26](https://github.com/hamanpaul/liu-kai/issues/26)。
