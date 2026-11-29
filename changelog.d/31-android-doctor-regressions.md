---
type: fix
scope: android
issue: 31
---
補上 Doctor 冷啟動、回報 Clear、正常 callback 契約與故障提示整合回歸，並修正 ADB 吞讀測試清單導致回報模式漏跑的腳本問題。移除未採用的 Controller 回報 prototype 包裝與舊測試入口，保留正式本機回報及錯誤回呼流程。公開本次原始行覆蓋率 97.69%／分支 87.85% 與具名限制，依使用者接受的範圍交付，不改動原始 100% gate。
