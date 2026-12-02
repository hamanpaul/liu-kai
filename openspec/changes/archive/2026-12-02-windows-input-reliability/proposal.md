# Windows 輸入分析、效能診斷與首次啟用可靠性

## Why

統一議題 12、13 的 Android 本輪功能已交付，但 Windows 尚無獨立同意的錯字／組字失敗分析，也缺少可供日常卡頓定位的階段與資源上下文。議題 20 的普通 WinForms TextBox 首次啟用失敗僅有歷史證據，現版仍需重現與定位。現有 UI-less 測試及 Doctor queue drop=0 都不能證明真實宿主高速輸入完整。

關聯：https://github.com/hamanpaul/liu-kai/issues/12 、https://github.com/hamanpaul/liu-kai/issues/13 、https://github.com/hamanpaul/liu-kai/issues/20 。

## What Changes

- 在單一 Windows Sandbox 建立可重跑的普通 WinForms TextBox、WPF、RichEdit 宿主對照與 OS 按鍵路由、完整字串 oracle，先凍結並驗證現版失敗，再作最小根因修正。
- Windows 輸入分析對齊已交付的本機語意：獨立明確同意、人工確認的錯字對、真正引擎 no-match 觀察、排行榜、分類／刪除／清除與固定 TSV 預覽匯出；預設關閉，不讀宿主周邊文字，不做自動校正。
- 沿用 Doctor 的匿名事件、collector 與預覽，補齊輸入階段量測、低頻宿主資源與有界慢事件上下文，並提供可重跑的離線摘要。以已量測的熱點證據決定改善，不先重構。
- 將原本僅在本機 diagnostics 的效能方法整理為 repo 測試與單一沙盒驗收入口；原高負載失敗與未測條件持續揭露。

## Capabilities

### New Capabilities

- `windows-input-analysis`: 獨立、私有、有界的 Windows 分析與人工確認／匯出。
- `windows-input-performance`: 匿名階段與資源診斷、可重跑的速度／完整性及延遲驗收。
- `windows-host-activation`: 普通文字宿主首次及後續啟用可靠性與分層路由證據。

### Modified Capabilities

無既有 OpenSpec Windows capability；Android 的既有規格保持不變，以 synthetic golden fixture 對齊共用語意。

## Impact

僅 Windows 原生引擎接點、TSF adapter、既有每使用者設定宿主、私有分析 store、Doctor 診斷／工具、測試、CI 與文件。只共用確實重複的檔案／身分／時鐘 helper，不增加 JVM、資料庫、第二個常駐服務或通用事件框架。不改字表、候選規則、長英文、Shift 操作、Unknown／敏感欄位保護，不涉及議題26的網路回報。

## Delivery Gates

指定實作者 Copilot `mai-code-2` / `max`，reviewer agy `gemini-4-neon-xhigh`。整合計畫先由 Claude Opus 最多八輪對抗；TDD 必須有語意 RED，且所有產品修正都再 review。只有一個 4 GiB Windows Sandbox，無主機 IME 安裝、無主機重啟、無 WSL 操作、無 Android 模擬器。通過沙盒實際測試及 canonical preflight 後 push／PR；CI 全綠、GitHub review 處理後 merge。未列為本次交付的八小時觀測不能重新變成發版門檻；未通過的必要條件不能以較窄測試代替。
