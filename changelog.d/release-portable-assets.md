---
type: ci
scope: windows
---
Windows 發行建置把免安裝版 ZIP 和安裝檔一起放進 `release/` 並列入 `SHA256SUMS.txt`。發布工具要求兩個檔案都在，且雜湊都和驗收紀錄相同才公開。
