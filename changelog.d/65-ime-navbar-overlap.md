---
type: fix
scope: android
issue: 65
---
手勢導覽下，鍵盤最下排不再與系統在輸入法視窗內畫的「收起鍵盤」「切換輸入法」圖示觸控區重疊，且從第一次顯示起就在最終位置（以 captionBar inset 補底部留白）。已知限制：Android 13（API 33）以前系統不以 captionBar 回報，該版本行為維持不變。
