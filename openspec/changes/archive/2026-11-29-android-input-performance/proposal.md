## Why

現有 Android Doctor 的組字耗時包含引擎、IC 與 View 更新，且 dispatch 不含延後 callback，無法從現有分布定位輸入卡頓。

## What Changes

固定匿名且有界的新效能格式、離線分析器、真實輸入分段量測、日常慢窗口、獨立匯出與可重播 OFF／ON 報告；不改 Doctor v1 或字表演算法。

## Capabilities

### New Capabilities
- `android-input-performance`: 完整 Android 輸入鏈的量測、慢事件與效能回歸。

### Modified Capabilities

無；既有輸入與 Doctor v1 契約保持。

## Impact

Android Service／View／Engine／Doctor 協調、獨立效能資料與設定匯出、標準函式庫分析器及回歸。對應共用 issue13 的 Android 範圍，不關閉跨平台單。
