---
type: fix
scope: android
issue: 32
---
將效能結果分類與送出放在同一個診斷例外隔離範圍；診斷回呼失效時略過不可信 span，保留原輸入動作的回傳值與例外。
