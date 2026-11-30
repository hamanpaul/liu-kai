## Why

日常錯字與組字失敗目前缺乏可核對的本機統計；一般 Doctor 不收內容，不能從其匿名事件猜出原碼或使用者想打的字。

## What Changes

新增獨立同意的 Android 本機分析：使用者主動確認的錯字對、引擎確實觀察的拒絕／無匹配、排行、刪除、清除與固定內容的主動匯出。只做觀察與聚合，不自動校正或改候選。

## Capabilities

### New Capabilities
- `android-input-analysis`: 獨立授權、有界的本機錯字與組字失敗分析。

### Modified Capabilities

無。既有輸入結果、字表、Doctor 格式及無網路政策保持。

## Impact

共用 issue12 的 Android 子項；nullable 引擎 observer、獨立私有資料、單頁設定與 SAF 匯出。單一 AVD 串行驗證，Windows 未由本次證明，不關跨平台單。
