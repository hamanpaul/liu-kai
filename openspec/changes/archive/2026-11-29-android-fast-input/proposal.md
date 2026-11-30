## Why

Android 中文螢幕鍵盤的多指重疊輸入在 40／80 ms 仍會漏字。已有框架延後清除 pressed 狀態的觀察，必須以可重現回歸證明原因與修正，保留既有手勢語意。

## What Changes

- 新增真實 Android framework 按鍵生命週期回歸。
- 修正一般按鍵中上一筆觸控的延後狀態清除影響下一筆觸控的競態。
- 沿用原 click 排隊順序、長按、CANCEL、無障礙及 debug／release 行為。

## Capabilities

### New Capabilities
- `android-key-touch`: 快速重疊觸控與生命週期取消的正確按鍵處理。

### Modified Capabilities

無既有 OpenSpec capability；原輸入法與手勢規格不變。

## Impact

Android app 的共用按鍵 View、debug／release 工廠及 instrumentation／TestPilot 回歸。無新套件、網路權限或 Windows 修改。對應 [issue 22](https://github.com/hamanpaul/liu-kai/issues/22)。
