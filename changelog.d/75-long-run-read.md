---
type: fix
scope: windows
issue: 75
---
修正 Windows 真實宿主長跑測試：主程式讀回檔時允許 Terminal 內程序同時附加，且只計入以換行結尾的完整行，避免偶發 IOException 或少行；僅影響測試工具。
