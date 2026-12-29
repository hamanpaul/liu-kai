# 共用解碼器的 TestPilot 測例

[議題 #46](https://github.com/hamanpaul/liu-kai/issues/46) 的 C++17 核心位於 [shared/decoder](../shared/decoder)。測試從 [YAML 案例](../testpilot/liu_kai_testpilot/decoder_cases) 進入，透過 [plugin](../testpilot/liu_kai_testpilot/decoder.py) 呼叫 [repo 內的工作程式](../testpilot/workloads/decoder)。Windows 建置會封裝產品 A2。實驗字碼、測量程式及建置用例外表不進入輸入法。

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
| `decoder-a2-contract` | 以合成筆畫驗證分節和補碼，再拆出合成配對與順位，刪除基準輸入後重建。另驗證混合候選、全例外、無例外、空區段、錯版與損壞 |
| `decoder-a2-compat` | 凍結公式後一次性移轉原版，核對合成 A2 與直接編譯的位元組、C++ 正反查、Kotlin／JNI 逐碼輸入及 Windows 主機上的原生逐碼輸入 |
| `decoder-a2-product` | 比對例外表重建與 Windows 既有公開資料產生的產品索引，逐一核對 71,897 筆配對與兩端輸入，不允許新增字碼或更動候選順序 |
| `decoder-windows-package` | 驗證 WiX 建置輸出、封裝索引、TSF DLL 在隔離文件上屏及檔案卸載交易。未安裝或註冊輸入法 |
| `decoder-windows-sandbox` | 在一個全新離線 Windows Sandbox 核對安裝後的 DLL、索引及八個真實輸入案例。含 WinForms、RichEdit、WPF、長英文、同音、注音、Shift 及切回視窗後的 Shift |
| `decoder-windows-upgrade` | 在一個空白的離線 Windows Sandbox 安裝 0.1.6，再升級至新版。核對暫時提供給舊程序的資料、八個輸入案例及卸載清理 |
| `decoder-android-package` | 透過 Gradle 建置 A2 debug APK、測試 APK 與 JVM 單元測試，核對字表、報告以及 arm64-v8a、armeabi-v7a、x86、x86_64 的原生庫 |
| `decoder-android-release` | 在 Linux 建置環境指定 `LIUKAI_RELEASE_APK` 和 `LIUKAI_REFERENCE_APK`（0.1.5）。驗證成品版本和簽章，記錄 APK、字表壓縮前後及各 ABI 程式庫大小，不執行安裝 |
| `decoder-android-profile` | 使用上述兩個 APK 和 `LIUKAI_EMULATOR`，在 Android ART 比較舊格式首次建表、快取重開及 A2 載入。核對首選與逐鍵摘要，不安裝或改動輸入法 |
| `decoder-android-upgrade` | 沿用上述兩個 APK，另需空白、離線的可拋棄模擬器。安裝及原地更新後，兩版都用內建資料跑實際輸入，核對設定是否保留 |
| `decoder-android-storage` | 在指定模擬器的 debug APK 執行隔離儲存測試，驗證升級、自訂詞、使用者匯入損壞與恢復。完整 E2E 在設定 `LIUKAI_A2_BASE` 時一併執行並收集覆蓋率 |
| `hw-a2-product`、`hw-bundled-table`、`soft-bundled-table`（`liu_kai` 外掛） | 不匯入外部字表，分別以模擬器實體鍵盤事件確認「對嘸中」與「日か」，再以螢幕鍵盤確認「日」 |
| `decoder-a2-rebuild` | 僅從公開資料和待查差異重建，驗證原始碼表路徑沒有傳入，核對整個執行期檔案的 SHA-256 |
| `decoder-han-scope` | 不載入原表或例外表，依繁中字形逐一推導 Unicode 17.0 統一漢字主碼，核對兩次生成雜湊及無法取碼的原因 |
| `decoder-shortcuts` | 先凍結整字和部件縮碼，再分別量測提案命中、字頻首選和既有 B3 分配的差異 |
| `decoder-rules` | 只給公開輸入，獨立驗證 B5 取碼、分節和視覺順序，另驗證 B6 打繁出簡和假名。分別凍結兩次相同的字碼與候選清單 |
| `decoder-rules-compare` | 重現 B5、B6 凍結值後才讀取原表，量測新增命中、剩餘缺口、候選順序與 A2 查詢速度 |
| `decoder-jni-host` | JDK 17 載入同一個 C++17 核心，核對 Unicode、順序、反查、輸入邊界、重複關閉與 JNI 查詢時間 |
| `decoder-ndk` | 以 CMake 3.22.1、NDK 27.0.12077973、API 30 建置四種 ABI，記錄連結前引用的外部符號與移除偵錯符號前後的大小，兩者都檢查 ELF 架構及 JNI 入口。實際 APK 大小以 `decoder-android-release` 為準 |
| `decoder-android` | 只在指定且已開機的模擬器用 ART 載入合成資料、DEX 及共享程式庫，執行與桌面相同的 Java 與 Kotlin 逐鍵測試。結束清除暫存檔 |
| `decoder-kotlin-events` | 在 Kotlin 的 LiuEngine 依序換用原有 CompiledTable 和 JNI 查詢，逐鍵核對上屏、事件消耗、智慧鍵盤、組字、頁面、提示及候選。另驗證讀音排序權重與萬用字 |
| `decoder-windows-events` | Windows 的 InputEngine 分別使用 CodeTable 與二進位索引，跨五種模式比對 3,000 個事件，另跑長英文測試 |
| `decoder-offline-control` | B3 凍結後才把原版對照資料暫時編成測試索引，逐筆核對 C++ 與 Kotlin 原有查詢。只用於區分資料誤差與查詢誤差，結束即刪除 |
| `decoder-bundle-identity` | 在本機直接讀取 Android 0.1.5 APK 內建資料，和 Windows 0.1.6 的四區段逐列核對字碼、文字、頻率及原始位置 |
| `decoder-windows-layouts` | Windows 重建 TSV 及六種二進位索引的比較，驗證每筆結果、整體大小、分段記憶體及速度 |
| `decoder-on-demand` | 比較只查主表、按需與每鍵雙查。核對實際查詢次數、主表輸出及指定擴充結果 |
| `decoder-b1-ranking` | 重建原始、混合加權、分層加權三種 B1 順位，驗證各自凍結雜湊，測量原始與分層加權同輸出的查詢時間 |
| `decoder-gradle` | 以 Linux 執行 core 和 cli 的 check、Android JVM 測試與完整 debug 建置 |
| `decoder-windows-gradle-delta` | 在 Windows 對照基準提交及目前 Gradle core 失敗的測試名稱和例外類型。需有基準提交的 Git 物件，此診斷無法取代 Linux 的完整驗收 |
| `decoder-b3-reproduce` | 重建 B1 分層加權對照與 B2，獨立生成兩次 B3，核對讀檔清單與所有產物雜湊 |
| `decoder-b3-compare` | 凍結後才核對原表與 B2、B3 各自的配對、首選、完整清單、順位及分項貢獻 |
| `decoder-b3-speed` | 逐碼、反查、前綴、遮罩及輔助選字核對。另量測完全同輸出的逐鍵、正查與反查 |
| `decoder-windows-profile` | Windows 原生 CodeTable 和新核心使用相同 B3 資料，核對結果並量測記憶體、載入與逐鍵成本 |
| `decoder-release-parity` | 純公式取代的必要條件。原有字碼的候選與順序須完全一致，也不能擅自占用原先的空碼 |
| `decoder-b4-formula` | 以部件再拆與末筆推導兩種 B4。核對兩次生成、繁中佳的結構碼、全鍵空間及與 B3 同輸出的速度 |
| `decoder-b4-compare` | 兩個版本全數凍結後才比較原表。分開統計新增命中、失去的候選、純排序差異、額外字碼 |
| `decoder-b4-release-parity` | 純公式研究對照，單獨計算繁中 `pyy → 佳` 的推導結果。產品不採用此新增碼 |

`decoder-android` 使用 `ANDROID_HOME` 下的 build-tools 35.0.0、platforms/android-35、platform-tools，以及上述 NDK 和 CMake。另需 `JAVA_HOME`。以 `LIUKAI_EMULATOR` 指定 adb 列出的單一 `emulator-<port>`，不接受實體裝置。測例不會開新模擬器、安裝 APK 或更換預設輸入法。裝置與桌面皆以同一個三候選合成碼暖機，九批各十萬次，保留 `jni-batches-ns.json`。完整 Android IME 的端對端測試仍由 `liu_kai` 外掛及 `scripts/emulator-e2e.sh` 執行。

## 平台驗證

Gradle 以隔離的 `decoderProbe` source set 封裝 [Kotlin 測例](../testpilot/workloads/decoder/kotlin/DecoderEvents.kt) 和 [JNI 介面](../shared/decoder/jni)。需要 JDK 17 和專案的 Android SDK。若依賴已齊，可設 `LIUKAI_GRADLE_OFFLINE=1`。Windows 的等效測例使用 [原生輸入引擎](../windows/native/engine.hpp) 和 [唯讀索引介面](../windows/native/indexed_table.hpp)，其中 CP950 判斷需使用 Windows 系統 API，因此在 Windows CI 執行。

```powershell
& $tp --root build/testpilot liu_kai_decoder --case decoder-kotlin-events --case decoder-windows-events
& $tp --root build/testpilot liu_kai_decoder --case decoder-ndk --case decoder-android
```

對照重點包括輔助選字與前綴衝突。合成資料的 `xv` 已有完整字碼，`xr` 沒有完整字碼但可接成 `xra`。Windows 將 `xr` 視為選第三字，Android 保留組字。兩端各自與原有行為比對。這些測例走輸入引擎，不模擬 TSF 宿主、觸控或畫面繪製。發版還須另驗收裝置完整輸入流程。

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
& $tp --root build/testpilot liu_kai_decoder --case decoder-on-demand
$env:LIUKAI_REFERENCE_TSV = (Resolve-Path '<本機 0.1.6 的 dictionary.tsv>').Path
& $tp --root build/testpilot liu_kai_decoder --case decoder-b1-ranking --case decoder-windows-layouts
$env:LIUKAI_REFERENCE_APK = (Resolve-Path '<本機 liu-kai-android-0.1.5.apk>').Path
& $tp --root build/testpilot liu_kai_decoder --case decoder-bundle-identity
& $tp --root build/testpilot liu_kai_decoder --case decoder-b3-compare
& $tp --root build/testpilot liu_kai_decoder --case decoder-offline-control
& $tp --root build/testpilot liu_kai_decoder --case decoder-release-parity
```

B1 到 B4 使用隔離的 Python 行程、檔案白名單及雜湊檢查。生成行程不接收原表或 APK 路徑。需要對照資料的測例都在各自的生成與核對完成後才讀取原表。只有 `decoder-bundle-identity`、`decoder-android-release`、`decoder-android-profile` 和 `decoder-android-upgrade` 需要舊版 APK。B3 的兩次生成清單 SHA-256 都須等於 `6b773f9746c5bb14ba5d342a47999d9b08d3806d9e2a2b1d094f94b15fd52a91`。這些檢查界定生成器的資料流，不代表已取得各項資料的散布授權。

Windows 的 `decoder-windows-profile`、`decoder-windows-layouts` 及 `decoder-a2-product` 需要本機有 [Windows 0.1.6 原始碼](https://github.com/hamanpaul/liu-kai/commit/9217964f96665fbbfb409d47bfd9591fb0f13f0d) 的 Git 物件。前兩者是索引實驗，結果不能代表輸入法反應時間。

Windows 的 `decoder-a2-product` 以發版旗標分別編譯舊版 TSV、[前版 A2](https://github.com/hamanpaul/liu-kai/commit/4bcfde2d309c1749d2d0712ccc9880b23b53150f) 及本版的載入器和輸入引擎。測試需要兩個基準版本的 Git 物件。三個版本依六種排列各啟動一個新程序，保留系統檔案快取。以 QueryPerformanceCounter 分開量載入、首鍵、四種模式共 252,132 次按鍵的 p50、p95、p99，另記首鍵後私有記憶體與工作集增量。逐鍵核對組字、提交文字、候選、選取、頁碼和提示。原始數字在 `windows-engine.csv`，各欄中位數在 `windows-profile.json`。測試目錄只放該版的主字表，不含 TSF、宿主及畫面繪製。

兩個 A2 版本另在回放結束後，將一至三鍵前綴依相同種子打亂，每輪查詢 166,691 次，重複 16 輪，核對所有下一鍵遮罩的累計摘要。此處報告 Windows 本機一次六組實驗的中位數。

| 版本 | 載入 ms | 首鍵 µs | 私有增量 KiB | p50／p95／p99 ns | 下一鍵 ns／次 |
|---|---:|---:|---:|---:|---:|
| Windows 0.1.6 TSV | 1.957 | 2,282.20 | 1,020 | 400／600／900 | 無單獨測值 |
| A2 `4bcfde2` | 2.432 | 7.80 | 594 | 200／400／600 | 71.73 |
| A2 預先計算前兩鍵提示 | 2.467 | 8.45 | 620 | 200／400／600 | 28.75 |

保留原有檔案配置，載入時利用逐列驗證一併計算兩鍵前綴遮罩。四個區段合計增加 15.5 KiB 的陣列空間，Windows 輸入引擎的各份副本共用同一區段。程序私有增量另含配置及載入成本。僅減少三鍵查詢的搜尋次數時，下一鍵中位數為 71.87 ns，對照前版 71.54 ns，沒有觀察到加速。加入遮罩後，下一鍵成本降低，整體按鍵時間的百分位仍相同。

同一測例另以舊版載入器模擬已開啟的程式。先載入繁中，移走舊檔後首次切換其他模式。只有 A2 時必須重現輸出差異。再從 A2 還原供舊程序使用的 TSV，逐位元組核對舊檔並重播同一批按鍵，結果必須完全一致。這項檢查在 `windows-upgrade.json`。全新安裝不產生 TSV。從舊表升級時，MSI 排定重開機刪除過渡檔，較早卸載也會清除。

Android 的封裝測例核對四種 ABI 的九個 JNI 匯出、原生庫未壓縮、APK 及 64 位元 ELF 的 16 KiB 對齊。簽署成品另驗證簽章及容量，不能取代裝置實測。

Android A2 發行建置透過 Gradle 壓縮 DEX，原生庫仍能直接載入。`decoder-android-release` 會將兩個簽署 APK 的實際封裝大小和差額寫入 `apk-size.json`。計算分為字表、原生庫、DEX、其餘檔案及 ZIP 標頭、對齊和簽章等開銷。

相同 0.1.5 版號的隔離試建從 1,552,864 降至 1,323,488 位元組，較正式版 1,306,396 多 17,092 位元組。四份原生庫合計 75,172 位元組。Android 35 x86_64 上的升級測例首次因離線前置檢查停止。重新確認飛航模式開啟及 Wi-Fi 關閉後通過，保留預設輸入法和設定，兩版的 40／80 ms 逐鍵輸出相符。這是封裝對照，沒有衡量系統解壓 DEX 的安裝成本。

### Android 引擎逐鍵對照

在 Linux 設定 `LIUKAI_REFERENCE_APK`、`LIUKAI_RELEASE_APK`、`ANDROID_HOME`、`JAVA_HOME` 和 `LIUKAI_EMULATOR`，執行 `testpilot --root build/testpilot liu_kai_decoder --case decoder-android-profile`。測例核對兩個 APK，從候選 APK 取出該架構的原生庫。兩個 APK、原生庫及測例 DEX 只送到指定模擬器的獨立暫存目錄，結束時清除。

每輪先在全新 ART 程序建立舊版字表和 `table.image`，接著在各自的新程序交替測量舊版快取及 A2，總計三輪九個程序。各次使用同一份由目前原始碼編出的 `LiuEngine` 和兩種查詢介面，載入時間包括舊版首次讀音建表及 A2 的 JNI 載入。首鍵另計繁中 `a`。輸入腳本於首鍵之後才從基準 APK 讀取。四種模式共 56,620 組字碼，每組補空白鍵。計時只含 `handle` 與 `nextKeys`，驗證與寫摘要放在計時區間外。報告 `android-samples.json` 保留各輪數字與輸出摘要，`metrics.json` 取各輪統計量的中位數。

RSS 增量從建構引擎前量到首鍵後，受程序配置及垃圾回收影響。快取大小只計測例建立的字表和衍生索引。三輪都以一般字碼輸入，不涵蓋 A2 延後的首次讀音查詢、Doctor、介面繪製或完整服務啟動。這些數據只用於隔離查詢路徑，無法推論實機觸控延遲。

Android 35 x86_64 模擬器比較 0.1.5 正式 APK 與 `68fbf9e` 同版號簽署試建。九個程序各處理 252,132 個事件，核對每鍵已受理且無錯誤，逐組檢查空白鍵提交的字與基準 APK 首選相同，逐鍵摘要全部一致。

| 內建資料 | 載入 ms | 首鍵 ms | 逐鍵 p50／p95／p99 ns | RSS 增量 KiB | 快取 B |
|---|---:|---:|---:|---:|---:|
| 舊版首次建表 | 212.81 | 0.193 | 861／5,942／8,877 | 23,648 | 4,496,094 |
| 舊版重開快取 | 3.33 | 0.147 | 882／5,961／9,629 | 3,072 | 4,496,094 |
| A2 | 6.74 | 1.107 | 911／2,395／6,802 | 2,428 | 0 |

A2 省下首次建表，逐鍵 p95 和 p99 降低。對照已有快取的舊版，載入與首鍵合計增加約 4.37 ms，逐鍵中位數增加 29 ns。快取欄列出該路徑需要的檔案總量，重開時沿用同一份檔案。測例沒有檢查升級後是否仍留著舊快取。

### 簽署 APK 離線升級

在 Linux 執行 `./gradlew :testhost:assembleDebug`。沿用 `decoder-android-release` 的兩個 APK 路徑。將 `LIUKAI_EMULATOR` 設成使用空白資料分割區、已開啟飛航模式並關閉 Wi-Fi 的測試模擬器序號。執行 `testpilot --root build/testpilot liu_kai_decoder --case decoder-android-upgrade`。測例會安裝 testhost、切換預設輸入法、顯示螢幕鍵盤並更動自動大寫。若已有 Liu-Kai 相關套件就停止，測完請捨棄該次測試用的資料分割區。

先裝 0.1.5，再用簽署成品覆蓋，分別核對已安裝 APK 的 SHA-256、輸入框「對嘸中」及 40／80 ms 各 75 鍵後的完整文字。沿用 `real-chinese-fast-order-control`，略過僅供除錯版使用的觸控追蹤，沒有匯入測試表。升級還須保留 UID、預設輸入法和更改過的設定。報告只保留安裝包雜湊、主機送鍵間距和輸入後單次 PSS，不能由此推算輸入延遲或尖峰記憶體。

## A2 待查差異與例外審核

尚未完成通用規則。未解釋的配對全部列為待查。以下 TestPilot 相容性實驗使用 `split --audit` 和 `link --audit`，只證明 A2 能保留既有操作。研究檔使用 `unresolved.a2` 和舊版 `LKOR0001` 順位檔，改檔名也無法用於一般 `link`。

正式 `split` 遇到任何未列明的差異就會在寫檔前停止。通用規則驗證完成後，確實無法解釋的配對才可透過 `--reviewed` 傳入含 `section`、`code`、`text`、`reason` 四欄的本機 TSV。每筆要有原因，拒絕重複、過時及已可推導的項目。一般 `link` 使用 `exceptions.a2` 和 `LKOR0002` 順位檔。這項檢查無法代替對原因的實質審核。尚未為產品建立正式例外清單。

相容性實驗使用[編譯器](../shared/decoder/compile_index.py) 依序加入 B4 主拆碼、完整展開單一部件的結構碼、[IDS 部件縮碼](../shared/decoder/hierarchy.cpp) 和 B3 依空位與字頻選出的整字簡碼。按模式、字和完整字碼去重。跳過空碼、第二欄推測的替代末筆和未經分配的整字簡碼。各模式上限為 65,535 列，超過時停止。

接著由[共用建表程式](../shared/decoder/proposals.py)依序加入 B5 七欄未排序提案、保留 B4 清單的 B5 排序實驗以及分節主碼。三者只使用公開資料生成，保留既有結構碼的列號，按模式、完整碼及字去重。部分 B2、B3 的字形與幾何推導僅出現在排序實驗，直接使用七欄聯集會遺漏它們。最後加入 B6 的繁簡轉換與假名，按相同條件去重。結果不能和個別實驗的命中數直接相加。

兩次獨立生成的結果必須逐位元組一致。`derived-freeze.json` 各階段須符合下列 SHA-256 才能讀取舊版對照資料或待查資料。繁中模式共有 64,138 筆，未超出 A2 容量。合成測例另驗證不同模式重複配對、同碼多字、規則交疊和部件資料錯行。

| 階段 | SHA-256 |
|---|---|
| `derived` | `135cd3479ca9b8601d2c65fea6dcb640efffe3c34935a64ecc7e2cf0a7180246` |
| `integrated` | `ba6922ed85c282d582930e1da45af0bb29466c7780adbfa2f9515f25b28c66ee` |
| `projection_order` | `0995b10b09754bf9a0798058d5a73327073e94167181964cef63acb2219e9471` |
| `vacant_order` | `5deeaeb48a72e916f80540598b2a31b26df4557a0ef29966123b92e48fa58c4e` |
| `projected` | `1d31eaf8608c5d506435d7d7b7d1f48b6d018ec696337f01f885f017b099a948` |

吻合的 32,848 筆在順位檔留下索引與權重。未命中的 39,049 筆既有配對放入待查索引。原表沒有標示用途，因此不以碼長猜測分類。116,329 筆未採用的推導不會占用空碼或影響合法前綴。順位檔仍決定哪些提案可用及其位置，這項量測只代表公式能產生既有配對的比例。

| 累計套用的規則 | 生成配對 | 與原版相符 | 本步新增命中 | 待查配對 |
|---|---:|---:|---:|---:|
| 主拆碼 | 39,655 | 25,750 | 25,750 | 46,147 |
| 加入完整展開 | 77,489 | 26,350 | 600 | 45,547 |
| 加入 IDS 部件縮碼 | 121,321 | 28,562 | 2,212 | 43,335 |
| 加入 B3 已分配的整字簡碼 | 123,347 | 28,863 | 301 | 43,034 |
| 加入 B5 與先前的地區替代拆法 | 147,419 | 32,063 | 3,200 | 39,834 |
| 加入 B6 的打繁出簡與假名 | 149,177 | 32,848 | 785 | 39,049 |

| 產物 | 位元組 | 內容 |
|---|---:|---|
| `audit/unresolved.a2` | 323,078 | 標準 `LKAI0001` 四區段。依原始出現順序收錄待查配對與權重，保留各自反查 |
| `audit/ranks.bin` | 164,352 | `LKOR0001` 小端序。記錄公式、待查資料、合成成品三個 SHA-256、四個區段的保留筆數，接續每筆 5 位元組的目標順位、公式列號與原始權重 |
| `lookup.a2` | 587,912 | 兩端共用的執行期索引，查詢不需讀取建置期的兩份例外檔 |

合成時按順位放回公式列，再依序把例外列填入空位。排序可以把簡碼和公式字交錯排列，無須把任一類固定放前面。使用全表原始順序同時保留反查、同音查字的權重和重碼選字。例外層固定配對公式版本，錯版或損壞會停止建置。這只能驗證重建一致性，資料供應者及散布權仍須獨立確認。

先依上節設好 `LIUKAI_BENCH_DATA`。以下以原版 Windows 0.1.6、Android 0.1.5 為基準，沒有套用新增碼。只有明確設定匯出才會在本機保留相容產物。報告只含彙總與雜湊，例外表和成品均不得提交到公開 repo 或 CI。

```powershell
& $tp --root build/testpilot liu_kai_decoder --case decoder-a2-contract
$env:LIUKAI_A2_EXPORT = '1'
$env:LIUKAI_REFERENCE_TSV = (Resolve-Path 'windows/assets/dictionary.tsv').Path
& $tp --root build/testpilot liu_kai_decoder --case decoder-a2-compat
if ($LASTEXITCODE) { throw '移轉驗證未通過' }
Remove-Item Env:LIUKAI_REFERENCE_TSV
$env:LIUKAI_A2_PATCH = (Resolve-Path 'build/decoder/compat/ca628a5a56f7bce7/audit').Path
& $tp --root build/testpilot liu_kai_decoder --case decoder-a2-rebuild
if ($LASTEXITCODE) { throw '獨立重建未通過' }
```

匯出目錄依 `a2-sha256.json` 中 `audit/ranks.bin` 雜湊前 16 碼分隔。不同生成規則的資料檔互不相容，請保留原目錄並用上方命令另行匯出。相對於 B5，B6 的待查索引少 6,328 位元組，順位檔多 3,925 位元組，兩檔合計減少 2,403 位元組至 487,430 位元組。重建主索引逐位元組不變。

`decoder-a2-compat` 逐一回放四種模式的 56,620 組完整字碼，每組追加空白鍵，共 252,132 次按鍵。Kotlin／JNI 在主機上和現行 LiuEngine 對照。Windows 主機還會用同一組輸入比對原生 InputEngine，核對兩端回放次數。這些測試涵蓋出字引擎，尚未涵蓋系統輸入框或安裝流程。

獨立重建只需公開輸入和 `LIUKAI_A2_PATCH` 指向的目錄，首輪匯出的 `lookup.a2` 不參與生成。成品 SHA-256 為 `3f1de18e3e25524d14e71602272f21d95a039af905664f571647283415b07e6a`。原有純公式相容檢查單獨保留，不因採例外表而放寬。

## 產品索引

相容基準保持唯讀。兩端正式封裝使用獨立重建目錄的 `lookup.a2`。共用的 `product` 指令只接受符合上述 SHA-256 的二進位索引，拒絕直接編譯原始 TSV。`decoder-a2-product` 另以舊表獨立編譯比對每個位元組。繁中 `pyy` 保留為無候選的合法前綴，「佳」仍只反查到 `ve`。不新增選單、按鍵或空碼回退。

```powershell
$env:LIUKAI_A2_BASE = (Resolve-Path 'build/decoder/rebuild/ca628a5a56f7bce7/lookup.a2').Path
$env:LIUKAI_REFERENCE_TSV = (Resolve-Path 'windows/assets/dictionary.tsv').Path
& $tp --root build/testpilot liu_kai_decoder --case decoder-a2-product
& $tp --root build/testpilot liu_kai_decoder --case decoder-android-package
# 按 Windows 發版流程完成 WiX 建置後，指定含 source、wix 和 release 的目錄。
$env:LIUKAI_WINDOWS_DIST = (Resolve-Path 'windows/dist/platform').Path
& $tp --root build/testpilot liu_kai_decoder --case decoder-windows-package
# 以下需 Windows Sandbox CLI，且目前沒有執行中的沙盒。
$env:LIUKAI_WSB = "$env:LOCALAPPDATA\Microsoft\WindowsApps\wsb.exe"
& $tp --root build/testpilot liu_kai_decoder --case decoder-windows-sandbox
# 升級測例需用比 0.1.6 新的候選版，前一個沙盒關閉後再執行。
$env:LIUKAI_REFERENCE_SETUP = (Resolve-Path 'liu-kai-windows-0.1.6-x64-setup.exe').Path
& $tp --root build/testpilot liu_kai_decoder --case decoder-windows-upgrade
```

兩個沙盒案例先在主機編譯既有輸入測試宿主並驗證測試契約，只在新建的沙盒內安裝。測試包唯讀，只有此次的 `guest/` 輸出資料夾可寫。結束時只停止此次建立的沙盒。升級案例核對舊版安裝檔 SHA-256、過渡檔雜湊、重開機清理排程及卸載後目錄，不重啟主機。

Windows 建置需指定 `LIUKAI_A2_BASE`。GitHub Actions 的封裝驗證另由 repo 現有公開資產建立等值測試索引，無須上傳例外表。安裝包的主字表只含 `dictionary.a2`。舊目錄可繼續讀取 TSV。若目錄內已有 A2 但內容毀損，禁止切到同目錄的舊檔。升級時由已核對雜湊的 A2 產生相容資料，測試包若沿用 0.1.6 或以前的版號，僅在解除安裝時移除，不為可能重用的舊版路徑排定開機刪除。

Android 發行建置需要 `LIUKAI_A2_BASE`、NDK 27.0.12077973 和 CMake 3.22.1。未設定時保留原有的本地字表及無字表開發建置。內建 A2 只載入一次，自訂詞在繁中查詢時合併，匯入的字表優先，清除後回到內建資料。以 TestPilot 的 Kotlin 逐鍵測例和原先 `CompiledTable` 的合併結果對照，涵蓋同碼優先、長碼、反查、同音排序、萬用字及翻頁。

## 漢字涵蓋率

`decoder-a2-compat` 在兩次獨立生成結果一致後才讀舊表。它另輸出 `han-coverage.json`，依 [Unicode 17.0 的 Unified_Ideograph 屬性](https://www.unicode.org/Public/17.0.0/ucd/PropList.txt) 篩選漢字。先比對模式、漢字和完整字碼三者，再依碼位去重。符號、假名與同字多碼不會灌高字數。

| 統計對象 | 命中至少一個舊碼 | 僅出現在待查資料 | 既有漢字總數 | 命中率 |
| --- | ---: | ---: | ---: | ---: |
| 繁中，僅主碼 | 12,033 | 4,846 | 16,879 | 71.29% |
| 繁中，含完整展開 | 12,202 | 4,677 | 16,879 | 72.29% |
| 繁中，再加部件與整字縮碼 | 12,473 | 4,406 | 16,879 | 73.90% |
| 繁中，整合 B5 | 13,303 | 3,576 | 16,879 | 78.81% |
| 四種模式聯集，僅主碼 | 13,851 | 5,340 | 19,191 | 72.17% |
| 四種模式聯集，含完整展開 | 14,041 | 5,150 | 19,191 | 73.16% |
| 四種模式聯集，再加部件與整字縮碼 | 14,334 | 4,857 | 19,191 | 74.69% |
| 四種模式聯集，整合 B5 | 15,290 | 3,901 | 19,191 | 79.67% |
| 四種模式聯集，加入 B6 | 15,297 | 3,894 | 19,191 | 79.71% |

既有全部 71,897 筆模式、字碼、候選配對包含簡碼、容錯碼、符號和假名。主拆碼吻合 25,750 筆（35.82%），完整展開後吻合 26,350 筆（36.65%），加入部件與整字縮碼後吻合 28,863 筆（40.14%），整合 B5 後吻合 32,063 筆（44.60%），B6 達 32,848 筆（45.69%）。各階段的漢字數分別見 `structural-coverage.json`、`ids-coverage.json`、`derived-coverage.json`、`integrated-coverage.json`、`projected-coverage.json`。舊版順位仍需由相容資料還原。

### 未命中配對的分布

相容性測例的 `unresolved.a2` 只用來驗證過渡期重建，不能用來判定正式例外。

`decoder-shortcuts` 與 `decoder-rules-compare` 在生成兩次並凍結提案後，用同一模式、同一輸出字、同一字碼核對舊版。以下依序為 `shortcuts.json` 的 `gap` 分組、`integrated-gaps.json` 及 `projected-gaps.json`。按表列順序互斥判定，同一字可以有多筆。

| 條件 | 整合 B5 前 | 整合 B5 後 | 加入 B6 |
|---|---:|---:|---:|
| 不屬於 Unicode 17.0 統一漢字 | 6,895 | 6,895 | 6,247 |
| 不在對應模式的生成範圍內 | 544 | 544 | 544 |
| 在範圍內但沒產生任何字碼 | 66 | 13 | 13 |
| 有產碼但該模式下的原字碼全未命中 | 19,707 | 16,218 | 16,129 |
| 同一模式下至少有另一個原字碼命中 | 15,822 | 16,164 | 16,116 |
| 合計 | 43,034 | 39,834 | 39,049 |

若改以「模式、漢字」去重，既有資料只有一組輸入碼的 20,091 個目標中，從 B5 到 B6 完全未命中者由 3,494 減至 3,490。有多組碼的 17,017 個目標中，完全未命中者由 4,957 減至 4,933。「只有一組」包含任意長度的字碼。這兩組計數只在比較階段取得。同字分屬不同模式時會分別計算，不能與跨模式去重的 19,191 個漢字直接相加。

這是觀察到的差異。不能由此判定哪一筆屬於錯拆、字形差異、簡碼或容錯碼，也不能據此把所有未命中配對歸類為人工例外。

### 全部統一漢字能否產生主碼

設定 `LIUKAI_BENCH_DATA` 後執行 `testpilot --root build/testpilot liu_kai_decoder --case decoder-han-scope`。測例將 Unicode 17.0 的每個統一漢字按同一套繁中字形規則處理，取 C++17 公式的第一欄，不以其他拆法補空缺。兩次生成的字形、特徵、主碼和延伸碼應逐項符合相同的雜湊。報告 `han-unicode.json` 僅含摘要和雜湊。

| 結果 | 字數 |
| --- | ---: |
| 產生主碼 | 86,253 |
| 整字沒有可辨識的拆法 | 14,223 |
| 取碼位置有未知字根 | 962 |
| 短碼所需的末筆未知 | 558 |
| 總計 | 101,996 |

主碼生成率為 84.57%。其中 164 字的中間部件未辨識，因取前三根及末根而略過。這項測試不讀原字表，沒有驗證拆碼正確或產品能選到該字。原先四模式研究樣本產生 19,828／20,026 字，範圍和地區字形都不同。

### 兩碼截取與簡體衍生

依[公開兩碼字分類](https://boshiamy.com/tutorial_advance.php?page=2)的第四、六類另作兩項實驗。分類本身沒有給出每個字的唯一選擇，以下為待驗證的生成規則。`decoder-rules` 在無舊表時獨立推導兩次，`two-letter-freeze.json` 的 SHA-256 為 `6da022585dd4b40e79333b120713515ff60b3c87c9994523d2dcf3235028fc84`。`decoder-rules-compare` 重新驗證凍結值後才比對。

- 從 B5 基本組三至四碼中依順序選兩個位置，排除已試過的前二碼、首尾碼及相同結果。
- 繁中另試由簡體主碼衍生。只考慮 Unihan 中能雙向唯一對應的字形，取簡體主碼的前二碼與首尾碼。

兩組各自去掉整合提案已收錄的配對。分配時略過已占用的碼、會擋住輔選的碼、已獲 B3 簡碼的字及缺少公開字頻的字。各碼字頻最高者優先，同分取碼位小者。同一字若多次取得首位，按字碼順序保留第一個。

| 方法 | 新提案 | 對上原碼 | 包含舊首選 | 分配後保留 | 分配後對上原碼 |
|---|---:|---:|---:|---:|---:|
| 依序截取兩碼 | 94,164 | 114 | 94 | 54 | 2 |
| 簡體衍生 | 1,687 | 5 | 4 | 2 | 0 |

兩項分開計算，可能重疊。這些假設的誤提率過高，保留為研究測例，不進入建表或正式例外。

### 簡碼規則和同碼分配

設定 `LIUKAI_BENCH_DATA`、`LIUKAI_REFERENCE_TSV` 後，執行 `testpilot --root build/testpilot liu_kai_decoder --case decoder-shortcuts`。測例先以固定的 B2 主拆法重現 B3 的整字縮碼範圍。兩碼以上保留首碼，三碼以上另試前二碼和首尾碼。若只有兩根加補筆，取前二碼就等於省略補筆。同字同碼重複推導只計一次。

部件實驗則在 B4 非數字、多根的字形中，每次將一個可展開為至少三根的部件縮成首尾兩根，沿用 C++17 整字取碼，排除已由 B4 完整展開產生的碼。這只測已有部件邊界的一種縮法。兩輪推導完全一致，寫入 `shortcuts-freeze.json` 後才讀對照表，彙總存入 `shortcuts.json`。

| 四模式的推導範圍 | 提出配對 | 吻合舊表 | 吻合首選的配對 |
| --- | ---: | ---: | ---: |
| B3 依空位、地區及頻率分配 | 2,026 | 301 | 287 |
| 整字，原頻率篩選，每碼僅留字頻最高者 | 2,721 | 299 | 275 |
| 整字，原頻率篩選，保留同碼所有字 | 33,225 | 1,179 | 1,014 |
| 整字，含無字頻資料的字，保留同碼所有字 | 116,317 | 1,300 | 1,087 |
| 部件縮碼新增提案 | 5,861 | 1 | 1 |

以上整字實驗互相重疊，不能相加。保留同碼所有字時，「吻合首選」只表示集合中包含原首選，沒有預測順位。最寬的整字與部件提案聯集能在原本 25,750 筆結構碼之外命中 1,301 筆，還有 120,877 筆不在舊表。若事後只計相符者，涵蓋率為 27,051／71,897（37.62%）。實際建表只使用 B3 分配的 2,026 筆整字簡碼，其中 301 筆由順位檔保留。其餘整字規則只供研究。

### 形、音、義與簡碼

[形、音、義](https://noworneverev.github.io/learnliu/) 是理解基本字根與鍵位的線索。現有生成器的字根族明列口對應 O、刀對應 D、車對應 C 等關係，另處理數字和異形。組字時依地區字形和部件先後取大根，再截長補短。音、義關係存在於基本字根的鍵位設定，這條路徑沒有自動用整字讀音或翻譯分配鍵位。

`decoder-shortcuts` 另用公開 Unihan 讀音及英文釋義檢驗整字簡碼。只測繁中、簡中和打繁出簡中有公開字頻的字。依 [kMandarin](https://www.unicode.org/reports/tr38/#kMandarin) 取常用拼音的首字母，雙讀音時簡中用第一個，其餘用第二個。尾碼用 B4 主拆碼的最後一鍵。英文對照只取 [kDefinition](https://www.unicode.org/reports/tr38/#kDefinition) 開頭英文單字的首字母，略過開頭的 a、an、the。這個對照無法涵蓋同義詞與聯想。

先在字根層檢查繁中字形的 350 個基本部件。302 個有拼音資料，其中 71 個首字母與既定鍵位相同。272 個能取得上述英文首字母，其中 30 個相同。兩者重疊 8 個，合計 93 個。這只是字母相符，無法證明鍵位的設計由來。其餘也不能一概歸為取形。

整字簡碼實驗中，每個模式與字碼只取公開字頻最高者，同分按 Unicode 碼位。兩輪生成結果一致後才比對原表，並檢查繁中取音的 D 是否選到「的」。此例沒有參與生成。

| 規則 | 選出的配對 | 符合原表 | 符合原首選 |
|---|---:|---:|---:|
| 拼音首字母 | 69 | 3 | 3 |
| 拼音首字母加尾碼 | 1,501 | 61 | 57 |
| 英文釋義首字母 | 75 | 0 | 0 |

兩種取音規則扣除 A2 建表已有提案後，剩 1,491 筆，20 筆符合原表，1,471 筆不符。全部僅供研究，沒有寫入產品。這項測量無法判定原作者設計個別字根的理由。

### 保留 IDS 第一層部件邊界

`decoder-shortcuts` 另以 `--hierarchy` 重建公開字形的直接子樹。子樹根序串接後必須與整字主拆法逐根相同，排除數字和不完整拆法。C++17 先按下表縮減根序，再沿用整字截長補短。兩輪的提案按模式、字碼與字排序後凍結，比對階段只輸出統計。

| 通則 | 提案數 | 命中舊表 | 集合包含原首選 |
| --- | ---: | ---: | ---: |
| 每次將一個至少三根的子樹縮成首尾兩根 | 17,745 | 1,399 | 1,106 |
| 第一與最後子樹各取首根 | 29,520 | 1,207 | 832 |
| 第一與最後子樹各取首尾根，單根只取一次 | 18,083 | 1,422 | 1,125 |

三組取聯集，扣除主碼、完整展開、所有整字縮碼及上一輪單部件縮碼後，剩下 43,829 筆新提案。其中 2,212 筆與原版相符，41,617 筆不符。建表時只扣除已啟用的主碼與完整展開，剩下 43,832 筆，其中同樣有 2,212 筆相符，另外 41,620 筆不採用。建表只保留舊版原已收錄的配對。

## B6 打繁出簡與假名

沿用 `decoder-rules` 和 `decoder-rules-compare`。先在無原表的環境生成兩輪並凍結，再比對原版。`projected.json` 記錄各模式的提案數，`rules-order.json` 的 `b6` 和 `vacant` 分別記錄追加候選與只補空碼的實驗。兩者都不修改原來的輸入操作。

- **打繁出簡**　原本從輸出字的第一個繁體形式拆碼。B6 另沿用繁中候選的完整輸入碼，依 [Unihan 繁簡轉換規則](https://www.unicode.org/reports/tr38/#Simplified_and_Traditional_Chinese_Variants) 使用 `kSimplifiedVariant`，不反轉另一方向的對應。未指定轉換時保留原字。只保留打繁出簡目標字集內的輸出。同碼去重，既有清單在前，接著按繁中候選順序和公開變體順序排列。保護較短碼的既有輔選，最多 64 個候選。
- **假名**　[專案操作說明](../README.md) 已定義羅馬拼音加逗號或句點。[假名生成程式](../shared/decoder/kana.py) 依 [Unicode 日文假名](https://www.unicode.org/versions/Unicode16.0.0/core-spec/chapter-18/) 的字元名稱取系統拼法，另參照[日本文化廳的羅馬字指引](https://www.bunka.go.jp/kokugo_nihongo/sisaku/joho/joho/kijun/naikaku/roma/index2.html) 加入五種常見替代拼法。平假名、片假名各 76 組輸入，五個母音另試普通體後接小字。只處理單一碼位的一般假名，未推論多字拗音、歷史假名、其他小字或外來音擴充。

| 新提案 | 排序實驗新增配對 | 扣掉 B5 所有分支已知配對 | 符合既有配對 | 新配對中包含既有首選 |
|---|---:|---:|---:|---:|
| 假名 | 648 | 648 | 648 | 608 |
| 打繁出簡 | 1,119 | 1,110 | 137 | 117 |

「包含既有首選」只檢查新增配對是否含有該字。直接核對 B6 追加候選後的清單時，假名 608 組字碼的第一位都正確，但只有 504 組的整份候選與順序完全一致。在打繁出簡的新增配對所涉及的鍵位中，141 組第一位正確，73 組完整相符。這裡計入舊候選原本就排在首位的情況。

新增配對在 B5 的排序實驗命中 791 筆，在包含所有分支的 A2 重建只多命中 785 筆。差異來自不在 B5 排序清單、但早已在其他拆碼分支中提出的配對。打繁出簡命中至少一碼的漢字由 5,376 增至 5,404。與其他模式合併去重後增加 7 個。假名單獨計數，不提高漢字覆蓋率。

依既有 56,620 組字碼比對完整清單與順序。兩種 B6 都保留既有的候選位置。只補空碼時，B5 已使用的鍵位連尾端都不增加候選。所有判斷均依獨立建好的 B5 資料完成。

| 獨立排序 | 命中配對 | 首選吻合 | 完整清單吻合 | 完整清單改善／退步 | 原版沒有的鍵位 |
|---|---:|---:|---:|---:|---:|
| B5 | 29,906 | 23,184 | 18,591 | 基準 | 48,552 |
| B6 追加候選 | 30,697 | 23,867 | 19,139 | 581／33 | 49,068 |
| B6 只補空碼 | 30,632 | 23,867 | 19,162 | 571／0 | 49,068 |

只補空碼比追加候選少命中 65 筆配對，多符合 23 組完整清單。兩者都比 B5 多 1,239 個鍵位，且 749 個既有前綴的下一鍵集合改變。只補空碼仍無法保持原版體驗。相容重建保留所有推導，再由獨立順位檔篩選。上述兩種排序都沒有直接交給產品使用。

Windows A2 查詢另以九輪中位數對照，各組取輸出相同的 108,677 筆逐鍵查詢。每份索引各核對 3,817,216 次查詢，時間不含組字介面、產碼和載入。這裡量的是研究用索引，產品重建索引仍為 587,912 位元組。

| 組別 | B5 → 新索引大小（位元組） | 逐鍵（ns） | 精確查詢（ns） | 下一鍵（ns） | 反查（ns） |
|---|---:|---:|---:|---:|---:|
| 追加候選 | 1,051,494 → 1,069,274 | 23.37 → 23.50 | 38.17 → 38.33 | 37.82 → 38.10 | 137.36 → 136.90 |
| 只補空碼 | 1,051,494 → 1,064,444 | 22.89 → 22.75 | 37.19 → 37.17 | 38.34 → 38.13 | 135.37 → 134.71 |

表中兩次 B5 的逐鍵中位數相差約 0.47 ns，大於任一組內的差距。另一次只補空碼重測為 23.03 → 23.06 ns。這次量測無法證明 B6 加速或變慢。

## B5 部件鍵位、補碼與筆順分節實驗

公開的[嘸蝦米字根教學](https://boshiamy.com/tutorial_beginner.php?page=2)介紹形、音、義的聯想方式。[取碼教學](https://boshiamy.com/tutorial_beginner.php?page=4)另說明大根、視覺分區、截長和補短。這些原則沒有提供任意未知部件的唯一鍵位。

全包圍字的「囗」分成前兩筆和末筆。舊分節把三筆當成連續筆畫，造成內部第一筆遺失、封口橫筆混入內部。現在只有在該地區 IDS 為 `⿴囗` 開頭、幾何也能確認外框時，才將內部單獨分節。`decoder-a2-contract` 驗證等距四點合為「灬」，點群太密、缺少封口或筆數不符時不合併。修正後兩次盲測的整合提案和單一主碼雜湊都與修正前相同。

分節主碼按原筆順先辨識點群，再調整視覺順序。若先移動單點，四點後接橫筆時，第四點可能被移到橫筆後。合成案例分別檢查框內、框外的「灬」維持完整，孤立在橫筆下方的單點仍後取。

1. 指定 `LIUKAI_BENCH_DATA` 後執行 `testpilot --root build/testpilot liu_kai_decoder --case decoder-rules`。外掛隔離原表、APK 和例外檔，沿用 B2 部件與 B4 的 C++17 組碼函式。已知音系部件用公開讀音，詞義類用具名英文聯想，數字獨立處理。已經有拆法的字不直接改用簡繁對應字的鍵位。
2. 整字補碼檢查延後封口、末筆與所有前筆交叉、轉折及方向。合成測試包括[十一類末筆](https://boshiamy.com/images/root_end.jpg)。分節保留外框，允許分散的單筆根，避免拆開相交的筆畫。這些是幾何假設，不能從合成測試推論所有字形都能正確辨識。
3. 視覺順序只在筆畫能對齊時調整三個並列部件及相鄰的點。左右對稱的穿插形依 IDS 結構分開中間的部件。測例也檢查兩側有相同字根序列時只分開交疊的一側。地區異形沿用 B2 產生的其他部件序列，交給 C++17 重新組碼。
4. 比對兩次完整輸出。`rules-freeze.json` 的七欄 `codes_sha256` 必須為 `54e288789dddfe8f6996c2b8fac078485e9986c85b0725568343b9a3c0c06855`，候選順序 `ranked_sha256` 必須為 `565ec32d6239dcc0a7c0e5c19c6caff67ff3f6b278373de560484c58e0dd371b`。前三欄、前四欄另檢查先前的凍結值。再指定 `LIUKAI_REFERENCE_TSV`，執行 `testpilot --root build/testpilot liu_kai_decoder --case decoder-rules-compare`。重新生成並確認凍結值之後才開啟對照檔。

### 未排序的拆法聯集

以先前相容性實驗的結構碼與簡碼為起點，逐項加入新提案。`rules-gaps.json` 依模式、字碼和候選字計數。命中代表集合交集，「包含舊首選」只問這個字有沒有出現。下節另做有排序的清單實驗。

| 相對於既有 28,863 筆命中，依序去重 | 新提案 | 命中 | 包含舊首選 | 未收錄 |
|---|---:|---:|---:|---:|
| 基本部件的鍵位規則 | 0 | 0 | 0 | 0 |
| 整字末筆與外框 | 2,275 | 590 | 426 | 1,685 |
| 筆順分節 | 2,937 | 180 | 148 | 2,757 |
| 並列高度與點的位置 | 256 | 14 | 12 | 242 |
| 對稱部件穿插 | 15 | 1 | 1 | 14 |
| 其他部件序列重組 | 5,701 | 1,129 | 987 | 4,572 |

B5 單獨套用部件和十一類補碼限制命中 25,694 筆。舊主拆法有 56 筆命中涉及十一類以外的補碼，仍待釐清。上方聯集保留舊提案，不能當成替換主拆法後的正確率。

取音、英文詞義與數字能重現部分基本鍵位，這輪沒有額外命中。聯集多命中 1,914 筆，累計 30,777／71,897（42.81%）。新增 1,015 組「模式、字」能命中至少一個原碼，另有 9,270 筆新提案與原表不符。要求整個 IDS 結構對齊後才拆穿插形，排除了先前僅靠字串定位的三筆命中。

剩餘 41,120 筆中，6,895 筆非漢字、544 筆不在對應模式的生成範圍、18 筆未產碼、17,707 筆的字有產碼但在該模式全部未命中、15,956 筆另有其他字碼命中。同一字可能重複計入。這些分類只用於研究，沒有核定任何例外。

### 排序後的 B4 與 B5

此對照從 B4 的既有候選開始，沿用 B4 的候選分配、權重、字頻與輔助選字鍵保護，將七欄提案去重後加入尾端。這個起點與上方結構碼聯集不同。清單以相同模式、字碼下的完整序列逐項比對。測例驗證保留所有 B4 原位置，並在 `rules-order.json` 分開列出相對於產品原表的增減。

| 候選分配 | 命中配對／71,897 | 首選一致／56,620 | 全清單一致／56,620 | 原表外字碼 | A2 位元組 |
|---|---:|---:|---:|---:|---:|
| B4 | 29,837 | 23,144 | 18,652 | 47,634 | 1,036,922 |
| B5 | 29,906 | 23,184 | 18,591 | 48,552 | 1,051,494 |

B5 首選多符合 40 組，但完整清單有 31 組改善、92 組退步。即使原位置不變，追加候選仍可能影響選字和翻頁。這項實驗不能通過產品相容性驗收。兩個索引都只存在測試暫存目錄。

Windows 本機測試兩個 A2 索引，各檢查 3,817,216 個前綴或字碼。只對非空且結果一致的查詢交錯計時，先暖機，再取九輪中位數。紀錄見 `checks.csv` 與 `speed.csv`。

| 查詢 | 每批筆數 | B4 ns／次 | B5 ns／次 |
|---|---:|---:|---:|
| 逐鍵 | 107,034 | 23.88 | 23.88 |
| 完整碼 | 78,607 | 38.00 | 38.47 |
| 反查 | 38,642 | 140.73 | 138.35 |
| 下一鍵 | 22,415 | 55.14 | 55.41 |

這輪未顯示逐鍵加速。數字只代表預先建好索引後的 C++ 查詢，不含生成時間、候選視窗、輸入服務或 Android JNI。測例檢查結果、樣本數和計時有效性，不把單一主機的時間當作固定門檻。

### 每字只取一個主碼

為了檢查拆法本身，`decoder-rules` 也會獨立建立兩個對照組。每個模式下每個字至多產生一個碼，必需部件無法辨識時留空。兩組都不加入簡碼、容錯碼或人工順位，同碼依公開字頻降序、Unicode 碼位升序排列。先對兩個檔案各取 SHA-256，再依基本、分節的順序串接原始摘要取 SHA-256。`single_sha256` 為 `a6c8148c807bf8dff8427d99bd54567112dfca3dd9b62d189511f7060f305d66`。

- 基本組使用 B5 第一欄的部件與補碼。
- 分節組依[取碼教學](https://boshiamy.com/tutorial_beginner.php?page=4)實驗大根與獨立分節。先查找田形框上下伸出的直筆、對稱穿插及三面包圍。若拆法分歧，筆畫總數須吻合，且第一個不同部件須符合較大根的筆畫範本才改取。已知的連續點筆另依方向與相對位置判斷二至四點。補碼採整字收筆。這些幾何條件仍是待驗證的假設。

兩組的字碼與順位在讀入參考資料前即凍結。完整清單與首選的對照收錄在 `rules-order.json`，查詢測例沿用相同的 A2 編譯及九輪計時，寫入 `single/checks.csv`、`single/speed.csv`。結果與前兩項實驗分開，不加總。

| 單一主碼 | 產生配對 | 命中配對 | 首選一致 | 全清單一致 | 原表外字碼 | A2 位元組 |
|---|---:|---:|---:|---:|---:|---:|
| 基本 | 39,575 | 25,694 | 20,005 | 17,522 | 9,788 | 372,376 |
| 分節 | 39,904 | 25,077 | 19,455 | 17,068 | 10,270 | 375,490 |

相對基本組，分節組有 631 筆新命中，失去 1,248 筆命中。完整清單有 404 組改善，858 組退步。這兩組都刻意省略多碼，不能用這個結果估計加入簡碼後的完整覆蓋率。

`single-steps.json` 使用同一批已凍結的輸出，每次改變一個因素，比對前後命中集合。先保持部件不動，只換成整字末筆補碼，得到 25,207 筆命中（增加 590、失去 1,077）。保持這個補碼再改分節，得到 25,077 筆命中（增加 41、失去 171）。兩步的淨變化分別為 −487、−130。不能將整字末筆辨識的結果全面覆蓋已知補碼。

Windows 同輸出測試每批有 25,090 次逐鍵、31,298 次完整碼、37,294 次反查和 12,851 次下一鍵查詢。兩個暫存索引各檢查 3,817,216 個前綴或字碼。九輪中位數如下。

| 單一主碼 | 逐鍵 ns／次 | 完整碼 ns／次 | 反查 ns／次 | 下一鍵 ns／次 |
|---|---:|---:|---:|---:|
| 基本 | 25.49 | 31.53 | 91.57 | 36.71 |
| 分節 | 25.59 | 31.44 | 91.82 | 36.62 |

### 只在基本規則無法取碼時補入

保守組在建表時使用同一批獨立生成的單一主碼。僅考慮基本組無法取碼的字，略過基本組已有的字碼，也略過既有字碼後接 `vrsfwlcb` 任一鍵的組合。以兩輪輸出核對 `supplement_sha256` 為 `fd11af001dd235d09bf0d3349cfa67fab2930b27e245608419ab3d7d91b0021a`。沒有查詢時的額外搜尋。

保守組在基本組上增加 274 筆配對，其中 162 筆與原表相符，112 筆不符。共命中 25,856 筆，首選符合 20,129 組（增加 124），完整清單符合 17,622 組（增加 100）。基本組已命中的配對、首選及完整清單都沒有損失，但原表外的字碼從 9,788 增至 9,858。

基本組的 33,887 組完整碼和 39,575 組反查結果全部保留。14,284 個原有可接續前綴中，14,106 個下一鍵集合相同，178 個增加選項。另多出一個可接續前綴，沒有原本到此為止的完整碼變得可接續。測例同時比對 Python 產生的前綴集合與 C++17 讀取 A2 的結果。這些差異仍會影響提示，不能據此取代現行產品資料。

兩組索引為 372,376 和 374,990 位元組。Windows 另以相同輸出交錯量測，基本組與保守組的九輪逐鍵中位數分別為 25.72 和 26.00 ns，每批 28,610 次，沒有觀察到加速。測試明細在 `reserve/checks.csv`、`reserve/speed.csv`。

## B4 部件實驗

沿用 [取大根、截長與補短](https://noworneverev.github.io/learnliu/) 的基本做法。從 IDS 的地區字形拆出部件，利用部件末筆的幾何判斷和下一層結構，測試不同拆法。程式只讀前述的公開形狀資料及自行生成的中間檔。共用 [C++17 取碼函式](../shared/decoder/formula.hpp) 以整個字為單位取前三根及末根，短碼只補一次，必要位置含未知部件時不輸出。例子為 `佳 → 亻圭 → 亻土土`，部件拆法可產生 `pyy`。這只證明能推導這個字碼，尚未證明實際選字順位。

完整版本在 B3 既有候選尾端增加部件變體。精簡對照只保留主要拆法、獨立簡碼和主要部件推導。兩者同步凍結，比對前須通過清單 SHA-256 `93ba8e860db3f72afedaa063481b824250dbbef50f41a171c87867bb331d2f18`。

```powershell
& $tp --root build/testpilot liu_kai_decoder --case decoder-b4-formula
& $tp --root build/testpilot liu_kai_decoder --case decoder-b4-compare
& $tp --root build/testpilot liu_kai_decoder --case decoder-b4-release-parity
```

| 方案 | 命中配對 | 首選相同 | 完整清單相同 | 原表外字碼 |
|---|---:|---:|---:|---:|
| B3 | 29,343 | 22,901 | 18,694 | 38,229 |
| B4 完整 | 29,837 | 23,144 | 18,652 | 47,634 |
| B4 精簡 | 26,120 | 20,621 | 17,976 | 10,045 |

完整版本多產生 16,078 筆，494 筆命中，244 組清單轉為完全相符，另有 286 組從相符變為不符。精簡版本減少額外字碼，但少了 3,223 筆既有命中。兩者都不能切換到正式輸入。效能測例的 `next` 欄只比較兩邊具有相同非空合法後繼集合的前綴，包含四種模式，每輪核對完整位元遮罩的校驗值。

## 歷次實驗的重跑範圍

要重測下一鍵判斷，分別在基準提交 `71060a9` 和目前的乾淨工作樹執行 `decoder-b4-formula`。先比對 `speed.csv` 中 `next` 的查詢數及校驗值，再比較九輪的中位數。兩版的測速輸入都為 16,441 個前綴。新版還會驗證每種模式所有長度 0 到 3 的前綴，包含沒有合法後繼鍵的情況。載入時每區段額外保留 32 個 32 位元遮罩，共 512 位元組。磁碟格式沒變。

- B1 的三個版本命中同樣的 19,750 筆配對。原始、混合、分層的首選命中依次為 15,335、15,377、15,495 組，完整清單命中為 12,655、12,737、12,730 組。`evaluation.json` 也保留順位翻轉統計。
- 歷代索引測例針對相同的離線資料比較 TSV、排序陣列、首兩碼分層、A1、最小完美雜湊、字首樹與 A2。字首樹只衡量資料結構。舊實驗曾從原表擷取例外的步驟不會進入公式生成。每種索引逐筆核對後，分九輪打散順序，分開啟動行程，輸出 `verified.csv`、`memory.csv`、`timings.csv` 與 `metrics.json`。歷史格式限固定版本的 BMP 單字資料，只在測試暫存目錄建立。
- 按需實驗固定使用 B2 主表和 B3 額外生成的 6,345 筆。依序使用 0%、1%、10%、100% 的合成擴充請求比例，各自對三種策略跑九輪、每輪九批。每輪交替起始順序，記錄 972 筆原始樣本。按需只在要求擴充的最後一鍵查詢。每鍵雙查會讀取全部擴充範圍。只查主表的策略僅核對主表結果。此處計算已載入索引的查詢成本，不包含冷啟動或罕字操作介面。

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
- B1 和 B2／B3 的 `speed.csv` 保留九輪各九批的平均時間，每輪交換先後順序。每筆輸入在兩版的非空結果和順序必須相同，並核對輸出校驗值。這個比較只變動生成資料。
- `windows-load.csv` 分別以五個新行程讀取全表並建好兩個方向的索引。記錄微秒、私有位元組與工作集增量，保留作業系統檔案快取。`windows-stroke.csv` 核對繁中每個有效字碼的全部前綴，含空結果，九輪交錯測量。兩者都回傳 Unicode 純量，現行 TSV 路徑包含 UTF-8 轉換。這個比較只變動查詢實作。
- 以上量測不含 TSF、編輯框、候選視窗或 Android IME 事件。雙端正式接入及發版另需各自的操作回歸、隱私和打包驗收。
