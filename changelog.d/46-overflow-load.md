---
type: perf
scope: decoder
issue: 46
---

兩層字表的載入檢查改用較快的演算法，檢查項目不變。Windows 實測兩層載入中位數由 8.3 ms 降至 3.5 ms，與舊文字表相當。
