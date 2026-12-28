# 共用解碼器的 TestPilot 測例

[議題 #46](https://github.com/hamanpaul/liu-kai/issues/46) 的 C++17 原型位於 [shared/decoder](../shared/decoder)。測試從 [YAML 案例](../testpilot/liu_kai_testpilot/decoder_cases) 進入，透過 [plugin](../testpilot/liu_kai_testpilot/decoder.py) 呼叫 [repo 內的工作程式](../testpilot/workloads/decoder)。目前沒有把實驗字碼、測試版 JNI 或測量程式打包到正式輸入法。

## 環境

從 repo 根目錄執行。以下使用 PowerShell、CPython 3.11.9、JDK 17 與 MinGW-w64 的 g++。Linux 的執行檔位於 `testpilot/.venv/bin`。用 `CXX` 指定支援 GCC 旗標的單一編譯器路徑，並將其工具目錄加入 PATH。CI 使用合成資料。

```powershell
python -m venv testpilot/.venv
$python = 'testpilot/.venv/Scripts/python.exe'
$tp = 'testpilot/.venv/Scripts/testpilot.exe'
$env:PYTHONUTF8 = '1'
& $python -m pip install 'testpilot-core @ https://github.com/hamanpaul/testpilot-core/releases/download/v1.0.0/testpilot_core-1.0.0-py3-none-any.whl'
& $python -m pip install -e 'testpilot[test]'
New-Item -ItemType Directory -Force build/testpilot | Out-Null
& $tp list-plugins
& $tp list-cases liu_kai_decoder
& $tp --root build/testpilot liu_kai_decoder --case decoder-contract --case decoder-jni-host
```

兩個外掛版本皆為 1.0.0，使用 SDK 2.0。原生 Windows 缺少 POSIX 的 SIGHUP，Core 1.0.0 通用的 `run` 入口會在啟動前失敗。請使用上面的外掛指令，透過公開 SDK 的 orchestrator 執行。支援多次 `--case` 及 `--repeat 2`。報告在 `build/testpilot/plugins/<外掛名>/reports/<run_id>/`，逐次數據在 `artifacts/<case_id>/attempt-*/`。成功結束碼為 0，有失敗為 1，未完成為 3。保留 `run.json`、`results.jsonl` 及原始批次。只在乾淨且已提交的版本上取正式數據。

| 測例 | 驗證範圍 |
|---|---|
| `decoder-contract` | 合成字表編譯、四模式、正反查、輔助鍵優先序、前綴、萬用字、非 BMP、截斷、重算 CRC 後的非法索引 |
| `decoder-jni-host` | JDK 17 載入同一個 C++17 核心，核對 Unicode、順序、反查、輸入邊界、重複關閉與 JNI 查詢時間 |
| `decoder-ndk` | 以 CMake 3.22.1、NDK 27.0.12077973、API 30 建置兩種 ABI，檢查 ELF 架構及 JNI 入口 |
| `decoder-android` | 只在指定且已開機的模擬器用 ART 載入合成資料、DEX 及共享程式庫，使用與桌面相同的 Java 測試。結束清除暫存檔 |
| `decoder-b3-reproduce` | 重建 B1 分層加權對照與 B2，獨立生成兩次 B3，核對讀檔清單與所有產物雜湊 |
| `decoder-b3-compare` | 凍結後才核對原表與 B2、B3 各自的配對、首選、完整清單、順位及分項貢獻 |
| `decoder-b3-speed` | 逐碼、反查、前綴、遮罩及輔助選字核對。另量測完全同輸出的逐鍵、正查與反查 |
| `decoder-windows-profile` | Windows 原生 CodeTable 和新核心使用相同 B3 資料，核對結果並量測記憶體、載入與逐鍵成本 |
| `decoder-release-parity` | 純公式取代的必要條件。原有字碼的候選與順序須完全一致，也不能擅自占用原先的空碼 |

`decoder-android` 使用 `ANDROID_HOME` 下的 build-tools 35.0.0、platforms/android-35、platform-tools，以及上述 NDK 和 CMake。另需 `JAVA_HOME`。以 `LIUKAI_EMULATOR` 指定 adb 列出的單一 `emulator-<port>`，不接受實體裝置。測例不會開新模擬器、安裝 APK 或更換預設輸入法。裝置與桌面皆以同一個三候選合成碼暖機，九批各十萬次，保留 `jni-batches-ns.json`。完整 Android IME 的端對端測試仍由 `liu_kai` 外掛及 `scripts/emulator-e2e.sh` 執行。

## 盲測輸入

將下列未修改的三個來源放在 `LIUKAI_BENCH_DATA` 指向的 repo 外目錄。個人字表、正式字表、下載資料與生成物一律不加入版本控制。生成器會驗證 SHA-256。

| 相對路徑 | 版本 |
|---|---|
| `inputs/ids.txt` | [CJKVI IDS 86b4d16](https://github.com/cjkvi/cjkvi-ids/blob/86b4d16159f0079437870408f0ca186e529015db/ids.txt) |
| `inputs/Unihan.zip` | [Unicode 17.0.0](https://www.unicode.org/Public/17.0.0/ucd/Unihan.zip) |
| `inputs/graphics-bddc96d.txt` | [Make Me a Hanzi bddc96d 的 graphics.txt](https://github.com/skishore/makemeahanzi/blob/bddc96d41bef78427ed0e034e9f7e31d71fd1b92/graphics.txt) |

```powershell
$env:LIUKAI_BENCH_DATA = (Resolve-Path '<研究資料夾>').Path
& $tp --root build/testpilot liu_kai_decoder --case decoder-b3-reproduce --case decoder-b3-speed --case decoder-windows-profile
$env:LIUKAI_REFERENCE_TSV = (Resolve-Path '<本機 0.1.6 的 dictionary.tsv>').Path
& $tp --root build/testpilot liu_kai_decoder --case decoder-b3-compare
& $tp --root build/testpilot liu_kai_decoder --case decoder-release-parity
```

B2 和 B3 使用獨立 Python 行程、隔離模式、檔案白名單及雜湊檢查。生成行程不接收原表路徑，只有最後兩個測例的評估階段可開啟固定的 0.1.6 對照資料。B3 的兩次生成清單 SHA-256 都須等於 `6b773f9746c5bb14ba5d342a47999d9b08d3806d9e2a2b1d094f94b15fd52a91`。這些檢查界定生成器的資料流，不代表已取得各項資料的散布授權。

B3 從筆畫中線判斷交叉、端點、封框、末筆與折鉤，以筆順和形狀分節。筆順來源以中國大陸寫法為主。簡碼以字頻和地區權重分配空位，考慮首碼、略補根、前二和首尾。新候選附於 B2 後方。每字的推導上限從三碼組提高至六碼組。分項結果可在 `evaluation.json` 查閱。

| 固定對照 | B2 | B3 |
|---|---:|---:|
| 同模式、字碼與文字配對命中／71,897 | 28,439 | 29,343 |
| 至少命中一碼的模式與字／41,446 | 27,333 | 27,888 |
| 首選相同／56,620 | 22,295 | 22,901 |
| 完整候選及順序相同／56,620 | 18,469 | 18,694 |

B3 額外推導 6,345 筆，命中 904 筆。其中筆畫幾何 397 筆、筆順分節 206 筆、簡碼 301 筆。仍有 37,926 組原有清單不同，另有 38,229 個原本不存在的字碼。重現測例固定這份研究結果，取代測例仍會失敗。不得把預期差異調成發版通過條件。

## 量測解讀

- 共用索引使用 `LKAI0001` 格式，由 [編譯器](../shared/decoder/compile_index.py) 建立。實驗中四個模式均以合成順位權重編譯。每份索引核對 3,817,216 組一至四鍵的完整輸入空間，並另測輔助鍵。B3 沒有取代產品匯入、長碼、詞組或個人權重的處理。
- `speed.csv` 保留九輪、每輪九批、輪流先跑 B2 或 B3 的每次結果。每筆輸入在兩版的非空結果和順序必須相同，並核對輸出校驗值。這個比較只變動生成資料。
- `windows-load.csv` 分別以五個新行程讀取全表並建好兩個方向的索引。記錄微秒、私有位元組與工作集增量，保留作業系統檔案快取。`windows-stroke.csv` 核對繁中每個有效字碼的全部前綴，含空結果，九輪交錯測量。兩者都回傳 Unicode 純量，現行 TSV 路徑包含 UTF-8 轉換。這個比較只變動查詢實作。
- 以上量測不含 TSF、編輯框、候選視窗或 Android IME 事件。雙端正式接入及發版另需各自的操作回歸、隱私和打包驗收。
