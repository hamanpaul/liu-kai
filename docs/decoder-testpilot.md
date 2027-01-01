# 共用解碼器的 TestPilot 測例

[議題 #46](https://github.com/hamanpaul/liu-kai/issues/46) 的 C++17 核心位於 [shared/decoder](../shared/decoder)。測試從 [YAML 案例](../testpilot/liu_kai_testpilot/decoder_cases) 進入，透過 [plugin](../testpilot/liu_kai_testpilot/decoder.py) 呼叫 [repo 內的工作程式](../testpilot/workloads/decoder)。Windows 建置會封裝產品 A2。實驗字碼、測量程式及建置用例外表不進入輸入法。

### 產品雙層候選

[`layers.tsv`](../shared/testdata/decoder/layers.tsv) 是 Windows 與 Android 的共同測例。依[產品查詢契約](decoder-engine-interfaces.md#產品查詢契約)核對首層、第二層、選字、前綴、反查與同音。另執行 `decoder-engine-release` 比對發行資料。

使用 TestPilot 1.0.0，從 `testpilot` 目錄執行 `testpilot --root <報告目錄> liu_kai_decoder --case <案例>`。以下兩個量測案例都用環境變數 `LIUKAI_LAYER_INPUTS` 指向成對的未追蹤測試產物。基準版為 `a95dbe1`，對照版為雙層產品。每輪重播第一層四模式的 56,620 組完整碼、195,512 個字根鍵。只核對索引與重播條件，時間不設門檻。

- `decoder-windows-layers` 從 `baseline` 和 `final` 各讀取 `source/bundle/package/versions/<版本>/x64`。保留基準提交以供擷取標頭。以相同編譯器建置兩支測量程式，暖身後交替啟動，各取 12 輪，記錄載入、首鍵後的行程私有位元組及字根鍵耗時。
- `decoder-android-layers` 使用 `apk-before` 和 `apk-after` 兩份工作目錄。兩邊都以本版的 [LayerProfile.kt](../testpilot/workloads/decoder/kotlin/LayerProfile.kt) 執行 `:core:decoderProbeJar :app:assembleRelease`，以 `d8 --min-api 30 --lib <SDK>/platforms/android-35/android.jar --output build/layer-profile core/build/libs/decoder-probe.jar` 產生探針（先建輸出目錄）。用 `ADB_EXE` 和 `LIUKAI_EMULATOR` 指定已開機的 x86_64 模擬器。各啟動三次獨立 ART 行程，從未簽署 APK 讀取索引與對應原生程式庫，量載入後私有記憶體及包含下一鍵查詢的按鍵耗時。

### S3 繁中全碼與共用部件

`decoder-engine-full-rules` 產生 `lessons.json`，列出 13 個規則模組、固定 147 例、來源與輸出雜湊。部件切法的使用字數扣除部件本身，同字重複使用只算一次。每項切法和片段字根都要至少兩字共用。

`roots.tsv` 中的 `fragment` 表示沒有獨立字元的字根。`components.tsv` 用方括號界定這類字根，例如 `[⿻廿二]八`。完整 IDS 子樹可由大根優先規則比對。只有筆形序列的字根缺少空間關係，限部件表明示的切法使用。來源以片段的各個 Unicode 碼位組成穩定 ID，和載入順序無關。

`decoder-engine-traditional` 先隔離產表並驗證上述兩個雜湊，再由 `compare --target full-rules` 讀取基準。`report.json` 的 `full_rules` 同時列出主碼及任一全碼命中率。此階段不生成簡碼，測例仍保留後續階段的零欠帳條件。

`debt-reasons.tsv` 逐列標記排查方向，`debt-reasons.json` 列出筆數及代表例。分類只讀 `compare` 的缺列和多產清單，不更動 `report.json` 的未分類欠帳，也不由碼長猜測用途。

- 已產碼但缺該列，暫列「缺規則」，包含尚未判明用途的其他碼。
- 未產碼時，沿繁中 IDS 尋找未解的具名末端，排除整字本身、已知字根與部件、圈號筆數。依整個繁中範圍內不同母字數最多的末端分流，兩字以上列「缺部件」，一字列「單字專用部件」。
- 找不到上述線索的未產碼字列「資料缺或異體」，仍需人工區分缺資料、異體或未實作的結構規則。多產列直接沿用 `extra.tsv`。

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

外掛指令會將失敗測例的 ID、類型及說明印到標準錯誤串流，CI 可直接在步驟記錄查看。使用私有對照檔或補丁的解碼器工作程式若以非零狀態結束，說明會提示檢查資料雜湊與對照版本。

| 測例 | 驗證範圍 |
|---|---|
| `decoder-contract` | 合成字表編譯、四模式、正反查、輔助鍵優先序、前綴、萬用字、非 BMP、截斷、重算 CRC 後的非法索引 |
| `decoder-a2-contract` | 以合成結構和筆畫驗證大根辨識、分節和補碼，再拆出合成配對與順位，刪除基準輸入後重建。另驗證混合候選、全例外、無例外、空區段、錯版與損壞 |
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
| `decoder-han-extensions` | 在不讀原表的情況下用擴充 G 至 J 的公開字形補查缺失主碼，核對 C++17 補充平面正反查及輔選 |
| `decoder-shortcuts` | 先凍結整字和部件縮碼，再分別量測提案命中、字頻首選和既有 B3 分配的差異 |
| `decoder-rules` | 只給公開輸入，獨立驗證 B5 取碼、分節和視覺順序，另驗證 B6 打繁出簡和假名、B7 整字和子樹的結構辨識、B8 主碼選擇和地區部件、B9 跨模式取碼、B10 依繁簡對應方向轉換輸出、B12 簡速部件、兩鍵簡碼與符號、B13 分節與補碼、B14 地區筆順、B15 交形、B16 共用部件變體、B17 局部邊界與字形轉換、B18 拆法交叉核對、B19 假名與符號、B20 結構與大根優先、B21 部首形音義、B22 四鍵拆法、B23 到 B37 的單一主碼及取碼優先順序。分別凍結兩次相同的字碼與候選清單 |
| `decoder-rules-compare` | 重現 B5 到 B10、B12 到 B37 的凍結值後才讀取原表，量測新增命中、剩餘缺口、候選順序與 A2 查詢速度 |
| `decoder-rules-audit` | 輕量比對凍結後的規則提案與各主碼，分開列出缺少、多出、首選及整列順序 |
| `decoder-jni-host` | JDK 17 載入同一個 C++17 核心，核對 Unicode、順序、反查、輸入邊界、重複關閉與 JNI 查詢時間 |
| `decoder-ndk` | 以 CMake 3.22.1、NDK 27.0.12077973、API 30 建置四種 ABI，記錄連結前引用的外部符號與移除偵錯符號前後的大小，兩者都檢查 ELF 架構及 JNI 入口。實際 APK 大小以 `decoder-android-release` 為準 |
| `decoder-android` | 只在指定且已開機的模擬器用 ART 載入合成資料、DEX 及共享程式庫，執行與桌面相同的 Java 與 Kotlin 逐鍵測試。結束清除暫存檔 |
| `decoder-kotlin-events` | 在 Kotlin 的 LiuEngine 依序換用原有 CompiledTable 和 JNI 查詢，逐鍵核對上屏、事件消耗、智慧鍵盤、組字、頁面、提示及候選。另驗證讀音排序權重與萬用字 |
| `decoder-windows-portable` | 免安裝版封裝與安裝版的字表、工具逐檔相同；同一串按鍵（固定案例加六組設定、五種模式的固定亂數）送進真正的 TSF 服務與免安裝版，共 67,858 個事件逐一比對吃鍵、出字、組字、候選、提示與模式 |
| `decoder-windows-portable-input` | 在拋棄式桌面執行免安裝版：WinForms、RichEdit、WPF、主控台與 Edge 的出字、候選位置、密碼欄、換輸入框、改設定、結束後恢復，以及資料夾外沒有留下檔案或登錄。會攔截整個桌面的鍵盤，所以只接受 GitHub 代管執行機或 `LIUKAI_WSB` 指定的 Windows Sandbox；`wsb` 要從一般權限的終端執行，以系統管理員身分執行時不會回應 |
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
| `decoder-b4-release-parity` | 純公式研究對照，單獨計算繁中 `pyy → 佳` 的推導結果。此研究對照本身不改變第一層；產品以第二層的單根字拆根碼收錄該碼 |

`decoder-android` 使用 `ANDROID_HOME` 下的 build-tools 35.0.0、platforms/android-35、platform-tools，以及上述 NDK 和 CMake。另需 `JAVA_HOME`。以 `LIUKAI_EMULATOR` 指定 adb 列出的單一 `emulator-<port>`，不接受實體裝置。測例不會開新模擬器、安裝 APK 或更換預設輸入法。裝置與桌面皆以同一個三候選合成碼暖機，九批各十萬次，保留 `jni-batches-ns.json`。完整 Android IME 的端對端測試仍由 `liu_kai` 外掛及 `scripts/emulator-e2e.sh` 執行。

## 平台驗證

Gradle 以隔離的 `decoderProbe` source set 封裝 [Kotlin 測例](../testpilot/workloads/decoder/kotlin/DecoderEvents.kt) 和 [JNI 介面](../shared/decoder/jni)。需要 JDK 17 和專案的 Android SDK。若依賴已齊，可設 `LIUKAI_GRADLE_OFFLINE=1`。Windows 的等效測例使用 [原生輸入引擎](../windows/native/engine.hpp) 和 [唯讀索引介面](../windows/native/indexed_table.hpp)，其中 CP950 判斷需使用 Windows 系統 API，因此在 Windows CI 執行。

```powershell
& $tp --root build/testpilot liu_kai_decoder --case decoder-kotlin-events --case decoder-windows-events
& $tp --root build/testpilot liu_kai_decoder --case decoder-ndk --case decoder-android
```

對照重點包括輔助選字與前綴衝突。合成資料的 `xv` 已有完整字碼，`xr` 沒有完整字碼但可接成 `xra`。Windows 將 `xr` 視為選第三字，Android 保留組字。兩端各自與原有行為比對。這些測例走輸入引擎，不模擬 TSF 宿主、觸控或畫面繪製。發版還須另驗收裝置完整輸入流程。

## 盲測輸入

將下列未修改的來源放在 `LIUKAI_BENCH_DATA` 指向的 repo 外目錄。個人字表、正式字表、下載資料與生成物一律不加入版本控制。生成器會驗證 SHA-256。

| 相對路徑 | 版本 |
|---|---|
| `inputs/ids.txt` | [CJKVI IDS 86b4d16](https://github.com/cjkvi/cjkvi-ids/blob/86b4d16159f0079437870408f0ca186e529015db/ids.txt) |
| `inputs/Unihan.zip` | [Unicode 17.0.0](https://www.unicode.org/Public/17.0.0/ucd/Unihan.zip) |
| `inputs/graphics-bddc96d.txt` | [Make Me a Hanzi bddc96d 的 graphics.txt](https://github.com/skishore/makemeahanzi/blob/bddc96d41bef78427ed0e034e9f7e31d71fd1b92/graphics.txt) |
| `inputs/animcjk-5bcfade/graphicsZhHant.txt` | [AnimCJK 5bcfade 繁中](https://github.com/parsimonhi/animCJK/blob/5bcfadee2ecdea8f87bea22fef6985017b116191/graphicsZhHant.txt) |
| `inputs/animcjk-5bcfade/graphicsJa.txt` | [AnimCJK 5bcfade 日文](https://github.com/parsimonhi/animCJK/blob/5bcfadee2ecdea8f87bea22fef6985017b116191/graphicsJa.txt) |

最後兩份檔案僅供 `decoder-rules`、`decoder-rules-audit`、`decoder-rules-compare`、`decoder-a2-compat`、`decoder-a2-rebuild` 使用。請一併保留 [AnimCJK 授權說明](https://github.com/parsimonhi/animCJK/blob/5bcfadee2ecdea8f87bea22fef6985017b116191/licenses/COPYING.txt) 及 [Arphic Public License](https://github.com/parsimonhi/animCJK/blob/5bcfadee2ecdea8f87bea22fef6985017b116191/licenses/APL/english/ARPHICPL.TXT)。本實驗只在本機讀取筆畫中線，未將這些資料放進安裝檔。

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

尚未完成通用規則。未解釋的配對全部列為待查。以下 TestPilot 相容性實驗使用 `split --audit` 和 `link --audit`，只證明 A2 能保留既有操作。研究檔使用 `unresolved.a2` 和 `LKOR0001` 或 `LKOR0003` 順位檔，改檔名也無法用於一般 `link`。

正式 `split` 遇到任何未列明的差異就會在寫檔前停止。通用規則驗證完成後，確實無法解釋的配對才可透過 `--reviewed` 傳入含 `section`、`code`、`text`、`reason` 四欄的本機 TSV。每筆要有原因，拒絕重複、過時及已可推導的項目。一般 `link` 使用 `exceptions.a2` 和 `LKOR0002` 或 `LKOR0004` 順位檔。這項檢查無法代替對原因的實質審核。尚未為產品建立正式例外清單。

相容性實驗使用[編譯器](../shared/decoder/compile_index.py) 依序加入 B4 主拆碼、完整展開單一部件的結構碼、[IDS 部件縮碼](../shared/decoder/hierarchy.cpp) 和 B3 依空位與字頻選出的整字簡碼。按模式、字和完整字碼去重。跳過空碼、第二欄推測的替代末筆和未經分配的整字簡碼。成品、例外及待查索引維持每模式 65,535 列的上限。

B9、B10、B12、B13、B14、B16、B17、B19、B20、B22 和 B24 的繁中研究來源分別有 66,460、67,726、68,513、68,672、68,826、69,148、88,258、88,799、89,058、90,393 和 90,428 列。若有來源模式超出 65,535 列，研究模式使用 `LKOR0003`，正式建表自 B13 起使用 `LKOR0004`。順位紀錄的權重占低 7 位元，最高位元用作來源列號的第 17 位元。每模式最多 131,072 筆，超過即停止。為核對超出 A2 容量的來源，依固定模式順序加入小端序 32 位元筆數，再按原順序逐筆加入鍵、碼位、權重、列號及碼長（`<IIBIB`）計算雜湊，包含未採用的提案。其餘模式的列號高位為零。原有 `LKOR0001`、`LKOR0002` 仍以 A2 位元組核對來源。

`decoder-a2-contract` 以合成資料重現正式建表無法載入 65,536 列提案。修正後，65,536 列且有逐筆審核的差異、65,537 列完全由公式覆蓋、131,072 列取最後一列均可連結到相同的預期成品。超出來源上限、成品過大、未核准、過時、混用兩種順位檔或改動未採用的來源列均須失敗。這項測試沒有核准任何實際字表資料。

接著由[共用建表程式](../shared/decoder/proposals.py)依序加入 B5 七欄未排序提案、保留 B4 清單的 B5 排序實驗以及分節主碼。三者只使用公開資料生成，保留既有結構碼的列號，按模式、完整碼及字去重。部分 B2、B3 的字形與幾何推導僅出現在排序實驗，直接使用七欄聯集會遺漏它們。繼續加入 B6 的繁簡轉換與假名、B7 的三種結構讀法、B8 的地區取根、B9 的跨模式主碼、B10 的單向轉換、B12 的簡速部件、兩鍵簡碼和符號、B13 的分節與補碼、B14 的地區筆順和 B16 共用部件變體，按相同條件去重。結果不能和個別實驗的命中數直接相加。

兩次獨立生成的結果必須逐位元組一致。`derived-freeze.json` 各階段須符合下列 SHA-256 才能讀取舊版對照資料或待查資料。合成測例另驗證不同模式重複配對、同碼多字、規則交疊和部件資料錯行。

| 階段 | SHA-256 |
|---|---|
| `derived` | `135cd3479ca9b8601d2c65fea6dcb640efffe3c34935a64ecc7e2cf0a7180246` |
| `integrated` | `ba6922ed85c282d582930e1da45af0bb29466c7780adbfa2f9515f25b28c66ee` |
| `projection_order` | `0995b10b09754bf9a0798058d5a73327073e94167181964cef63acb2219e9471` |
| `vacant_order` | `5deeaeb48a72e916f80540598b2a31b26df4557a0ef29966123b92e48fa58c4e` |
| `projected` | `1d31eaf8608c5d506435d7d7b7d1f48b6d018ec696337f01f885f017b099a948` |
| `tree_order` | `530784929f9494c7ca27e22072607903542d8a5008f21e00e6ef5186c71a8334` |
| `nested` | `49947fb4513f5d7f481b9c7c46208c4e86dde70faf62fbd4c645a6601d55677d` |
| `regional_order` | `58b50d8dde36a8397e79aec1068cba3ec4dd46a5866922f52d0d3fd040d4b5c7` |
| `regional` | `a2142bb312616c0939808ee67143287848385dd0df4d1aea7bb0725d45486181` |
| `filled_order` | `693ead70f44e455d11e3ee1eba97e7a591e9224a6e912812b48f0b1f53a936d5` |
| `common_order` | `e3c91de52380c7882e70da0d12087741228961cabbf4ad95e0164ed38ee1f7e5` |
| `variant_order` | `588ca80d042faf3d885b1420141fe9754ffba1df12fabdd83961089f3abf31eb` |
| `transfer` | `6a4cb4cb04ea41f10423e3c1656e1e07a960a811b8bbe49fa8f1285d5a84f39d` |
| `transferred_order` | `c98809116703d124c8f078b27d4b9db8117aee079e139429e20e72b1a8076d22` |
| `paths_order` | `94959ff8b1e93f28a5e02bc3a4c76abacf93261bd0305f16086cd2e72f91ec73` |
| `converted` | `68f9f7741e6824031d64c56e36a833158ba261eb56a307f294072fd544a30710` |
| `converted_order` | `9c33bb671225549425d428ada7444d786f9d14c5aa70096ac6837b723b6392bc` |
| `traditional_input_order` | `4b1b7494ae8552fb63f814b2d7062e4318528a1e1a6b81ef5400cd75a20cb0d1` |
| `other_form_order` | `b6e48c248f7ff6813956c719fe5fc58742fc721344939f603016eeea18f01e21` |
| `sealed_order` | `76d7734b29a9b5687db2f47e80efdc149f6967d9bbdd58411ac55889339e0cf7` |
| `canonical_order` | `c3cabfc2fe349f0b0fdc58ba2ee24e4d899280328be52f3fac45bf4de393bfbf` |
| `priority_source` | `0d731d2e08cbf52aa75ac54416d5e4d3c89e86689e91dbdb8fad451c8d82a434` |
| `unified_order` | `9e4c95015cdbcad66c857fee998f1774df7c5969c157eb16592b611327d6a176` |
| `proven_order` | `4ac2b4cd95af8d181063633b9c79cd944b747c246eda898e80c5672a1f87f30e` |
| `qualified_order` | `7aed3913f367bef75830ee226ece2bd37c7b0eb4410749222b965c3523163099` |
| `root_origins` | `f5051233202ae6e9ea7765ace3bcc79ddb67705f3824fe6529f7ceb351f36c2b` |
| `terminal_proof` | `7a606d6ad0a823d9c61368230ae27c23a83b525174142959e11a844edcdda9be` |
| `traced_order` | `3707229d990e7968c36cb7472d477e733b3c515b8081b066a83812b4fe1b4f81` |
| `confirmed_order` | `c3cabfc2fe349f0b0fdc58ba2ee24e4d899280328be52f3fac45bf4de393bfbf` |
| `engine_direct` | `3a58ae64846d8d6dffafe46c562e91f0c8402e6ccbecb9a93bf2675926ef0a3c` |
| `engine_order` | `4894b1fd9740887eec1571c887a68e26cd8576d01c7adf1e969b8f38fa01193c` |
| `grid_direct` | `27090e33146bdc63ef2a1afff436723f10bd0993942dab4ab6a2db60c58099cd` |
| `grid_order` | `73791a54a1df504d8a03e8ffadcf043c9ec76484c9d123f7edc11e3fae31147a` |
| `walls_direct` | `93860e5bca0e816add81070cc54fcfb07c7c6547c19bc59c8804764dbd78c8d2` |
| `walls_order` | `b15499a1eb42dade60f8bf929a6a5d34fa6ddf6d86f949e75e2042f9b61b3593` |
| `marks_direct` | `a526ac18231fb023e48b0cf4a2cd9275b903ba162e213b810eb751d59ed781ba` |
| `marks_order` | `8aa299352a888219cd7bb0e0c8c2af2ccbbf134bc5f7e86e5cb384f335bd1167` |
| `boundary_direct` | `420515075d709f05042f39c2def80706cf54de7b3073004ec274fe1985b5decd` |
| `boundary_order` | `3da0e52101cbe736d7dbdf9c29680b4c57cdac40123bb31ab82aa2056984af1d` |
| `layout_direct` | `c973779377c83ddc93219ba061558a1341cf5b799d4f7c57f809b14031a62294` |
| `layout_order` | `2deabaa4d8457764d155304034d7109bac1971d0a3180bd873e7e5b9d9f9443b` |
| `families_direct` | `fb9b4642832cc0a88b78e2e2b92e01115a0608d6cc0a8623dc2f01eb8aaaead1` |
| `families_order` | `75dc16d444030587fbacb7cbbf8e5930dbbc025c40e9bbd32d206d738a771a33` |
| `outlines_direct` | `1d4e314bbaee7bd55cd4659ee2e4fba1f1f738518ffaacca406926f773ffc5b8` |
| `outlines_order` | `0a92f392d1253d06a37ea5692e2829e7b0590284dfc0529dfd2f85b8f7108235` |

吻合的 37,713 筆在順位檔留下索引與權重。未命中的 34,184 筆既有配對放入待查索引。原表沒有標示用途，因此不以碼長猜測分類。176,697 筆未採用的推導不會占用空碼或影響合法前綴。順位檔仍決定哪些提案可用及其位置，這項量測只代表公式能產生既有配對的比例。

| 累計套用的規則 | 生成配對 | 與原版相符 | 本步新增命中 | 待查配對 |
|---|---:|---:|---:|---:|
| 主拆碼 | 39,655 | 25,750 | 25,750 | 46,147 |
| 加入完整展開 | 77,489 | 26,350 | 600 | 45,547 |
| 加入 IDS 部件縮碼 | 121,321 | 28,562 | 2,212 | 43,335 |
| 加入 B3 已分配的整字簡碼 | 123,347 | 28,863 | 301 | 43,034 |
| 加入 B5 與先前的地區替代拆法 | 147,419 | 32,063 | 3,200 | 39,834 |
| 加入 B6 的打繁出簡與假名 | 149,177 | 32,848 | 785 | 39,049 |
| 加入 B7 的結構讀法 | 151,724 | 32,883 | 35 | 39,014 |
| 加入 B8 的主碼選擇和地區取根 | 152,053 | 33,066 | 183 | 38,831 |
| 加入 B9 的跨模式主碼 | 154,398 | 34,090 | 1,024 | 37,807 |
| 加入 B10 的繁簡輸出轉換 | 157,599 | 34,760 | 670 | 37,137 |
| 加入 B12 簡速部件、兩鍵簡碼和符號 | 160,532 | 35,369 | 609 | 36,528 |
| 加入 B13 分節及補碼 | 160,899 | 35,385 | 16 | 36,512 |
| 加入 B14 地區筆順 | 161,766 | 35,440 | 55 | 36,457 |
| 加入 B16 共用部件變體 | 162,372 | 35,609 | 169 | 36,288 |
| 加入 B17 部件邊界及字形轉換 | 209,069 | 36,752 | 1,143 | 35,145 |
| 加入 B19 假名、符號與單位 | 211,233 | 37,532 | 780 | 34,365 |
| 加入 B20 結構與大根優先 | 211,808 | 37,534 | 2 | 34,363 |
| 加入 B22 四鍵保留組 | 214,346 | 37,660 | 126 | 34,237 |
| B24 主碼優先，保留 B22 各種拆法 | 214,410 | 37,713 | 53 | 34,184 |

| 產物 | 位元組 | 內容 |
|---|---:|---|
| `audit/unresolved.a2` | 283,852 | 標準 `LKAI0001` 四區段。依原始出現順序收錄待查配對與權重，保留各自反查 |
| `audit/ranks.bin` | 188,677 | `LKOR0003` 小端序。記錄公式、待查資料、合成成品三個 SHA-256、四個區段的保留筆數，接續每筆 5 位元組的目標順位、公式列號與原始權重 |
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
$env:LIUKAI_A2_PATCH = (Resolve-Path 'build/decoder/compat/b1f55646bb347e10/audit').Path
& $tp --root build/testpilot liu_kai_decoder --case decoder-a2-rebuild
if ($LASTEXITCODE) { throw '獨立重建未通過' }
```

匯出目錄依 `a2-sha256.json` 中 `audit/ranks.bin` 雜湊前 16 碼分隔。不同生成規則的資料檔互不相容，請保留原目錄並用上方命令另行匯出。相對於 B22，B24 的待查索引少 428 位元組，順位檔多 265 位元組，兩檔合計減少 163 位元組至 472,529 位元組。重建主索引逐位元組不變。

`decoder-a2-compat` 逐一回放四種模式的 56,620 組完整字碼，每組追加空白鍵，共 252,132 次按鍵。Kotlin／JNI 在主機上和現行 LiuEngine 對照。Windows 主機還會用同一組輸入比對原生 InputEngine，核對兩端回放次數。這些測試涵蓋出字引擎，尚未涵蓋系統輸入框或安裝流程。

獨立重建只需公開輸入和 `LIUKAI_A2_PATCH` 指向的目錄，首輪匯出的 `lookup.a2` 不參與生成。成品 SHA-256 為 `3f1de18e3e25524d14e71602272f21d95a039af905664f571647283415b07e6a`。原有純公式相容檢查單獨保留，不因採例外表而放寬。

## 產品索引

Windows 與 Android 正式封裝共用同一輪引擎產出的兩層索引。在乾淨 checkout 的根目錄，用 Python 3.11 以上和支援 C++17 的 `g++`（Windows 用 MinGW-w64）執行下列指令。可用 `CXX` 指定相容編譯器的執行檔。

```text
python shared/decoder/engine/build_product_index.py --cache build/decoder/public-inputs --output build/decoder/dictionary.a2
```

Linux 可使用 `python3`。指令依[固定公開輸入清單](../shared/decoder/engine/public-inputs.json)下載、核對 SHA-256，並以核對過的原始檔填入本機快取。再次執行會重驗快取；缺檔才下載，雜湊不符會停止，移除損壞檔後可重跑。產表和排序在輸出目錄下的暫存目錄執行，完成後只留下通過核准雜湊 `3f1de18e3e25524d14e71602272f21d95a039af905664f571647283415b07e6a` 的第一層索引、同目錄的第二層索引和公開輸入快取。產品生成無須 `windows/assets/dictionary.tsv`、私有資料或相容重建例外表。

### 規則差異報告

產表後，`build_product_index.py` 以第一層 `rows.tsv`、`sources.tsv` 及 `data/exclude.tsv` 重新產生 [`shared/decoder/rule-report.tsv`](../shared/decoder/rule-report.tsv)，並與 repo 內的檔案逐位元組比對。只差換行（CRLF 與 LF）不算過期。報告過期或不存在時，腳本以訊息失敗且不寫出 a2。規則、字表或排除清單變動後，加上 `--update-report` 重跑，並把更新後的報告一併提交；只有這個旗標會改寫 repo 內的檔案。

報告以 `# ` 開頭的摘要行起頭（一行說明、繁中、簡中、打繁出簡、日文各一行、合計、口徑說明），之後是以 Tab 分隔的差異清單，欄名為 `type`、`section`、`code`、`text`、`reason`。口徑如下：

- 規則推得：第一層一列只要有任一來源的 `kind` 不是 `literal`。
- 符號清單：全部來源都是 `literal`，且含 `literal.symbol`。
- 例外：其餘全部來源都是 `literal`，原因取 `literal` 的 `rule_id`。
- 多產：`exclude.tsv` 中 `reason` 不是 `converted-literal-absent-from-reference` 的列。
- 覆蓋率＝規則推得 ÷ 字碼列數；準確率＝規則推得 ÷（規則推得＋多產）；分母為 0 時顯示「—」。第一層有列沒有來源時直接報錯。

差異清單只列例外與多產，依 section（繁中、簡中、打繁出簡、日文）、type、code、text 的碼位排序，重複產生的結果逐位元組相同。

兩端封裝的 `compile_index.py product --overflow` 會再核對兩個雜湊。第二層 `overflow.a2` 的 SHA-256 為 `9eec8c7aa0c8893fb3328768456f61d1e3d28950074ac5703a2a54ca2917f7f8`。兩端隨附的 `THIRD_PARTY_NOTICES.md` 由 `build_notices.py` 依提交、固定輸入和授權原文產生。Windows 建置另加 `--windows-installer`，在共用內容後附上 WiX Toolset 的授權與原始碼位置，Android 不含這一段。

兩層合計每碼至多 20 字。繁中 `a` 依序列出「對、奪」，`aby` 可輸出「坐」。原有輔選優先。第二層缺失或損壞時仍可使用第一層，Windows 發出偵錯訊息，Android 在字表報告說明。共用契約資料見 [layers.tsv](../shared/testdata/decoder/layers.tsv)，`decoder-engine-release` 另核對全表與選字。

`decoder-a2-product` 另以唯讀的 `windows/assets/dictionary.tsv` 獨立編譯，逐位元組驗收。繁中 `pyy` 在第二層依序列出「力、佳」（單根字的拆根碼），「佳」仍只反查到 `ve`。

```powershell
$env:LIUKAI_A2_BASE = (Resolve-Path 'build/decoder/dictionary.a2').Path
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

Windows 建置需指定 `LIUKAI_A2_BASE`。GitHub Actions 的 Windows installer workflow 執行同一產表指令，依固定輸入清單快取公開下載檔。安裝包內含 `dictionary.a2` 和 `overflow.a2`。舊目錄可繼續讀取 TSV。若目錄內已有 A2 但內容毀損，禁止切到同目錄的舊檔。升級時由已核對雜湊的 A2 產生相容資料，測試包若沿用 0.1.6 或以前的版號，僅在解除安裝時移除，不為可能重用的舊版路徑排定開機刪除。

Android 發行建置需要 `LIUKAI_A2_BASE`、NDK 27.0.12077973 和 CMake 3.22.1。未設定時保留原有的本地字表及無字表開發建置。內建 A2 只載入一次，自訂詞在繁中查詢時合併，匯入的字表優先，清除後回到內建資料。以 TestPilot 的 Kotlin 逐鍵測例和原先 `CompiledTable` 的合併結果對照，涵蓋同碼優先、長碼、反查、同音排序、萬用字及翻頁。

## 拆字規則實作盤點

目前先完成引擎主體。生成階段只讀公開部件、筆跡及語文資料，兩次結果一致並固定摘要後，才核對既有字碼及候選順序。相容覆蓋率達到 100% 前不啟動雙端測試。主體完成後才評估加速，最後執行 Windows、Android 整合及發版驗證。保留既有功能、候選順序及操作行為仍是發版條件。

依行易[入門篇的規則說明](https://boshiamy.com/tutorial_beginner.php?page=4)核對 B37。教材分大根、截長補短、取碼順序三大類。這裡把截長和補短分開，取碼順序再分一般順序、眼順三項和分節六項，共 13 個驗收項。這是本專案的計數方式。[形、音、義](https://boshiamy.com/tutorial_beginner.php?page=2)用來理解基本根與鍵位的關係。簡碼、容錯、輔選及人工順序另驗，不計入 13 項。

完成表示在該項輸入已知時有明確決策和邊界測試，不靠事後挑中舊碼。部分表示有通用實作但適用條件受限，或只在某條實驗路徑產生備選。**共 1 項完成、12 項部分。三大類都還沒有整類通過。**

| 項目 | 進度 | 已有行為及限制 |
|---|---|---|
| 1 大根優先 | 部分 | `maximal_reader` 可展開同軸且唯一的具名子樹邊緣，`choose_largest` 比較首個相異根，`covers_roots` 驗證連續覆蓋與逐段筆數。局部缺根須另驗當地結構。仍受字根資格、結構與筆數資料限制。 |
| 2 截長 | 完成 | 根序給定後，`formula::compose` 取前三根和末根。中間省略處可未知，必取位置不可未知。 |
| 3 補短 | 部分 | `formula::primary` 限定十一類補根，整字數字豁免，部件不豁免。日形末根採方框類，其他形狀可用地區筆跡補判。在限定的獨立字根上核對末筆是否穿過前筆，排除接觸與折返。仍有缺筆跡及筆形衝突。 |
| 4 一般取碼順序 | 部分 | `structure.children` 沿地區字形的部件樹取序，對部分走之類後取。部件樹無法完整表達穿插筆順。 |
| 5 並排齊頂 | 部分 | 可辨識同軸分組及北形左右兩側夾住單一基本根的結構。一般並列仍需核實各根筆畫方向，未涵蓋任意巢狀結構。 |
| 6 並排不齊頂 | 部分 | 高者先取，合併「兆」兩側的點對。一般幾何判斷以整組高度一成為齊頂容差。 |
| 7 點的位置 | 部分 | 上點先取，內點及下點後取。具名雙根部件可在同地區的筆跡中比對點所在位置的輪廓。點位不明或缺筆跡時保留既有判斷。 |
| 8 四面包圍 | 部分 | 分辨田形穿框與一、曲交疊的上下界線，適用於整字及可對齊的具名部件。其他筆數與無筆跡時仍有限制。 |
| 9 一般三面包圍 | 部分 | `visual_order.enclosure` 可辨識三種外框，`independent_sections` 能從不可細分的部件中辨識反向三面框。辨識部件上端與下方冖或冂共用橫畫的情形。尚未涵蓋任意開口或穿插筆畫。 |
| 10 特殊三面包圍 | 部分 | `structure.special_enclosure` 辨識戊、戌的下角及戠的兩種地區拆法，可在內側保留已分節的根序。歧義或未辨識的形體仍有缺口。 |
| 11 點群分節 | 部分 | 可辨識部分連續點群、魚上部與四點的分界、亦與赤等四筆形，以及「州」的三組點豎。仍需局部結構與原始根序一致，單憑筆數無法認定。 |
| 12 其他獨立根 | 部分 | 可由完整的上下或交疊結構獨立取出上節，保留下節，並在合字中重用。尚有其他筆形與不明部件待驗。 |
| 13 對稱夾根 | 部分 | `section_reader` 核對完整根序，處理相同兩側、具名的相對鉤形及巢狀部件。可切分的中根和鏡像辨識仍有限。 |

對照程式見[組碼](../shared/decoder/formula.hpp)、[部件邊界與大根](../shared/decoder/structure.py)、[眼順與分節](../shared/decoder/visual_order.py)、[基本根及部件展開](../shared/decoder/roots.py)和[離線特徵](../shared/decoder/root_rules.py)。`decoder-contract` 檢查 C++ 組碼邊界，`decoder-a2-contract` 檢查合成字形和統計口徑。兩者通過只能證明受測條件，不能由此推論整類規則完成。正式輸入仍查 A2 索引。

## 漢字涵蓋率

`decoder-a2-compat` 在兩次獨立生成結果一致後才讀舊表。它另輸出 `han-coverage.json`，依 [Unicode 17.0 的 Unified_Ideograph 屬性](https://www.unicode.org/Public/17.0.0/ucd/PropList.txt) 篩選漢字。先比對模式、漢字和完整字碼三者，再依碼位去重。符號、假名與同字多碼不會灌高字數。

| 統計對象 | 命中至少一個舊碼 | 僅出現在待查資料 | 既有漢字總數 | 命中率 |
| --- | ---: | ---: | ---: | ---: |
| 繁中，僅主碼 | 12,033 | 4,846 | 16,879 | 71.29% |
| 繁中，含完整展開 | 12,202 | 4,677 | 16,879 | 72.29% |
| 繁中，再加部件與整字縮碼 | 12,473 | 4,406 | 16,879 | 73.90% |
| 繁中，整合 B5 | 13,303 | 3,576 | 16,879 | 78.81% |
| 繁中，加入 B7 | 13,309 | 3,570 | 16,879 | 78.85% |
| 繁中，加入 B8 | 13,327 | 3,552 | 16,879 | 78.96% |
| 繁中，加入 B9 | 13,429 | 3,450 | 16,879 | 79.56% |
| 繁中，加入 B10 | 13,486 | 3,393 | 16,879 | 79.90% |
| 繁中，加入 B12 | 13,487 | 3,392 | 16,879 | 79.90% |
| 繁中，加入 B13 | 13,492 | 3,387 | 16,879 | 79.93% |
| 繁中，加入 B14 | 13,495 | 3,384 | 16,879 | 79.95% |
| 繁中，加入 B16 | 13,512 | 3,367 | 16,879 | 80.05% |
| 繁中，加入 B17 | 13,633 | 3,246 | 16,879 | 80.77% |
| 繁中，加入 B19 | 13,633 | 3,246 | 16,879 | 80.77% |
| 繁中，加入 B20 | 13,633 | 3,246 | 16,879 | 80.77% |
| 繁中，加入 B22 | 13,681 | 3,198 | 16,879 | 81.05% |
| 繁中，加入 B24 | 13,691 | 3,188 | 16,879 | 81.11% |
| 四種模式聯集，僅主碼 | 13,851 | 5,340 | 19,191 | 72.17% |
| 四種模式聯集，含完整展開 | 14,041 | 5,150 | 19,191 | 73.16% |
| 四種模式聯集，再加部件與整字縮碼 | 14,334 | 4,857 | 19,191 | 74.69% |
| 四種模式聯集，整合 B5 | 15,290 | 3,901 | 19,191 | 79.67% |
| 四種模式聯集，加入 B6 | 15,297 | 3,894 | 19,191 | 79.71% |
| 四種模式聯集，加入 B7 | 15,303 | 3,888 | 19,191 | 79.74% |
| 四種模式聯集，加入 B8 | 15,337 | 3,854 | 19,191 | 79.92% |
| 四種模式聯集，加入 B9 | 15,436 | 3,755 | 19,191 | 80.43% |
| 四種模式聯集，加入 B10 或 B12 | 15,493 | 3,698 | 19,191 | 80.73% |
| 四種模式聯集，加入 B13 | 15,497 | 3,694 | 19,191 | 80.75% |
| 四種模式聯集，加入 B14 | 15,521 | 3,670 | 19,191 | 80.88% |
| 四種模式聯集，加入 B16 | 15,540 | 3,651 | 19,191 | 80.98% |
| 四種模式聯集，加入 B17 | 15,629 | 3,562 | 19,191 | 81.44% |
| 四種模式聯集，加入 B19 | 15,629 | 3,562 | 19,191 | 81.44% |
| 四種模式聯集，加入 B20 | 15,629 | 3,562 | 19,191 | 81.44% |
| 四種模式聯集，加入 B22 | 15,682 | 3,509 | 19,191 | 81.72% |
| 四種模式聯集，加入 B24 | 15,693 | 3,498 | 19,191 | 81.77% |

既有全部 71,897 筆模式、字碼、候選配對包含簡碼、容錯碼、符號和假名。主拆碼吻合 25,750 筆（35.82%），完整展開後吻合 26,350 筆（36.65%），加入部件與整字縮碼後吻合 28,863 筆（40.14%），整合 B5 後吻合 32,063 筆（44.60%），B6 達 32,848 筆（45.69%），B7 達 32,883 筆（45.74%），B8 達 33,066 筆（45.99%），B9 達 34,090 筆（47.42%），B10 達 34,760 筆（48.35%），B12 達 35,369 筆（49.19%），B13 達 35,385 筆（49.22%），B14 達 35,440 筆（49.29%），B16 達 35,609 筆（49.53%），B17 達 36,752 筆（51.12%），B19 達 37,532 筆（52.20%），B20 達 37,534 筆（52.21%），B22 達 37,660 筆（52.38%），B24 達 37,713 筆（52.45%）。各階段的漢字數分別見 `structural-coverage.json`、`ids-coverage.json`、`derived-coverage.json`、`integrated-coverage.json`、`projected-coverage.json`、`nested-coverage.json`、`regional-coverage.json`、`transfer-coverage.json`、`converted-coverage.json`、`spelling-coverage.json`、`contextual-coverage.json`、`localized-coverage.json`、`components-coverage.json`、`propagation-coverage.json`、`glyphs-coverage.json`、`largest-coverage.json`、`four_key-coverage.json`、`priority_source-coverage.json`。舊版順位仍需由相容資料還原。

### 一個字命中幾種打法

`decoder-a2-compat` 的 `han-fidelity.json` 在兩輪生成固定後，對照每個模式內各漢字的完整字碼集合。基準主拆指 B4 只取第一欄，未提供答案也算入分母。主拆只須吻合該字任一已知碼，不假設已知哪個是原表的標準碼。備選指直到加入 B22 的所有提案才合併計算，排除基準已命中的字。主拆、僅備選、未命中互斥。各模式相加會重複計算跨模式的字。

| 模式 | 既有字 | 基準主拆命中 | 僅備選命中 | 未命中 | 僅有一個既有碼時，主拆命中／總數 | 提案與既有碼集合完全一致 |
|---|---:|---:|---:|---:|---:|---:|
| 日文 | 6,696 | 4,468 | 631 | 1,597 | 2,526／3,467 | 147 |
| 簡中 | 6,765 | 4,505 | 1,099 | 1,161 | 2,469／3,316 | 138 |
| 繁中 | 16,879 | 12,033 | 1,648 | 3,198 | 7,721／9,911 | 361 |
| 打繁出簡 | 6,768 | 4,740 | 773 | 1,255 | 2,598／3,397 | 136 |
| 各模式相加 | 37,108 | 25,746 | 4,151 | 7,211 | 15,314／20,091 | 782 |

繁中基準主拆命中 71.29%，加上全部備選為 81.05%。限定只有一組既有字碼的字，基準命中 77.90%。單一既有碼不保證是全碼。全部提案中另有 71,574 筆是繁中既有漢字的額外碼，1,858 筆來自該模式舊表未收的漢字。「集合完全一致」要求同一字沒有多碼也沒有漏碼，未檢查同碼候選之間的先後。這些數字評估未經順位篩選的研究提案，與最終產品輸入的正確率分開。

### 未命中配對的分布

相容性測例的 `unresolved.a2` 只用來驗證過渡期重建，不能用來判定正式例外。

`decoder-shortcuts` 與 `decoder-rules-compare` 在生成兩次並凍結提案後，用同一模式、同一輸出字、同一字碼核對舊版。以下依序為 `shortcuts.json` 的 `gap` 分組、`integrated-gaps.json`、`projected-gaps.json`、`nested-gaps.json`、`regional-gaps.json`、`transfer-gaps.json`、`converted-gaps.json`、`spelling-gaps.json`、`contextual-gaps.json`、`localized-gaps.json`、`components-gaps.json`、`propagation-gaps.json`、`glyphs-gaps.json`、`largest-gaps.json` 和 `four_key-gaps.json`。按表列順序互斥判定，同一字可以有多筆。

| 條件 | 整合 B5 前 | 整合 B5 後 | 加入 B6 | 加入 B7 | 加入 B8 | 加入 B9 | 加入 B10 | 加入 B12 | 加入 B13 | 加入 B14 | 加入 B16 | 加入 B17 | 加入 B19 | 加入 B20 | 加入 B22 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 不屬於 Unicode 17.0 統一漢字 | 6,895 | 6,895 | 6,247 | 6,247 | 6,247 | 6,247 | 6,247 | 5,707 | 5,707 | 5,707 | 5,707 | 5,707 | 4,927 | 4,927 | 4,927 |
| 不在對應模式的生成範圍內 | 544 | 544 | 544 | 544 | 544 | 544 | 544 | 544 | 544 | 544 | 544 | 544 | 544 | 544 | 544 |
| 在範圍內但沒產生任何字碼 | 66 | 13 | 13 | 13 | 13 | 13 | 13 | 13 | 13 | 13 | 13 | 13 | 13 | 13 | 13 |
| 有產碼但該模式下的原字碼全未命中 | 19,707 | 16,218 | 16,129 | 16,110 | 15,837 | 14,739 | 14,296 | 14,286 | 14,269 | 14,215 | 14,142 | 13,402 | 13,402 | 13,402 | 13,249 |
| 同一模式下至少有另一個原字碼命中 | 15,822 | 16,164 | 16,116 | 16,100 | 16,190 | 16,264 | 16,037 | 15,978 | 15,979 | 15,978 | 15,882 | 15,479 | 15,479 | 15,477 | 15,504 |
| 合計 | 43,034 | 39,834 | 39,049 | 39,014 | 38,831 | 37,807 | 37,137 | 36,528 | 36,512 | 36,457 | 36,288 | 35,145 | 34,365 | 34,363 | 34,237 |

若改以「模式、漢字」去重，既有資料只有一組輸入碼的 20,091 個目標中，從 B20 到 B22 完全未命中者由 3,174 減至 3,139。有多組碼的 17,017 個目標中，完全未命中者由 4,119 減至 4,072。「只有一組」包含任意長度的字碼。這兩組計數只在比較階段取得。同字分屬不同模式時會分別計算，不能與跨模式去重的 19,191 個漢字直接相加。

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

### B11 擴充 G 至 J 的字形來源

`decoder-han-extensions` 先重現上述 101,996 字的基線，僅對擴充 G、H、I、J 尚無主碼的字，增加 [CHISE 的字形結構資料](https://github.com/chise/ids/tree/705448fa48702f98de8a23bd69349028270c9814)。只讀取碼位、字及主要 IDS 描述，忽略附註、引用外部實體的描述及自指。已有結構的字優先使用原來源。字形分解、補根、取前三根與最後一根均使用同一套既有程式。新增字凡含未知根，一律不採用。

請將該次提交中的四個檔案 `IDS-UCS-Ext-G.txt`、`IDS-UCS-Ext-H.txt`、`IDS-UCS-Ext-I.txt` 和 `IDS-UCS-Ext-J.txt` 原樣放在 `$LIUKAI_BENCH_DATA/inputs/chise-705448f/`。其餘輸入沿用上方基線。生成器核對各檔 SHA-256 後才使用。這些檔案只供該測例在本機離線讀取，不會被其他測例或發行建置自動使用。

```sh
testpilot --root build/testpilot liu_kai_decoder --case decoder-han-extensions
```

| 擴充區 | 原本無主碼 | 補出且所有部件已辨識 | 仍未採用 |
|---|---:|---:|---:|
| G | 4,938 | 4,712 | 226 |
| H | 4,192 | 3,946 | 246 |
| I | 622 | 535 | 87 |
| J | 4,298 | 4,150 | 148 |
| 合計 | 14,050 | 13,343 | 707 |

707 字當中，190 字缺少可辨識字形、436 字取碼位置有未知部件、62 字缺補根，另有 19 字雖可截長取碼但中間部件未知。保留基線的 86,253 組主碼後，合計 99,596／101,996 字可產生主碼（97.65%），仍有 2,400 字未產碼。再扣除基線有未知中間部件的 164 字，所有部件都已辨識的共有 99,432 字（97.49%）。這些比例只表示能按規則產碼，不代表字碼正確或與原產品相容。

測例各自獨立跑兩次，核對生成結果，並固定依碼位排序的全體主碼雜湊 `51a06ed53143b22385c6c8f2e6960c9f9961e4029aa43333995cd89bd281b0b3`。新增漢字只放在一份暫時的 136,348 位元組 A2 索引，重碼按 Unicode 碼位升序，無人工順位。共用 C++17 核心驗證 11,679 組字碼、13,343 個反查、93,432 次輔選和 3,817,216 次查詢，涵蓋補充平面字元。測例結束時刪除臨時索引和字碼檔，報告只保留統計及雜湊。未載入原表、待查檔或順位檔，未變更產品索引。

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

## B37 穿筆補根與部件輪廓

依[行易入門教材](https://boshiamy.com/tutorial_beginner.php?page=2)及[補根圖](https://boshiamy.com/images/root_end.jpg)處理兩類情況。`through_tail` 在限定的獨立字根上檢查當地筆跡。末筆必須真正穿過前筆才判斷正交或斜交，若只是觸碰、折返或交點的判定互相矛盾，便不採用此次判斷。已辨認的封框、日形及末點優先。

`family_sections` 依完整結構辨認北、婁、鹿、龍的局部輪廓及曲、万、吂的特定字形。局部標記只供拆根使用。筆畫數相同或只含其中一個部件，不足以套用整條規則。這些限制仍無法涵蓋全部字形。

`decoder-contract` 包含相切、轉折、缺少筆跡和部件組合的反例。`decoder-rules` 先後兩次獨立生成結果相同，原有 105 個雜湊不變，新增 `outlines_direct` 和 `outlines_order`。147 個規則例字全數通過，其中新增 23 個。這些例字只核對實作是否符合設計。下表由 `decoder-rules-audit` 在核對全部 107 個雜湊後比對舊表。

| 四模式核對 | B36 | B37 | 增加 | 失去 |
|---|---:|---:|---:|---:|
| 單一主碼吻合 | 28,005 | 28,575 | 596 | 26 |
| 首選一致 | 21,966 | 22,430 | 484 | 20 |
| 整列一致 | 19,297 | 19,713 | 436 | 20 |

`outlines-changes.json` 區分新舊碼是否有效。只命中新碼 571 筆，只命中舊碼 1 筆，兩者皆命中 25 筆。B37 直接主碼命中 28,550 筆，另有 25 筆由先前公式補缺。

四模式依輸出漢字及模式去重，共 37,108 項。只採一個主碼時，能命中其中一種既有打法的項目由 28,001 增為 28,571（76.99%）。限定只有一種舊碼的項目，命中 16,874 / 20,091（83.99%）。同字多碼的其他打法須另行驗證。

`reader-coverage.json` 按模式及漢字去重。繁中 16,879 字中，累計提案至少命中一種既有打法的字數由 14,326 變為 14,450（85.61%），還有 2,429 字未命中。單看 B37 主碼則命中 13,365 字。完整打法集合相同的只有 363 字，此處尚未要求候選順序一致。

四模式累計命中 39,724 / 71,897 筆既有配對（55.25%），缺 32,173 筆，另有 177,150 筆表外提案。聯集包含過往實驗，未寫入產品或例外表。

`reader-gaps.json` 僅輸出彙總。未命中的 32,173 筆中，2,223 筆屬於只有一種既有打法的漢字，8,866 筆屬於多碼但全部未命中的漢字，16,157 筆屬於已命中其他打法的漢字，4,927 筆屬於非統一漢字。這個分類無法判斷某碼是否為簡碼、容錯碼或應採用的例外。

## B36 辨認共用上部與點豎分組

依[行易入門篇的字根說明](https://boshiamy.com/tutorial_beginner.php?page=2)，先辨認形狀，再決定按鍵。`family_sections` 只接受吻合的當地結構和原始根序。沒有獨立 Unicode 字元的部件以內部標記區分，標記不等於輸入碼，也不會作為候選輸出。

- 「州」採教材的三組點豎，進入「洲、酬」後仍保留三組。將穿過三豎的「卅」歸入與川相同的一組，僅在確認橫豎交疊時使用。弋的無點部分按[斜鉤形](https://boshiamy.com/images/roots/X/x1_3.png)辨識，區別於豎提。點先讀，但仍是最後寫的筆畫。
- 「其、卒、為」各自辨認上部，保留八、十、灬。以「棋、基、醉、萃、偽」等合字驗證。⑤或一段相同的短根序本身都不足以推斷同一種上部。
- 學與興的手形合抱不同部件。前者留下冖，後者留下下方的一與八。學的上部若沒有獨立輸出資料，要確認內部的爻及外部結構，再核對合字原有的完整根序。這些條件不適用於單獨的手形。

`decoder-contract` 同時檢查結構相似的反例、補碼、合字截長和戈形包圍。`decoder-rules` 的 103 個舊檢查值保持一致，再固定 `families_direct` 和 `families_order`。例字檢查通過 124 / 124 個。其中本輪新增的 19 個例子，只有「州」直接使用教材示範，其餘依部件圖形及組碼規則推導。這些例字只能驗證規則有照設計執行，與舊表的一致性另用 `decoder-rules-audit` 核對。

| 四模式核對 | B35 | B36 | 增加 | 失去 |
|---|---:|---:|---:|---:|
| 單一主碼吻合 | 27,694 | 28,005 | 312 | 1 |
| 首選一致 | 21,718 | 21,966 | 265 | 17 |
| 整列一致 | 19,060 | 19,297 | 250 | 13 |

`families-changes.json` 依截長前的完整根序統計。等長換鍵 262 筆，新增命中 195 筆，沒有失去命中。根序縮短 148 筆，新增命中 117 筆，失去 1 筆。B36 直接主碼命中 27,980 筆，另有 25 筆由先前公式補缺。相較 B35 仍有主碼及候選順序退步，不能直接替換產品字表。

四模式依輸出漢字及模式去重，共 37,108 項。只採一個主碼時，能命中其中一種既有打法的項目由 27,690 增為 28,001（75.46%）。限定只有一種舊碼的項目，命中 16,572 / 20,091（82.48%）。同字多碼的其他打法須另行驗證。

`reader-coverage.json` 按模式及漢字去重。繁中 16,879 字中，累計提案至少命中一種既有打法的字數由 14,190 變為 14,326（84.87%），還有 2,553 字未命中。單看 B36 主碼則命中 13,109 字。完整打法集合相同的只有 363 字，此處尚未要求候選順序一致。

四模式累計命中 39,417 / 71,897 筆既有配對（54.82%），缺 32,480 筆，另有 177,095 筆表外提案。聯集包含過往實驗，未寫入產品或例外表。

## B35 同軸合根、交疊形與方框補碼

依[入門教材](https://boshiamy.com/tutorial_beginner.php?page=4)和[補根圖](https://boshiamy.com/images/root_end.jpg)檢查大根優先及補短。以下為對部件結構的推論，仍需驗證其他字形。

- 「交」的父形上端與亠組成六。只有當相鄰部件的方向相同、分解唯一且本身不是完整根時，才嘗試跨界合根。餘下部分可保留另一個互不重疊的大根。選擇後仍驗證根序與筆數。
- 分開辨認「曹」上方一與曲的交疊形，以及「帚」上方的彐形。亠丷正下方有冖或冂形時，借其頂橫辨認立形。單獨的亠丷沒有這條橫畫。
- 從「昔」和方框類補根推論，以日為末根而須補短時取方框。若筆跡已證實最後寫的是點，則仍以點作補根。此推論不能保證所有日尾字都相容。

TestPilot 的 `decoder-rules` 保留 B34 的 101 個檢查值，新增 `layout_direct`、`layout_order`。`lesson-checks.json` 只檢查公開教學例子和依規則推導的預期值。漢字範圍的零採用「〇」，數字只在獨立成字時免補。相同的 105 個測例，B34 通過 101 個，B35 通過 105 個，補齊「較、敵、昔、曹」。這項檢查不代表舊表涵蓋率。

| 四模式核對 | B34 | B35 | 增加 | 失去 |
|---|---:|---:|---:|---:|
| 單一主碼吻合 | 27,330 | 27,694 | 371 | 7 |
| 首選一致 | 21,407 | 21,718 | 322 | 11 |
| 整列一致 | 18,786 | 19,060 | 281 | 7 |

`layout-changes.json` 區分新舊碼是否有效。只命中新碼 364 筆，只命中舊碼 0 筆，兩者皆命中 7 筆。B35 直接主碼命中 27,669 筆，另有 25 筆由先前公式補缺。

`reader-coverage.json` 按模式及漢字去重。繁中 16,879 字中，累計提案至少命中一種既有打法的字數由 14,091 變為 14,190（84.07%），還有 2,689 字未命中。單看 B35 主碼則命中 12,963 字。完整打法集合相同的只有 363 字，此處尚未要求候選順序一致。

四模式累計命中 39,117 / 71,897 筆既有配對（54.41%），缺 32,780 筆，另有 176,998 筆表外提案。聯集包含過往實驗，未寫入產品或例外表。

### 合字中的分節驗證

同一部件放入合字時，先用原始根序比對。若整體邊界不符，再用同一套大根選擇規則對齊具名子樹。只在整段根序一致時套用分節，外層已合根也要繼續檢查內部。

遇到一個未知根序，僅接受當地結構唯一、不能再細分且有獨立分節證據的部件。補入後，缺口兩側的已知根序必須保留。兩個缺口、位置不符、筆數記號、循環、歧義及未識別的根都有拒絕測例。

`decoder-contract` 以合成筆跡辨認申形，接著組成左右與上下結構，交給 C++17 驗證四根及超過四根的取碼。`decoder-rules` 的 103 個檢查值與 B35 相同，含 40,066 筆主碼及候選順序。此修正解決合成反例，在這批公開資料沒有增加命中。

## B34 包圍、點群與具名部件

[地區主碼流程](../shared/decoder/structure.py)由 `regional_reader` 統一決定完整根序、形體鍵位和需要重判的補根。呼叫時不指定階段即使用本次流程。主碼產生器把結果交給共用 C++17 組碼函式，保留分節後的原始根序到截長時才取前三根與末根。舊階段只供固定輸入的對照測試。

依[眼順與分節](https://boshiamy.com/tutorial_beginner.php?page=4)處理下列情形。

- 戈形先讀上方，再讀點與無點戈形，最後讀內側。戊的內撇遇到橫折鉤時合併成勹形。在戈內的廾按雙豎橫連的形體處理。戠的兩種地區結構只有在完整吻合時才統一順序，已獨立成根或另行分節的音不再拆。城與威被截去的中間筆畫屬結構推論，無法單憑截長結果驗證。
- 亦、赤及业的四筆部分須同時核對具名結構和原始根序。筆數記號本身不表示任何一個根。另辨識兆的左右點對、朮及术的上點，以及北形兩側夾住單一基本根的組合。
- 可以出現在字內的部件不一定是獨立輸出字。繁中有業，生成範圍卻沒有單獨的业。針對缺少的具名部件，只採用本地字形唯一、已有明確部件拆法、所有子根皆已知的形狀。不得取代現有拆法，也不因此擴充輸出範圍。

TestPilot 的 `decoder-rules` 保留 B33 的 99 個檢查值，另固定 `boundary_direct` 與 `boundary_order`。`lesson-checks.json` 在讀取舊表之前核對公開例字，僅列未通過的教材字。新流程通過 38 / 38 個例字，不代表這些規則已涵蓋所有字形。

| 四模式核對 | B33 | B34 | 增加 | 失去 |
|---|---:|---:|---:|---:|
| 單一主碼吻合 | 26,896 | 27,330 | 438 | 4 |
| 首選一致 | 21,011 | 21,407 | 402 | 6 |
| 整列一致 | 18,437 | 18,786 | 352 | 3 |

`boundary-changes.json` 區分新舊碼是否有效。只命中新碼 435 筆，只命中舊碼 1 筆，兩者皆命中 3 筆。只命中舊碼的一筆屬於同一組根鍵重新排序。這是彙總分類，無法據此判定是哪一條規則。B34 直接主碼命中 27,305 筆，另有 25 筆由先前公式補缺。

`reader-coverage.json` 按模式及漢字去重。繁中 16,879 字中，累計提案至少命中一種既有打法的字數由 13,945 變為 14,091（83.48%），還有 2,788 字未命中。單看 B34 主碼則命中 12,816 字。完整打法集合相同的只有 363 字，此處尚未要求候選順序一致。

四模式累計命中 38,871 / 71,897 筆既有配對（54.06%），缺 33,026 筆，另有 176,981 筆表外提案。聯集包含過往實驗，未寫入產品或例外表。

## B33 上點、內點與書寫末筆

按[眼順第三項](https://boshiamy.com/tutorial_beginner.php?page=4)處理雙根部件。要求當地拆法唯一，整體由一根與一點構成，筆跡去掉末點後與該根的當地筆數、方向序列相同。點的走向須往右下方，寬高不超過其餘筆畫寬高各三分之一。比例是本次的幾何假設。

只比較落在點的水平範圍內的線段，斜筆按兩側交界位置插值，避免遠處的高豎干擾。所有相鄰線段在點下方時先讀點，至少一段高於點時後讀點。若有線段碰到點的外接矩形、沒有水平交集或缺少當地筆跡，就保留原順序。書寫末筆仍是點，與根序分開判斷。具名部件的原始根序仍須在父字對齊。

同時核對兩個會影響例字的形體。[尢形](https://boshiamy.com/images/roots/K/k3_3.png)按九的鍵位讀，保留部件身分與本來的尾形。[魚上部](https://boshiamy.com/images/roots/U/u2_9.png)按月的鍵位讀，底下四點獨立。只認完整上下結構及具名子樹，不搜尋任意相鄰的鉤與田。下列數字包含這些形體調整。

TestPilot 的 `decoder-rules` 與 `decoder-rules-audit` 在兩次生成後核對直接主碼，含「獄、魷、玉、叉」共通過 24 / 24 個例字。保留前 97 個檢查值，另固定 `marks_direct` 與 `marks_order`。

| 四模式核對 | B32 | B33 | 增加 | 失去 |
|---|---:|---:|---:|---:|
| 單一主碼吻合 | 26,328 | 26,896 | 576 | 8 |
| 首選一致 | 20,540 | 21,011 | 482 | 11 |
| 整列一致 | 17,994 | 18,437 | 452 | 9 |

`marks-changes.json` 區分新舊碼是否有效。只命中新碼 568 筆，只命中舊碼 0 筆，兩者皆命中 8 筆。B33 直接主碼命中 26,871 筆，另有 25 筆由先前公式補缺。

`reader-coverage.json` 按模式及漢字去重。繁中 16,879 字中，累計提案至少命中一種既有打法的字數由 13,831 變為 13,945（82.62%），還有 2,934 字未命中。單看 B33 主碼則命中 12,611 字。完整打法集合相同的只有 363 字，此處尚未要求候選順序一致。

四模式累計命中 38,433 / 71,897 筆既有配對（53.46%），缺 33,464 筆，另有 176,898 筆表外提案。聯集包含過往實驗，未寫入產品或例外表。

## B32 三面包圍和獨立根

依[分節取碼第二、五項](https://boshiamy.com/tutorial_beginner.php?page=4)處理沒有更細部件資料的字形。當地 IDS 只列自身、所需基本根齊備時，「己」分成反向三面框與豎彎鉤，「疋」分橫鉤與下方足形，「彑」分折形與底橫，「年」保留上方的撇橫與下方的牛形。重新分節的基本根採末段補碼，避免沿用整根的舊尾形。

「余」類的上橫改歸下方，須同時符合上下結構及完整根序。具名或直接巢狀的結構走相同判斷，完整大根優先。形狀相似的「已、巳」、左右排列、有多個當地拆法及缺少必要基本根的情況均有反例測試。這些切分使用形體代表，尚未涵蓋任意相似筆跡。

TestPilot 的 `decoder-contract` 以教材的 15 個例字和自造結構驗證 C++17 出字。`decoder-a2-contract` 核對公開輸入到根序及尾形的過程。`decoder-rules` 保留 B31 的 95 個檢查值，另外固定 `walls_direct` 及 `walls_order`。兩次生成一致後，`decoder-rules-audit` 從繁中直接主碼核對本次和先前的例字，共通過 20 / 20。這些驗證不靠舊表補碼。

| 四模式核對 | B31 | B32 | 增加 | 失去 |
|---|---:|---:|---:|---:|
| 單一主碼吻合 | 26,143 | 26,328 | 301 | 116 |
| 首選一致 | 20,334 | 20,540 | 278 | 72 |
| 整列一致 | 17,811 | 17,994 | 250 | 67 |

`walls-changes.json` 區分新舊碼是否有效。只命中新碼 185 筆，只命中舊碼 0 筆，兩者皆命中 116 筆。B32 直接主碼命中 26,303 筆，另有 25 筆由先前公式補缺。

`reader-coverage.json` 按模式及漢字去重。繁中 16,879 字中，累計提案至少命中一種既有打法的字數由 13,747 變為 13,831（81.94%），還有 3,048 字未命中。單看 B32 主碼則命中 12,296 字。完整打法集合相同的只有 363 字，此處尚未要求候選順序一致。

四模式累計命中 38,189 / 71,897 筆既有配對（53.12%），缺 33,708 筆，另有 176,789 筆表外提案。聯集包含過往實驗，未寫入產品或例外表。

## B31 方框上下的穿出筆

依[分節取碼第一項](https://boshiamy.com/tutorial_beginner.php?page=4)將穿過方框的中豎分段，先讀上段，再讀田形，最後讀下段。沿用[五筆田形辨識](../shared/decoder/segmentation.py)的筆畫分類，改用同地區的原始筆跡核對四角。左右邊可以內收，底橫可以傾斜。以中豎上、下端各自所在的橫向位置，沿框頂和底橫插值。超出該處框高八分之一才算穿出。

角點容差取框寬高較小值的四分之一，左右壁向下延伸最多容許兩倍該距離。檢查中間橫豎正交時，以短邊 512 單位換算，避免縮放後將交叉判成端點接觸。比例均為幾何假設。原本的封框補根和其他筆形沿用先前的判斷。

[分節流程](../shared/decoder/structure.py)收到具名部件時，先核對整個原始根序才套用穿出筆。缺少當地筆跡時保留原拆法。打繁出簡根據實際書寫的繁體字形分節。合成案例驗證三種筆順、四種穿出位置、斜框、縮放、漏筆、端點接觸、巢狀及重複部件與地區隔離。

`grid_direct` 和 `grid_order` 分別固定直接主碼與含補缺的候選順序，保留 B30 的 93 個凍結值。`decoder-rules-audit` 對 `grid` 以 B30 為比較基準，`grid_union_*` 計入先前規則聯集、B30 及 B31 的所有提案。這些試算不改變產品索引。

| 四模式核對 | B30 | B31 | 增加 | 失去 |
|---|---:|---:|---:|---:|
| 單一主碼吻合 | 26,014 | 26,143 | 149 | 20 |
| 首選一致 | 20,212 | 20,334 | 140 | 18 |
| 整列一致 | 17,694 | 17,811 | 133 | 16 |

全量生成的繁中主碼直接通過「申、油、乘、爽、喪」。`grid-changes.json` 顯示有 175 筆鍵序變長。其中 134 筆只新碼有效、5 筆只舊碼有效、15 筆兩碼都有效、21 筆皆未命中。以單一主碼計，直接推導命中 26,118 筆，另有 25 筆由原有公式補缺。

累計提案在 71,897 筆原有配對中命中 37,892 筆（52.70%），仍少 34,005 筆，另有 176,733 筆原表外配對。相較 B30 多命中 149 筆，多出 26 筆。若直接以 B31 取代 B30，會失去 20 筆舊碼，包含新舊兩碼都可用的 15 筆。因此不能以整體命中數提高判定相容。

## B30 對稱夾根與單一缺口

依[分節取碼第六項](https://boshiamy.com/tutorial_beginner.php?page=4)將中央部件在左右兩側之間的延伸也算入上下兩段。大形的上段有交叉，木、禾的下段仍有中豎。左右可以是相同子樹，也可以是「北」內一對方向相反的鉤形。後者須同時符合具名部件、當地結構和既有部件拆法，不能將其他字形的筆數記號當作同一個根。

[結構判斷](../shared/decoder/structure.py)成對計算分節前後的根序。沿具名部件向內檢查時保留完整大根，巢狀匿名結構沿用[原有部件合併規則](../shared/decoder/roots.py)。只有分節前的根序能完整對上當前字形，才採用分節後的結果。相鄰的同形部件不會連帶替換。

另修正唯一完整拆法仍被 `covers_roots` 拒絕的情況。合併已知根和補缺使用不同的檢查。`fills_gap` 只接受一個缺口，要求左右已知根完全相符、唯一當地結構的具名葉節點按書寫順序與候選逐根相同，且各根正筆數加總與整字相符。不跨區猜測，也不展開具名葉節點來補缺。

`decoder-contract` 以[公開範例及合成字形](../testpilot/workloads/decoder/structure_contract.py)實際呼叫 C++17 組碼。`decoder-rules-audit` 在兩次獨立生成並驗證雜湊之後才檢查繁中直接主碼中的「乘、爽、喪」。這三個範例的預期值只在測試使用，不供生成或補缺。

| 同一批四模式資料 | B24 | B29 | B30 |
|---|---:|---:|---:|
| 單一主碼符合原表 | 25,996 | 25,993 | 26,014 |
| 首選一致 | 20,193 | 20,192 | 20,212 |
| 整列一致 | 17,675 | 17,674 | 17,694 |

三個公開範例的繁中主碼均通過。四模式直接產生 39,995 筆主碼，命中 25,989 筆。另有 71 筆沿用 B24 公式，命中 25 筆，16 筆仍空白。相對 B24，有 75 筆主碼變動，其中 21 筆只新碼吻合，3 筆只舊碼吻合，13 筆兩碼都有效，38 筆兩碼皆未命中。以配對計，增加 34 筆、失去 16 筆。新舊兩碼都有效的情況也要保留兩種輸入方式。

原規則聯集外另有 40 筆，其中 30 筆命中。若把 B30 和原有提案取聯集，將命中 37,743／71,897 筆（52.50%），缺少 34,154 筆，另有 176,707 筆原表沒有的配對。`engine_union_*` 僅表示集合統計，不能用它推論排序相容。原有 A2 來源、例外及產品字碼均未變動。

## B29 先決定根序，再組成單一主碼

[主碼拆根](../shared/decoder/structure.py)以書寫字形為準。先保留完整的基本根，再檢查特殊包圍。其餘拆法只接受可沿原序逐段展開、每段筆數都相符且唯一勝出的大根。接著檢查對稱夾根、缺根的三面包圍和同組部件的眼順。決定整個根序後才轉鍵，取這組根序的末根和當地筆跡，交給 [C++17 組碼](../shared/decoder/primary.hpp)做截長或補短。

合成案例中，`⿳十一口`、`⿱⿱十一口`、`⿱十⿱一口` 表示相同的三個上下部件。原流程只在前兩種結構辨識出「土口」。現在將同軸的三個匿名部件視為同一組，左右排列也採相同處理。遇到具名部件、不同方向或包圍時保留邊界。這項規則只處理三個相鄰部件。

先凍結未補缺的 `engine_direct`，包括空值。四模式 40,082 筆書寫輸入中，39,995 筆有直接主碼。另有 71 筆沿用 B24 公開資料公式的結果，16 筆仍空白。第二個凍結值 `engine_order` 包含這 71 筆及候選順序。逐字資料只在測試暫存目錄，`engine.json` 留下三類筆數。

| 指標 | B24 | B29 含公式補缺 | 新增 | 失去 |
|---|---:|---:|---:|---:|
| 主碼吻合 | 25,996 | 25,993 | 4 | 7 |
| 首選一致 | 20,193 | 20,192 | 4 | 5 |
| 整列一致 | 17,675 | 17,674 | 4 | 5 |

直接主碼命中 25,968 筆，公式補缺命中 25 筆。B29 的所有主碼都已在原有規則聯集中。合併後的結果有退步，所以 B29 暫留為獨立拆根試算，未更動原本的候選順序或相容索引。

`engine-changes.json` 按截長、補短前的鍵序比較 18 筆主碼變化。鍵序變長 11 筆，新增命中 1 筆、失去 4 筆。鍵序變短 5 筆，新增 3 筆、失去 2 筆。另有 2 筆是相同按鍵重新排序，失去 1 筆。這份分類只描述鍵序變化，不能從共用鍵位反推是哪一個字根。下一步先核對對稱夾根的切分條件。

## B28 共用拆根與整筆交叉檢查

[地區拆根](../shared/decoder/roots.py)集中基本根、部件展開、巢狀結構合併及地區拆法。合成測試、漢字範圍生成和 B2 公開資料生成共用這份實作。B1 保留未合併的結構作為對照。拆法仍有人工指定的部件與最多三種鍵序的限制，移動程式碼本身沒有增加可解釋的字。

B27 的試算允許折筆中的一小段直線改判末筆。[整筆檢查](../shared/decoder/crossing.py)只在交叉要改變補根時使用。先去掉連續重複點，再檢查末筆及被交叉筆畫是否都沿整筆方向前進，偏離首尾連線不超過筆長的 8%。兩筆的整體方向和局部交叉類型須一致。有互相矛盾的交叉時，保留原判。8% 沿用幾何分類的實驗門檻。

兩次獨立生成和抽出共用模組後的重跑，91 個凍結值全部一致。`confirmed-changes.json` 以 B27 的變化方向分組。28 筆鉤形改判直交全部撤回，其中 26 筆恢復命中，另外 2 筆前後皆未命中。相對 B24，40,066 筆單一主碼的候選和順序完全相同，命中 25,996 筆，首選一致 20,193 列，整列一致 17,675 列。四模式規則聯集仍命中 37,713 / 71,897 筆，沒有新增覆蓋，也未加入例外。

## B27 以原始末筆判斷補根

[筆畫幾何](../shared/decoder/geometry.py)和[筆順分節](../shared/decoder/segmentation.py)已移至共用引擎。分節仍用五點等距取樣，另保留當地字形的原始末筆。當地缺少整字筆跡時才參考同地區的末根，打繁出簡用實際書寫的繁體字形。長碼、獨用數字與明確外框的處理不變。

[末筆分類](../shared/decoder/terminal.hpp)依[補根圖](https://boshiamy.com/images/root_end.jpg)區分提筆、直鉤、底部右彎、雙折與橫折。用末筆寬高中較大者的 6% 作為保留轉角的距離，末端上挑長度至多為同一尺度的三分之一才視為短鉤。這些比例是實驗假設。已辨認的封框、直交和斜交優先，避免先把鉤形當作 L 而遺失交叉關係。合成案例涵蓋等比縮放、平移、加密取樣、重複點、過多轉折、區域差異及交叉後轉鉤。

凍結兩輪候選順序和未加標記的末筆判讀，再由 `decoder-rules-audit` 比對。統計單位為「模式、輸出字」，跨模式相同字會重複。6,158 筆可取到原始末筆，其中 3,788 筆取自整字、2,370 筆取自末根。只測補根，原有根序保持不變。

| 比較 | 結果 |
|---|---:|
| 純筆形與原有補根一致 | 3,493 |
| 純筆形與原有補根衝突 | 2,374 |
| 筆形無法判斷 | 291 |
| 純筆形能給碼的 5,867 筆中，舊表接受純筆形結果 | 3,253 |
| 同一批 5,867 筆中，舊表接受 B24 主碼 | 4,139 |

`terminal_proof` 不使用整字和末根的補根標記。改以純筆形決定補根，新增 442 筆命中，失去 1,328 筆。因此保留整字、末根、筆跡的優先順序。原始末筆與逐字結果只留在測試暫存目錄，報告僅保留雜湊和彙總。

`traced` 保留完整字形與末根標記。兩者無法判讀時，採用原始折角及當地筆跡的幾何關係，沒有明確折角時仍保留舊版曲線判斷。相對 B24，28 筆改動全部來自鉤形被判成直交。26 筆失去命中、2 筆前後皆未命中、沒有新增命中。保留舊版曲線判斷仍無法解決衝突，因為交叉判定的優先順序較高。四模式單一主碼命中從 25,996 降到 25,970，首選一致從 20,193 降到 20,179，整列一致從 17,675 降到 17,663。詳見 `terminal-changes.json`。

純筆形另有 156 筆配對未出現在已凍結的規則聯集中，只有 5 筆吻合。兩種試算都不併入主碼或規則聯集，不將這些差異當作容錯碼。後續需分清直交與折筆的局部相交。

## B26 大根的資格與來源

大根比較只讓已獨立定義的基本根參加。辨認根序期間保留每個根的身分，最後才轉成鍵位。同一鍵位可能代表兩個不同的形狀。筆數不明、循環或首個相異根無法分出大小時，嚴格模式不做替換。每個合併根都必須恰好覆蓋原根的連續筆畫。合成測例中兩段原有 7、8 畫，改成 8、7 畫時，總筆數相同仍須拒絕。借用其他字形的讀法只用於轉換，拆字來源仍按原始輸入字形核對。

先獨立產生兩次相同的結果，固定來源與根序。下表統計四種模式相對 B24 的單一主碼變化。「兩者皆中」同時計入新增與失去配對。來源分類依整個新根序是否全由明列基本根組成。

| 規則 | 來源 | 改動 | 新增配對 | 失去配對 | 兩者皆中 |
|---|---|---:|---:|---:|---:|
| B25 連續覆蓋 | 含衍生根 | 777 | 9 | 625 | 9 |
| B25 連續覆蓋 | 全為明列根 | 16 | 4 | 6 | 0 |
| B26 限定基本根 | 全為明列根 | 16 | 4 | 6 | 0 |

B26 比 B25 恢復 616 筆淨命中。與 B24 相比，單一主碼命中由 25,996 降至 25,994，首選相同仍為 20,193 組，候選及順序完全相同由 17,675 降至 17,674 組。繁中漢字命中仍是 12,154／16,879，僅有一個舊碼的繁中漢字從 7,781 增至 7,782／9,911。沒有新增規則聯集以外的命中。保留 B24 作基準，未替換產品索引。

### 引擎開發期間的驗證

1. 以 `decoder-contract` 驗 C++17 組碼，`decoder-a2-contract` 驗合成字形。規則改動後用 `decoder-rules` 在無舊表的環境獨立生成，確認兩次輸出一致後固定雜湊。
2. 以 `decoder-rules-audit` 重建並核對雜湊，通過後才開啟指定的舊表。只輸出統計，不回填任何答案。此路徑只編譯引擎測例，不執行測速、平台模擬、平台建置或安裝。
3. 規則主體與必要例外定案並達成完整相容後才做加速。確認輸出不變後，最後做 Windows、Android 整合驗證。

```powershell
$env:LIUKAI_BENCH_DATA = (Resolve-Path '<研究資料夾>').Path
Remove-Item Env:LIUKAI_REFERENCE_TSV, Env:LIUKAI_A2_BASE -ErrorAction SilentlyContinue
& $tp --root build/testpilot liu_kai_decoder --case decoder-contract --case decoder-a2-contract
& $tp --root build/testpilot liu_kai_decoder --case decoder-rules
$env:LIUKAI_REFERENCE_TSV = (Resolve-Path '<本機 0.1.6 的 dictionary.tsv>').Path
& $tp --root build/testpilot liu_kai_decoder --case decoder-rules-audit
```

`source` 計入全部已凍結的規則提案，含互斥拆法，依首次產生順序比較。四模式共 214,410 筆，命中 37,713／71,897，缺 34,184，多出 176,697。共 56,620 組模式與字碼，首選相同 26,821 組，整列相同 17,328 組。這是提案集合能找回的配對，不能直接用來出字。

測例通過只代表重現本次基線。完整相容須在實際選用的輸出核對 `missing = 0`、`extra = 0`，並且 `identical = 1`，包括每一組候選的順序。對照表自動補回的配對不算公式命中。

## B25 先決定根序再組碼

每種模式對每個字只交出一個碼。沿用 B24 的書寫字形、字頻和碼位排序。B24 的特殊包圍先決定節點。其他字由 `choose_largest` 在完整根序上做選擇，再檢查對稱夾根和局部眼順。C++17 的 `primary` 最後才截長或補短，若組碼無解才沿用 B24 的結果。這些決策在讀取對照資料前完成。兩輪獨立生成核對 B24 的 84 份結果，並分別凍結兩組新主碼與順序。

- `unified` 有完整原序時，只比較總筆數相同的拆法。第一個不同根須比所有競爭者大，平手、缺筆數或沒有唯一勝者均保留原序。原序含未知根時只接受唯一完整且筆數已知的解。結構候選仍受 `maximal_reader` 的節點限制，未涵蓋所有切法。
- `proven` 在上述決策外，還要求替換的大根能以當地唯一結構遞迴展開，依序覆蓋全部原根。例如「林」能覆蓋連續的「木木」，不能換走相鄰部件的筆畫。未知、歧義、循環或不符合根序時保留原序。結構覆蓋是必要證據，尚不能證明這個部件具有獨立鍵位。
- `sibling_order` 要求同一地區只有一個結構描述、整串根可對齊、各根筆畫方向符合當地筆跡或基本單筆方向。三根並排和相鄰點只能在直接同層的節點調序。筆畫方向一致仍不保證字形相同。
- 合成測例在 `decoder-a2-contract` 中重現只靠總筆數會把右側的點移到左側部件之前。另從區域結構一路核對到 C++ 實際輸入，驗證較大根取代兩個小根後，以剩下的末根補短。測例另驗總筆數不同、前根平手、缺筆、相反筆順和區域差異。

`stroke-coverage.json` 以各模式的輸入字形計數，打繁出簡沿用繁中字形。依筆數比較時改變 2,078 組原序，要求連續覆蓋後有 811 組通過。對稱等分節再調整 11 組。眼順有 1,025 組進入判斷，10 組符合對齊條件，均保留原序。繁中字形 216 組中沒有符合者。合成案例驗證了調序邏輯，真實輸入的適用率仍不足。

| 單一主碼 | 四模式命中配對 | 首選相同 | 候選及順序相同 | 繁中漢字命中 | 繁中僅一舊碼命中 | 相對 B24 增加／失去配對 |
|---|---:|---:|---:|---:|---:|---:|
| B24 | 25,996 | 20,193 | 17,675 | 12,154 | 7,781 | — |
| 大根筆數比較 | 24,895 | 19,221 | 16,632 | 11,549 | 7,494 | 45／1,146 |
| 要求連續覆蓋 | 25,378 | 19,650 | 17,117 | 11,796 | 7,585 | 13／631 |

繁中分母為 16,879 字，三組命中率依序為 72.01%、68.42%、69.89%。兩組均獨立相對 B24 計算。連續覆蓋組新增 19 組完全一致的清單，失去 577 組。失去的 631 筆舊主碼中，9 筆新舊兩種碼都命中，另 622 筆的新碼未命中。完整統計見 `primary-coverage.json`、`rules-order.json` 和 `primary-replacements.json`。

在 Windows 比較 B24 和連續覆蓋組，兩者每輪使用同一批 28,464 次逐鍵查詢，九輪中位數為 15.01 和 15.02 ns。這只量測 A2 查詢，未量測按鍵到畫面顯示的延遲。

相對 B24 的全部建表來源，依筆數比較時多出 5 個配對，沒有一個吻合。連續覆蓋組所有配對都已包含在 B24 的來源中。這兩種主碼判斷都使完整清單和順序的命中率下降。相容建表保留 B24，未增加例外。

## B24 主碼選擇與既有輸入相容性

單一主碼和所有提案各自驗證。每個模式的每個字只許一個主碼，沒有證據就留空。主碼按公開字頻與碼位排序。兩次獨立生成後，`decoder-rules` 驗證先前 81 份雜湊及新增三份雜湊。`decoder-rules-compare` 和 `decoder-a2-compat` 都在凍結清單後才讀對照資料。

1. `sealed` 沿用 B23 特殊分節。只有首根為「囗」且當地所有結構都以 `⿴囗` 開始，才強制以外框封底。只有外觀相似時，整字與末部件的合法補根優先於筆跡。
2. `canonical` 僅在主碼留空時採 B8 已選定的當地拆法。測例要求保留每筆已有答案，並逐筆核對補入來源。
3. `priority_source` 將這一個主碼排在同字其他提案之前，再追加 B22 已產生的不同配對。不混入 B23 其他分支。多出 64 個不同配對，其中 53 個吻合。此處的先後只影響建表來源，產品順位仍由相容資料還原。

| 單一主碼 | 產生配對 | 命中配對 | 首選相同 | 候選及順序相同 | 繁中漢字命中 | 繁中僅一舊碼命中 |
|---|---:|---:|---:|---:|---:|---:|
| B23 特殊包圍 | 39,995 | 25,972 | 20,179 | 17,662 | 12,137 | 7,770 |
| 限定外框證據 | 39,995 | 25,971 | 20,179 | 17,662 | 12,137 | 7,770 |
| 再以當地拆法補空 | 40,066 | 25,996 | 20,193 | 17,675 | 12,154 | 7,781 |

限定外框單獨失去 1 筆命中，沒有新增。補空 71 筆再新增 25 筆命中，完整候選與順序新增 13 組，沒有新增損失。相對 B4，仍有 79 筆舊主碼被替換或留空。`primary-replacements.json` 將這些結果分成新舊都吻合 44 筆、新碼未吻合 28 筆、留空 7 筆。舊標記 `z` 組依序為 44、5、7，外框組 23 筆均未吻合。79 筆原碼全都仍在相容建表來源中。這項檢查未授予正式例外。

繁中 16,879 字以單一主碼命中 12,154 字（72.01%），只有備選命中 1,537 字，全部未命中 3,188 字。僅有一個既有碼時為 7,781／9,911（78.51%）。`canonical_han-fidelity.json` 顯示未篩選提案只有 363 字的字碼集合完全一致。四種模式的全部配對為 37,713／71,897（52.45%），不能代替上述逐字統計。`priority_source-gaps.json` 記錄單碼和多碼目標各有 3,128 和 4,064 組未命中。`priority_source-audit.json` 按位置統計餘下 34,184 筆待查配對。仍只有截長一項完成。

Windows 的 B4 和 B24 單一主碼索引分別占 373,116 和 376,910 位元組。對同輸出的 28,238 次逐鍵查詢跑九輪，中位數為 15.24 和 15.30 ns，未證實加速。最終 A2 另以待查索引和順位檔還原至 587,912 位元組，與基準逐位元組相同。尚未脫離相容資料。

## B23 單一主碼的補根與特殊分節

這次從 B4 首欄的字形出發，每種模式對每個字只能交出一個碼，無法判斷就留空。三組都先按公開字頻降序，再按碼位升序排列。每個來源獨立生成兩次，`decoder-rules` 記錄三份候選與順序的 SHA-256。確認先前各組輸出不變後，`decoder-rules-compare` 才讀取對照資料。三組不合併，不按舊碼選擇較有利的解。

- `initial` 直接使用 B4 第一欄，另與原本的主拆碼集合核對。只重新排列同碼候選，讓三組的排序條件相同。
- `completed` 保留原根序，透過 [C++17 主碼函式](../shared/decoder/primary.hpp) 判斷書寫字形是否為獨用數字。數字作為部件時沒有豁免。一般字一至兩根時補一次，三根以上沿用原截長規則。先判斷外框封底，再採整字標記、末部件標記及當地筆跡，僅接受[教材所列十一類](https://boshiamy.com/images/root_end.jpg)。歷史標記 `z` 不當作補根，字根位置的 `z` 仍合法。整字與末部件均無合法標記時，若末筆先降至低點、再右轉上鉤，試以 L 判斷。鉤形的比例與筆跡取樣仍須驗證。
- `angled` 在相同補根規則下，用 [special_enclosure](../shared/decoder/structure.py) 處理有明確結構證據的特殊三面包圍。上部先取，有點的戈再取點，接著取包圍根與下角。無點形不加點。允許具名別稱與巢狀外部結構，完整大根優先。若地區字形只標示左右結構、出現循環、含未知筆畫或各拆法意見不一致，維持原拆法。

`decoder-contract` 驗證每類補根、獨用數字和數字部件。合成的有點／無點、異地區、模糊與循環案例由 `decoder-a2-contract` 執行。漢字結果見 `primary-coverage.json`，配對與候選順序見 `rules-order.json`，逐鍵測速見 `primary/speed.csv`。

| 階段 | 產生配對 | 命中配對 | 增加／失去命中 | 首選相同 | 候選及順序相同 | 繁中漢字命中 | 繁中僅一舊碼命中 |
|---|---:|---:|---:|---:|---:|---:|---:|
| B4 主拆 | 39,655 | 25,750 | — | 20,049 | 17,557 | 12,033 | 7,721 |
| 套用補根規則 | 39,995 | 25,949 | 278／79 | 20,155 | 17,635 | 12,124 | 7,761 |
| 再套用特殊包圍 | 39,995 | 25,972 | 23／0 | 20,179 | 17,662 | 12,137 | 7,770 |

每列的增減與前一列相比。繁中每字一次的命中率從 12,033／16,879（71.29%）提高到 12,137／16,879（71.91%）。若只看舊表僅有一種打法的字，從 7,721／9,911（77.90%）提高到 7,770／9,911（78.40%）。四種模式合計，補根這一步有 142 組候選清單變為完全一致，64 組失去一致。特殊包圍又增加 27 組，無新增損失。這是單一主碼研究，原先的簡碼、容錯碼和排列仍需另行處理。

補根的差異依生成時的證據分組，見 `completion-deltas.json`。框形判斷改動 34 筆，新增命中 1 筆、失去 23 筆。其餘兩組中，整字或尾根標記含 `z` 的 80 筆新增 62 筆、失去 56 筆，當中 8 筆無法給碼。其他補法改動 345 筆，新增 215 筆、沒有損失。同一字的新舊碼都存在時，可以同時新增和失去命中。這些差異不能當成核准容錯碼的依據。筆跡像封框時直接蓋過合法標記，效果不佳。

Windows 對首末兩組用相同的 28,251 次逐鍵查詢，各跑九輪。A2 索引從 373,116 增至 376,290 位元組，每次查詢的中位數從 15.07 到 15.21 ns，未證實加速。測的是同輸出查詢成本，不能推算完整輸入延遲。B23 沒有取代原本的 A2 來源，產品索引逐位元組一致。

## B22 四鍵拆法與截長位置

原本每個節點最多保留三種不同的完整根序，組成整字後才由 C++17 取前三根與末根。三個根序若只在不取用的位置有差別，就可能擠掉另一種有效讀法。例如合成的左部有四種鍵序 `abcd`、`abce`、`abcf`、`gbcd`，右部為 `h`。前三種都只能輸出 `abch`，第四種才能得到 `gbch`。如果左邊已有三根，右部的讀法只需分辨末根。

`shared/decoder/visible.py` 依剩餘要取的前綴長度、是否需要提供末根，分開處理子部件。每次接合後，依占用位置數分組，組內只留前三種不同的可見讀法。中間被省略的未知部件可占位，前三根和末根不得有未知鍵。沿用原本的拆分代價、十層上限與短根序優先原則，排除循環。保留未截短的鍵序交給共用 C++17 `compose`，不改補碼規則。

- 比較範圍限於各模式公開樣本的第一種輸入字形，且 B2 優先拆法至少有四根，排除數字。三組均使用相同的公開字頻與碼位排序，每個模式下同一個字最多三組四鍵碼。這是獨立的四鍵實驗，沒有混入簡碼、符號和其他拆字來源。
- `raw_four` 使用原本逐節點截取的三條路徑，`visible` 使用依位置去重的三條路徑。兩者都在 B2 最後的代價篩選之前取樣。`kept_four` 則保留 `raw_four` 的全部候選與順序，只對原先未用的碼補入單一候選，依碼序填滿各字剩餘的名額。
- `decoder-a2-contract` 檢查字首及字尾被重複讀法擠占、被省略的未知根、循環與名額上限。`decoder-rules` 用相同的公開資料重建兩次並固定三份清單的雜湊。`decoder-rules-compare` 再比對對照資料。見 `visible-coverage.json`、`rules-order.json`、`visible/speed.csv` 與 `kept_four/speed.csv`。

| 四鍵研究清單 | 配對 | 吻合 | 首選吻合 | 候選及順序吻合 | 額外字碼 |
|---|---:|---:|---:|---:|---:|
| 原三條路徑 | 48,166 | 13,848 | 11,796 | 10,933 | 27,047 |
| 依位置去重 | 51,433 | 13,943 | 11,838 | 10,933 | 29,059 |
| 保留原清單 | 50,195 | 13,920 | 11,861 | 10,997 | 28,971 |

在 21,900 個模式與漢字組合中，直接改用新拆法會新增 3,301 筆配對、移除 34 筆。被移除的配對沒有一筆符合舊碼，但因多出候選，原本完整吻合的清單有 69 組失去吻合，另有 69 組新吻合。保留原清單的組別只加 2,029 筆，其中 72 筆吻合，完整清單多吻合 64 組且沒有損失。

單獨的四鍵對照與累積的 A2 比對有不同的基線。把保留組與 B20 全部提案聯集去重後，多出 2,538 筆，126 筆吻合，四鍵漢字配對從 16,511 增加到 16,637／29,993。這 126 筆分為兩組。

| 相對 B20 依序新增 | 提案 | 命中 | 原本全未命中的模式與漢字組合 | 跨模式新找回的漢字 |
|---|---:|---:|---:|---:|
| 原三條路徑在代價篩選與分配前已能生成 | 1,960 | 118 | 78 | 50 |
| 依位置去重且仍有名額 | 578 | 8 | 4 | 3 |

只把保留組納入建表來源。完整 A2 仍需由待查資料和原有順位重建。其餘 2,412 筆提案不進成品，不把未命中的字碼自動列為例外。B21 的部首讀法仍只用於獨立對照，兩次實驗找回的漢字可能重疊，不直接相加。

Windows 每輪打亂相同輸出的逐鍵查詢，以下是各自與原三條路徑對照的九輪中位數，僅代表四鍵子集。

| 研究清單 | 每輪查詢 | 原 ns | 新 ns | 原位元組 | 新位元組 |
|---|---:|---:|---:|---:|---:|
| 依位置去重 | 17,168 | 16.70 | 16.89 | 433,294 | 461,858 |
| 保留原清單 | 17,676 | 16.75 | 16.83 | 433,294 | 451,200 |

## B21 部首的形、音、義

先問舊碼全部失配的漢字能否靠一條共用規則找回。沿用[形音義的取鍵原則](https://boshiamy.com/tutorial_beginner.php?page=2)，以 Unicode 康熙部首區的 214 個符號做獨立實驗。以 NFKC 找到對應的漢字，排除數字。只處理整字內部有名稱的部件，檢查當地或未標地區的 IDS 邊界與原始根序是否完全相符。若只確認到外層，就不更動內層。每次換一種部件，同一部件在可辨識的位置一起換，由共用 C++17 函式對整字截長補短。

- **形**　把原先當成一根的部首，依既有獨立字形推導，展開為至少兩個已知根。不接受遞迴引用自身的拆法。
- **音**　用 Unihan `kMandarin`。忽略聲調，沿用 yu、you 音群的 U 鍵。只有各讀音推得相同鍵位才測試。
- **義**　只用 Unicode 部首名稱的英文單字首字母。英文名稱是實驗假設，無法證明輸入法原有的聯想。音、義兩組均排除已明定音或義的部件。

`decoder-rules` 在接觸對照資料前生成兩次，固定三組新提案及合併後的候選順序。`decoder-rules-compare` 核對雜湊後，按形、音、義的順序從 B20 完整提案聯集去重。分母包含所有既有統一漢字。每個「模式、漢字」首次有任何既有字碼吻合才算找回一次，跨模式也第一次有舊碼吻合的另計。另將新增提案接到 B20 的研究清單末端，實測順序、輔選與速度。見 `radical-recovery.json`、`rules-order.json` 及 `radicals/speed.csv`。

| 依序加入 | 新配對 | 舊碼吻合 | 找回的模式與漢字組合 | 跨模式新找回的漢字 |
|---|---:|---:|---:|---:|
| 形 | 336 | 1 | 1 | 1 |
| 音 | 33,381 | 152 | 66 | 50 |
| 義 | 29,958 | 18 | 9 | 5 |
| 合計 | 63,675 | 171 | 76 | 56 |

若把新提案全算入可能的拆法，匹配配對為 37,705／71,897（52.44%），跨模式至少有一碼相符的漢字為 15,685／19,191（81.73%）。完全未命中的模式與漢字組合從 7,293 降至 7,217。以每組最長舊碼計，兩鍵有 66 組，三鍵有 2,397 組，四鍵有 4,754 組。碼長只供分組，不判定是否為簡碼。

新提案中有 63,504 筆在對照資料中不存在。直接加入會多出 32,484 組字碼，首選吻合由 24,104 增加到 24,175 組。候選及順序完整吻合雖新增 56 組，卻失去 4,986 組，從 19,372 降到 14,442 組。Windows 失去 170 筆輔選，Android 失去 166 筆。未將這些推導納入 A2 相容來源或核准例外，B20 的缺口維持 34,363 筆。

完整研究清單的繁中部分有 74,152 筆，超過 A2 每模式 65,535 筆的容量，無法直接測速。四模式的筆數見 `radical-sections.json`。保留全量順序報告，另建 `radical_paths` 測速。這份索引只在原有非終端前綴補入單一候選，排除會遮蔽輔選鍵的字碼。新增 1,195 組，命中 12 筆，另有 870 組字碼在對照資料中不存在。研究基線原有清單、下一鍵及兩端輔選不變。研究索引從 1,087,528 增加到 1,099,554 位元組。Windows 每輪 112,816 次同輸出的逐鍵查詢，九輪中位數分別為 16.02 和 16.02 ns。這組數字只適用於受限清單，不能推論全量清單的效能。

## B20 結構與大根優先

依[取碼規則說明](https://boshiamy.com/tutorial_beginner.php?page=4)，在第一個拆法不同的位置優先考慮筆畫數較多的根。此實驗將這項原則用在公開 IDS 的具名部件及未具名子樹。保留前面各版的控制組和既有凍結結果。

- 完整具名根先保留。結構比較時才展開只有一個有效拆法的名稱。同一方向的左右或上下二分可對齊三分。遇到三分，整棵樹未命中才試相鄰兩段，不跨方向或調換位置。兩個根對應同一結構時，不直接指定其中一個。
- 優先採用該區字形的筆順筆數，否則只接受 Unihan 的單值 `kTotalStrokes`。比較各根的筆畫序列。缺筆數者列為備選。同一節點最多保留三種不同的鍵序，避免子部件任意排列。
- 另用已確認的外層部件邊界，分開試單一最大根拆法以及當地筆順的重新分節。取代完整部件後，仍由共用 C++17 組合函式對整字截長補短。循環、未知筆畫標記和形狀歧義以合成資料測試。

| 來源 | 新配對 | 命中 | 未命中 |
|---|---:|---:|---:|
| 整字依結構取大根 | 468 | 0 | 468 |
| 改採當地末筆 | 45 | 0 | 45 |
| 內部部件取大根 | 16 | 2 | 14 |
| 內部部件依當地筆順分節 | 46 | 0 | 46 |
| 合計 | 575 | 2 | 573 |

相對 B19，只有內部部件取大根多解釋兩筆既有配對，繁中和打繁出簡各一筆。沒有多覆蓋任何漢字。見 `largest-steps.json` 及 `largest-audit.json`。這套規則僅留作研究，未採用額外字碼，沒有將未解釋的配對列為核准例外。

另以保留既有候選與輔選的方式試排，首選吻合仍為 24,104 組，候選和順序完全吻合仍為 19,372 組。額外字碼從 50,563 增加至 50,568。兩版研究索引分別為 1,087,468 和 1,087,528 位元組。每輪 112,807 次同輸出的逐鍵查詢，Windows 九輪中位數分別為 15.84 與 15.80 ns，差距不足以主張加速。見 `largest/speed.csv` 及 `rules-order.json`。

## B19 假名、符號與單位

依 [README 的假名輸入方式](../README.md) 和[符號教學](https://tdtb.org/nvda-blog/99)提出四組讀法。每組都依模式、字碼、字元去重，先扣掉 B17 已有配對才計算新增命中。鍵位推導沒有讀取字表或候選順位。

- **假名**　使用 [Unicode 平假名](https://unicode.org/charts/PDF/U3040.pdf)及[片假名](https://unicode.org/charts/PDF/U30A0.pdf)字名，包含歷史假名、同音拼法、促音與小假名。羅馬字加逗號或句點共至多四鍵。將大小母音共碼類推至其他小假名，並試用 x 或 l 前導。只處理單一字元。
- **數字和單位**　以 Unicode 相容正規化拆出羅馬數字及英數單位。上下標數字沿用數字根，黑圈及雙圈用外框與數值組合。
- **希臘字母和注音符號**　以 Unicode 名稱截長或拉丁轉寫配合逗號前導，大小寫共碼。這是直接輸出符號的假設，沒有改動注音反查漢字的操作。
- **線條與箭頭**　從 Unicode 名稱判斷水平、垂直、斜線、單雙線及箭頭方向。排除圓弧、虛線和複合箭頭。方向和筆畫的組合順序仍是待驗假設。

| 來源 | 新配對 | 命中 | 未命中 |
|---|---:|---:|---:|
| 假名 | 360 | 120 | 240 |
| 數字及單位 | 772 | 434 | 338 |
| 希臘字母與注音符號 | 552 | 199 | 353 |
| 線條與箭頭 | 480 | 27 | 453 |
| 合計 | 2,164 | 780 | 1,384 |

這批推導涵蓋 780 筆舊配對。非漢字缺口從 5,707 減為 4,927，漢字覆蓋率不變。見 `glyphs-steps.json` 及 `glyphs-audit.json`。兩份研究清單分開計算，均在比對前固定內容與順序。

1. `glyphs` 只允許在不影響按鍵與輔選的既有前綴新增單一候選。沒有可填的空碼，清單和 B17 完全相同。
2. `menus` 依上述四組的順序，把所有新配對附加在原候選後。同組依公開字頻和碼位排序。完整清單由 19,372 組吻合提高至 19,723 組，其中新增吻合 367 組，失去吻合 16 組。首選吻合增加 354 組至 24,458 組。額外字碼增加 383 組。相對 B17，Windows 輔選多 708 筆，Android 多 620 筆，兩邊均未失去既有輔選。另有 118 個既有前綴的可接續按鍵改變，增加 355 個前綴，因此不將此清單直接套用到產品。

`menus` 最長的清單有 65 個候選。先前的測速工具用 64 減去位置當測試權重，第 65 筆會得到負數。修正後測試權重最低為零，保留所有列並以原有順位欄位區分。正式權重不變。`decoder-contract` 使用 66 筆合成候選驗證權重、順序和完整性。

兩份研究索引分別為 1,087,468 和 1,109,244 位元組。以 B17 研究清單和 `menus` 比較，每輪取同輸出的 112,783 次逐鍵查詢，Windows 九輪中位數為 15.83 和 15.81 ns，沒有明確加速。見 `menus/speed.csv`、`menu-reachability.json` 及 `rules-order.json`。

## B18 拆法交叉核對

此實驗只從 B17 的研究清單保留部分候選。先保留清單內既有的 B8 主讀法、B3 已分配的簡碼、輸入範圍外的符號和假名等。其餘配對至少要由下列兩組推導出相同的模式、字碼及候選才保留。

- 基本字根
- IDS 子樹的三種判讀
- 筆畫分節
- 本區筆順的末筆、重分節和視覺次序等變體

這些方法共用部分公開資料。同組算出相同配對多次只算一次。保留者沿用原相對順序，不能增加任何候選。兩次獨立建置比對清單與順序，鎖定 `evidence_order` 後才讀舊表。

| 檢查項目 | B17 研究清單 | B18 交叉核對 |
|---|---:|---:|
| 候選配對 | 107,252 | 44,042 |
| 符合舊表的配對 | 30,902 | 27,191 |
| 配對精確率 | 28.81% | 61.74% |
| 舊表沒有的配對 | 76,350 | 16,851 |
| 首選吻合 | 24,104 | 21,522 |
| 完整候選與順序吻合 | 19,372 | 18,600 |
| 舊表沒有的字碼 | 50,563 | 10,531 |
| 缺少的 Windows 輔選 | 11,990 | 12,217 |
| 缺少的 Android 輔選 | 11,364 | 11,587 |

精確率的分母是各自提出的配對數。篩除 59,499 筆舊表沒有的配對，也誤刪 3,711 筆正確配對。完整清單新增吻合 1,593 組，原本吻合的卻有 2,365 組失去吻合。輔選以舊表的預設選字操作為比較基準，假設所有候選可見。詳見 `rules-order.json` 和 `evidence-reachability.json`。不採用這個門檻決定出字，亦不將被排除者自動標成例外。A2 仍使用完整的公式來源。

兩份研究索引分別為 1,087,468 和 415,000 位元組。使用同一版搜尋核心，每輪 80,032 次輸出相同的逐鍵查詢，九輪中位數為 11.09 和 10.41 ns，見 `evidence/speed.csv`。此測速只涵蓋共同輸出，不能抵消被刪除的正確配對。

同時修正穿插形在 `⿺` 外層遇到辶、廴、辵時的取根次序。先讀內部，再讀走之旁。合成案例涵蓋正序、錯序和其他部件。此修正未改變目前公開輸入的既有凍結值。

## B17 部件邊界與字形轉換

每一層都先核對直接子部件的完整根序。若某個子部件的內部分解不合，保留父層已確認的邊界，在該處停止細拆。這樣仍能替換已確認的兄弟部件，或把這個子部件當作整體。原子根保持原樣。每次只改一種具名部件，再對整字截長補短。

字形轉換只取自繁中、簡中及日文的直接推導。輸入字形必須等於該來源字，且位於公開資料範圍內。先試不同模式下相同的書寫字形，再依 Unicode 明列的方向轉換。繁中可轉簡中及打繁出簡，簡中可轉繁中。不倒推另一方向，也不把轉換結果再次轉換。

| 依序去重的規則 | 新配對 | 命中 | 新配對命中率 |
|---|---:|---:|---:|
| 保留父層邊界，套用雙向唯一的繁簡部件 | 715 | 123 | 17.20% |
| 保留父層邊界，三根以上的部件取首尾 | 511 | 8 | 1.57% |
| 二根以上的部件只取首根 | 21,112 | 378 | 1.79% |
| 繁簡部件替換後取首尾 | 1,153 | 62 | 5.38% |
| 同一書寫字形的跨模式取碼 | 12,521 | 346 | 2.76% |
| 依指定方向轉換輸出 | 10,685 | 226 | 2.12% |
| 合計 | 46,697 | 1,143 | 2.45% |

其中 45,554 筆在對照表沒有這個配對。例如單取首根雖新增 378 筆命中，也多出 20,734 筆未採用的推導。這批實驗只能衡量規則能涵蓋多少舊碼，不能直接據此指派簡碼。每個來源的模式統計見 `propagation-steps.json`。

候選實驗維持 B16 清單與順位，只在既有前綴填單一候選。增加 1,683 組碼，命中 68 筆，完整清單與順序吻合增加 52 組至 19,372 組，首選吻合增加 56 組至 24,104 組。Windows、Android 的輔選集合和可接續鍵均無增減。額外字碼由 49,343 增至 50,563，不能直接取代產品。

研究索引從 1,070,532 增至 1,087,468 位元組。Windows 交錯九輪，每輪 109,960 次相同輸出的逐鍵查詢，中位數 22.60 → 22.58 ns，未見明確加速。詳見 `propagation/speed.csv`、`propagation-audit.json`、`rules-order.json` 和 `reachability.json`。

## B16 共用部件變體

B2 在每一層最多留三種分解，先做整字篩選有機會漏掉內部變體。本實驗先按 IDS 核對整串原始字根，再一次只改一個具名部件。重複出現的同一部件一起改。上下層各自產生候選，禁止交叉組合。保留原子根及走之旁的書寫順序，遇到循環、未知部件、根序不符或無法解析的結構就放棄。整個字組合完成後才以 C++17 截長補短，不傳入部件自己的補碼。

| 依序去重的規則 | 部件種類 | 可套用列次 | 新配對 | 命中 |
|---|---:|---:|---:|---:|
| 同區 B2 第一個不同的已知根序 | 131 | 1,832 | 1 | 0 |
| 同字形在其他地區的唯一不同根序 | 175 | 2,371 | 21 | 0 |
| 雙向唯一的繁簡對應部件 | 170 | 1,207 | 306 | 94 |
| 三根以上的部件縮為首尾兩根 | 682 | 6,638 | 278 | 75 |
| 去重後合計 | | | 606 | 169 |

`component-usage.json` 按公開輸入的模式列及部件計數。例如「羽」的本區變體可嘗試 175 次，並未帶來新命中。不同地區如有多個來源給出相同拆法，只算一種。先排除原拆法，有兩個相異替代方案時不猜。表中命中數在凍結後才計算。這批同區與跨區變體都沒有多對上舊碼，無法據此認定 B2 的三解限制是主要原因。繁簡對應和內部件縮碼共多命中 169 筆，其中繁中 48、打繁出簡 75、簡中 12、日文 34。四模式去重後多 19 個漢字至少命中一碼。

候選實驗只在原有前綴填入單一候選，保留舊清單，拒絕會占用輔選的直接碼。多填了 27 組，17 筆命中。完整清單與順序吻合由 19,305 增為 19,320，首選吻合由 24,031 增為 24,048。Windows、Android 的輔選集合和可接續按鍵相對 B14 均無增減。仍有 49,343 組額外字碼，未將此實驗清單交給產品。

研究索引從 1,070,260 增至 1,070,532 位元組。Windows 交錯九輪，每輪 109,906 次相同輸出的逐鍵查詢，中位數 22.91 → 22.85 ns，差距不足以判定加速。詳見 `components/speed.csv`、`components-steps.json`、`components-audit.json`、`rules-order.json` 及 `reachability.json`。

兩份公開資料生成各用獨立目錄和程序，改為同時執行。輸入和編譯器唯讀。收集結果後仍依原順序比對完整輸出和舊雜湊，再讀取對照表。這次 Windows 的 `decoder-rules` 為 80.0 秒，B15 為 98.1 秒。兩輪規則不同，僅記錄測例實際時間。

## B15 兩橫與貫穿筆畫

依[公開教學的「搖頭擺尾」](https://boshiamy.com/tutorial_beginner.php?page=2)檢查 G、Q 兩族中的三筆形。先以相對長度、交角與交點位置篩選兩橫及一豎或斜撇。筆畫從上橫附近開始、穿出下橫時試 G，明確貫穿兩橫時試 Q。鉤、點、短筆、只穿上橫、接近交界或幾何不確定均不採用。容差為本實驗的假設，未涵蓋多筆或彎鉤變形。

先檢查完整字形和 IDS 具名部件。三個地區的筆跡各辨認出一個既知根，沒有與既有鍵位衝突，也沒有新增部件。再檢查未有完整幾何分節的複合字。保留既有大根和已匹配的筆跡樣本，僅在原本無法匹配的三筆區段嘗試補根，分界不可切開相交筆畫。整字仍交由相同的 C++17 取碼函式處理。

`decoder-a2-contract` 使用合成中線覆蓋斜撇、平移縮放、上端相接、隔得過遠、只穿一橫、交疊、優先保留既有樣本與巢狀部件。`decoder-rules` 兩次獨立生成後固定 `bars_order`，核對不與 B14 聯集重複。`decoder-rules-compare` 才可讀取舊表。凍結後共得到 3 筆新增提案，沒有一筆命中。分節中的三筆形不一定就是獨立字根。此法保留為測例，未加入 A2 收錄或排序。B14 的來源與排序雜湊均未改變，故沿用 B14 覆蓋率與候選順序。測例未另建含這 3 筆的查詢索引，沒有獨立的 B15 速度結果。

## B14 繁中及日文字形的筆順

在 B13 上比較兩種處理方式。以輸入時的整字字形選用 AnimCJK 中線，連同該區的根模板重新計算分節、補筆與眼順。未提供整字時沿用原來的讀法。繁中和打繁出簡共用 T，日文用 J，簡中不變。單獨數字保留原規則。全形空白允許同時缺筆畫和中線，其他空中線或同字中線衝突會停止測試。

| 地區 | 檔案非空字形 | 可使用的模式輸入列 | 原無筆跡 | 與原中線不同 |
|---|---:|---:|---:|---:|
| T | 2,184 | 3,795 | 33 | 3,762 |
| J | 7,367 | 6,350 | 1,329 | 5,021 |

首欄數值按唯一字形計算，後三欄按模式輸入列計算。中線不同也可能只是座標或取樣不同。分節快取只保存形狀的計算，每次依地區判斷該字是否已是完整根。合成案例覆蓋先查完整根再查可拆字，以及反向查詢。修正前後此批公開輸入產生的雜湊一致。

**替換主拆法**　以分節主碼 `sectioned` 為基準，直接採用地區分節結果，無法取碼時也保留缺失。共改變 403 個模式與字的組合。新命中 98 筆，失去 178 筆，淨減 80 筆。完整候選及順序由 17,068 降至 17,000 組。日文、繁中、打繁出簡都退步，故不採整批替換。Windows 在兩組相同輸出上交錯九輪，每輪 27,680 次逐鍵查詢，中位數 24.15 → 24.19 ns。詳見 `substitution.json`、`substitution/speed.csv`。

**補充原有拆法**　另在 B13 的聯集上按下列順序去重。列入候選實驗前即已固定來源雜湊，與上述單一主碼替換的命中數不可相加。

| 處理方式 | 新提案 | 新命中 |
|---|---:|---:|
| 同根序列改取當地末筆 | 139 | 22 |
| 按筆跡重新分節 | 676 | 33 |
| 重選分節主碼 | 47 | 0 |
| 眼順重排 | 0 | 0 |
| 其他部件拆法、交形 | 5 | 0 |
| 合計 | 867 | 55 |

其中日文 42 筆、繁中 7 筆、打繁出簡 6 筆。四模式去重後多 24 個漢字至少命中一碼。若只填既有前綴下的空碼，新增 39 組碼、40 筆候選，5 筆命中。首選符合 24,031 組（增加 3），整列與順序符合 19,305 組（增加 2）。舊前綴與可接續鍵不變，但兩平台各多 1 個輔選，原表以外的碼也多了 29 組。不能直接用這批實驗候選取代產品。

研究索引從 1,069,858 增至 1,070,260 位元組。Windows 在兩組相同輸出上交錯九輪，每輪 109,887 次逐鍵查詢，中位數均為 22.73 ns，未觀察到加速。詳見 `localized/speed.csv`、`localized-steps.json`、`localized-audit.json`、`reachability.json` 及 `rules-order.json`。

## B13 依整字與部件結構取根補碼

在 B12 固定輸出後，以下各組依序提出額外的拆法，仍由同一個 C++17 函式截長補短。獨立生成兩次，固定六組提案、聯集及受限排序的雜湊後才比對。舊組的輸出均需保持原有雜湊，供比較及重跑。各項實驗使用公開字形與合成筆畫，沒有從既有輸入碼推斷鍵位。

- **各自末根**。B7 先借用預設拆法最後一根的補筆，其他拆法即使更換尾根也會沿用。合成案例先重現此問題。B13 從整字原有的末筆資料開始。若整字末筆未知，對每種短拆法分別取得自己的末根補筆。
- **同鍵異尾**。一至兩根的拆法即使字母相同，補筆仍可能不同。檢查本區與無地區標記的 IDS，保留第一組出現此歧義的讀法，最多三種相異的已知尾筆。整字已知末筆優先，補碼後去重。
- **三根眼順**。三根並排且彼此分離時，原本只分最高一列與其餘。對低處兩根也依高度判斷。沿用整組高度一成的齊平容差，同層由左而右。外框內部扣除起筆與封底。
- **橫撇交形**。依[行易入門規則](https://boshiamy.com/tutorial_beginner.php?page=4)與[交形判讀說明](https://deltazone.pixnet.net/blog/posts/13360499892)，以其他筆畫是否阻擋為判據，分別檢查部件鍵與末筆補根。角度、直度和遮擋範圍為幾何近似。無法確認相交時維持原判斷。
- **尾根中線**。對沒有整字中線的短拆法，若末根具有獨立筆跡，試用末根的幾何補筆。保留已知全框的封底。
- **沿用部件分節**。將經過分節、尚未截長補短的子部件置回 IDS，先核對原本部件序列一致，再對整字取碼。完整原子根不拆，循環與未知部件不採用。

| 來源 | 新提案 | 新命中 |
|---|---:|---:|
| 各自末根 | 168 | 15 |
| 同鍵異尾 | 0 | 0 |
| 三根眼順 | 11 | 0 |
| 橫撇交形 | 2 | 0 |
| 尾根中線 | 72 | 0 |
| 沿用部件分節 | 114 | 1 |
| 合計 | 367 | 16 |

合成測例可重現同鍵異尾，但在本次公開輸入上未產生新配對。其餘未命中的假設只作為測試對照。四種模式去重後，至少有一個既有碼吻合的漢字多了 4 字。仍有 36,512 筆舊配對待查。依字串關係統計，8,333 筆只差中間一鍵、5,633 筆只差末鍵。位置相同不代表成因相同。

沿用 B12 候選及限制前綴的實驗，僅有 7 組碼能增加候選，沒有任何一組新候選命中。首選吻合仍為 24,028，整列候選與順序吻合仍為 19,303。輔選、可接續按鍵均未變。額外字碼從 49,303 增至 49,305。此實驗不進產品。Windows 交錯九輪、每輪 109,870 次同輸出逐鍵查詢，中位數 22.45 → 22.46 ns。研究索引從 1,069,788 增至 1,069,858 位元組。詳見 `contextual/speed.csv`、`contextual-steps.json`、`contextual-audit.json` 及 `rules-order.json`。

## B12 簡速部件、兩鍵簡碼和符號

這輪只改離線生成與核對。先用 `decoder-rules` 隔離生成兩次，固定三種提案、累計聯集及受限候選的五個 SHA-256。兩次一致才用 `decoder-rules-compare` 對照既有資料。B11 的補充平面測例獨立執行，沒有把新字混進這輪。

- 依[簡速字根使用經驗](https://lankudot.airfishlab.com/blog/2021-12-switch-to-boshiamy/)做部件縮碼實驗。只用 B3 自行分配的單鍵，還原到該模式的輸入字形，略過歧義。遇到 IDS 中有名字的子部件才可替換，保留整字的收筆。縮根後用同一套 C++17 規則截長補短。合成測例包括重複與巢狀部件、循環、不同地區、不同模式和全包圍封口。
- 參考[簡碼使用心得](https://blog.giveanornot.com/boshiamy-shorthands/)提出可反駁的兩鍵假設。用 B8 主碼至少三鍵且公開字頻大於零的字，高頻優先，同分依碼位。先試前兩鍵，再試首尾。每個字至多得一組簡碼，每組簡碼至多分給一字。分配時不看原表是否已有候選。
- 依[特殊符號教學](https://tdtb.org/nvda-blog/99)採用逗號前導。試用 Unicode 的直接相容分解，處理全形英數、圈號、帶括號或點號等形式。外框、數字、大小寫共碼與截取方式都是待驗假設，沒有修改標點鍵盤。

三類依上列順序去重。提案統計包含已占用的字碼。另設候選實驗組，僅能在 B10 已有的中間前綴填入完整碼，保護既有候選、下一鍵與兩端輔選。

| 假設 | 新提案 | 符合既有配對 | 未採用 |
|---|---:|---:|---:|
| 簡速部件 | 274 | 8 | 266 |
| 兩鍵簡碼 | 1,245 | 61 | 1,184 |
| 全形與帶框符號等 | 1,414 | 540 | 874 |
| 合計 | 2,933 | 609 | 2,324 |

繁中多命中一個漢字，四種模式聯集不變。兩鍵簡碼的命中僅 61／1,245，靠高頻和位置選取還無法還原原本分配方式。這輪不把個別差異寫回規則或列為核准例外。

相較 B10，受限實驗組新增 55 組碼、59 筆配對，7 筆吻合。首選從 24,021 增至 24,028，整列和順序從 19,297 增至 19,303。兩端各多 4 筆輔選，舊輔選和下一鍵集合都保留。仍有 49,303 組舊版沒有的碼，不能直接用於產品。Windows 同輸出查詢 109,777 次、交錯九輪，逐鍵中位數 22.07 → 22.21 ns，未見加速。兩個研究索引分別為 1,069,194 和 1,069,788 位元組。原始彙總見 `spelling/speed.csv`、`spelling-steps.json`、`rules-order.json` 和 `reachability.json`。

`spelling-audit.json` 僅在比對階段統計其餘 36,528 筆。同字同模式下先找等長且只差一鍵的提案，再找縮短的子序列，最後檢查是否多一個輔選鍵。這些是字串關係，無法據此認定拆碼錯誤的原因。

| 漢字配對的差異 | 筆數 |
|---|---:|
| 沒有同模式同字提案 | 557 |
| 只差首鍵 | 1,603 |
| 只差中間一鍵 | 8,325 |
| 只差末鍵 | 5,648 |
| 不同提案的單鍵差異位置不一 | 472 |
| 原碼為較短的子序列 | 1,559 |
| 原碼多一個輔選鍵 | 240 |
| 其他 | 12,417 |
| 合計 | 30,821 |

其餘 5,707 筆含半形與全形區段 245 筆、假名 416 筆、注音 201 筆，剩下按 Unicode 大類列計。分類不輸出字或逐筆鍵碼。

### 全包圍字的取大根

合成筆序依序寫外框前兩筆、內橫、內豎，最後封底。原先 `larger_root` 把三筆外框視為連續，誤把內豎與封底送給辨識器，無法合出「十」。現在只在確認完整外框且兩種拆法共用「囗」時，扣除尚未寫的封底一筆。測例先重現失敗，再驗證內部十字及兩條平行橫線。重跑盲生成後，`rules-freeze.json`、`derived-freeze.json`、`two-letter-freeze.json`、`metrics.json` 均逐位元組不變。

## B10 繁簡輸出轉換與末筆復原

延用 B9 的 `paths` 作為候選對照。兩次盲算均先排除 B9 聯集已有的配對，再依公開字頻、碼位排列。補空碼時只允許既有可接續的前綴，保留原清單、輔選鍵和所有下一鍵集合。首次試算未排除過去已有的提案，可增加 971 組碼。排除後為 182 組。下表只計排除後的結果。

- 打繁出簡原本只從 B5 已排序的繁中候選轉換。本次從 B8 以前及 B8 本身的繁中提案取英文字母碼，包含簡碼，依 `kSimplifiedVariant` 轉換，沒有指定轉換時保留原字。
- 簡中、繁中各自用 B5 的七種拆法與 B7、B8 的單碼對照組產生另一種字形的讀法。簡轉繁採 `kTraditionalVariant`，繁轉簡採 `kSimplifiedVariant`，不反轉別的方向推測答案。只保留目標模式公開字集內的輸出。同碼同字去重，歷次跨模式轉借結果不回流。
- 若 IDS 完整還原了原先未知的末根，現在會重新檢查該根的補碼，保留已知整字收筆。合成測試執行實際生成程式，核對三種 IDS 輸出、保留已知末筆和單向轉換。本次輸入的 B7、B8、B9 雜湊均未改變。

| 目標模式 | 新增配對 | 符合舊配對 | 尚待查 |
|---|---:|---:|---:|
| 打繁出簡 | 720 | 39 | 7,883 |
| 簡中 | 1,215 | 370 | 7,735 |
| 繁中 | 1,266 | 261 | 13,528 |
| 日文 | 0 | 0 | 7,991 |
| 合計 | 3,201 | 670 | 37,137 |

上述 670 筆代表公式產出和舊版的交集，另外 2,531 筆新提案不符。對照候選清單時只有 201 筆新配對進入實驗索引，其中 32 筆命中。首選符合從 23,999 增到 24,021，整列候選和順序符合從 19,280 增到 19,297。兩端各多 18 筆可用輔選，沒有失去既有輔選。仍有 49,266 組舊版沒有的碼，比對照組多 107 組，不能直接取代產品。

Windows 以相同輸出的 109,573 次逐鍵查詢交錯量測九輪，中位數為 22.26 和 22.29 ns，未見加速。原始資料在 `decoder-rules-compare` 的 `converted/speed.csv`、`converted-steps.json` 和 `rules-order.json`。同一份 `reachability.json` 的 `unresolved` 保留 B9 分組，B10 另記於 `converted_unresolved`。

另用 `decoder-a2-rebuild` 在未提供原表時搭配待查檔和順位檔重建，再用 `decoder-a2-product` 驗證建置入口拒絕原表及核對輸出。Windows 與 Kotlin 各重播 252,132 次按鍵。Windows 六種啟動排列的中位數如下。原 TSV 在首鍵才完成部分載入，須把載入和首鍵一起看。這次與 B9 的過渡索引完全相同，速度差異無法歸功於 B10 的離線規則。

| 查詢來源 | 載入（ms） | 首鍵（ms） | 逐鍵 p50／p95／p99（ns） | 私有記憶體增量（KiB） |
|---|---:|---:|---:|---:|
| 原 TSV `9217964` | 1.884 | 2.170 | 400／500／800 | 1,080 |
| 早期 A2 `4bcfde2` | 2.300 | 0.0084 | 200／400／600 | 592 |
| 重建 A2 | 2.364 | 0.0078 | 200／400／600 | 620 |

## B9 跨模式取碼與輔選

只讀 B8 的單一主碼。先按實際用來拆字的輸入字形分組，嘗試其他模式對同形的讀法。打繁出簡若用另一繁體來源才成功，沿用該次的實際來源。再對繁中及簡中嘗試公開資料中雙向唯一的繁簡對應。兩組都不會用本輪新碼再推導。各組按目標模式的公開字頻、碼位排序。與 B8 聯集去重後，同形新增 152 筆，命中 35 筆。繁簡對應新增 2,193 筆，命中 989 筆。合計另有 1,321 筆與既有配對不符。

下列實驗分別在 B8 的 `filled` 組上填空碼。完整配對聯集可用來統計規則覆蓋率，無法直接當作可用候選清單。命中、首選及整列順序均以舊版為準。新增碼及退步均相對 B8 實驗組。

| 實驗 | 新增碼 | 命中配對 | 首選符合 | 整列含順序符合 | 舊版沒有的碼 | 既有提示改變 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| B8 `filled` | 0 | 30,733 | 23,964 | 19,247 | 49,129 | 0 |
| B9 `transferred` 保留完整碼和輔選鍵 | 1,354 | 31,274 | 24,491 | 19,755 | 49,896 | 947 |
| B9 `paths` 再限於既有前綴 | 89 | 30,773 | 23,999 | 19,280 | 49,159 | 0 |

兩組在這三項命中指標上均無舊命中喪失。第一組仍會增加 361 個前綴，98 個原本不能接續的完整碼變得可接續。第二組只在原有、可接續的前綴上新增完整碼，逐一核對所有下一鍵集合相同。

[輔選檢查](../testpilot/workloads/decoder/reachability.py)假設候選全部可見、無自訂詞和隱藏字。Windows 用 VRSFWLCB 列出第二至第九個候選，完整碼優先。Android 預設用 VRSF 直接選第二至第五個，完整碼及可接續前綴都會阻擋輔選。第一組 Windows 新增 96 筆、失去 0 筆，Android 新增 83 筆、失去 1 筆。第二組兩端各新增 6 筆、失去 0 筆。這是對研究組的靜態比對，不能據此宣稱與正式產品的所有輸入行為一致。

`reachability.json` 也將 37,807 筆待查直接碼分組。除 6,247 筆非統一漢字和 67 筆單鍵漢字外，對末鍵符合 Windows 輔選規則且前段有完整碼的項目，只有 262 筆符合父候選的預期順位，454 筆在其他順位，7,892 筆不在父清單。其餘二、三、四鍵各 1,683、10,469、10,733 筆。輔選和直接碼的操作不同，這些統計不抵扣待查筆數，也不判定簡碼或容錯碼。

Windows 每組與 B8 配對量測九輪，每輪 109,172 次逐鍵查詢。第一組從 22.30 到 22.37 ns，第二組從 22.02 到 22.20 ns，未顯示加速。兩個候選實驗皆未進入產品。

## B8 主碼選擇與地區部件

基本組只看第一組部件與其已知補根，無法組碼就留空。[取碼流程](../shared/decoder/root_rules.py)現另提供第一組能拆出的公開形體，使用該形體自己的部件與收筆重新組碼。若有不同繁體來源，這可避免把一個字形的收筆套到另一個字形上。三組都用同一個 C++17 組碼函式和公開字頻。每個模式每字最多給一組主碼。

1. `recovered` 保留可用基本碼。沒有結果才依序試整字收筆、另一個可用拆法、筆順分節、遞迴拆解。只接受每組的主碼欄。
2. `fire` 在簡中輸入辨認「鱼、鸟、乌、马」末尾代表四點的橫筆。只處理完整的部件。遇到同一串筆畫而未確認部件時維持原拆法。
3. `inside` 再處理 IDS 以「凵」向上開口的包圍，內部先取。兩種調整都要求[整段字根吻合](../shared/decoder/structure.py)。只有末根改變才重取補根。這兩項假設參照[嘸蝦米學習步驟的分節和簡化形規則](https://deltazone.pixnet.net/blog/posts/13360499892)，沒有以舊字碼選擇規則。

| 單一主碼 | 生成 | 命中 | 較上一步找回／失去 | 首選相符 | 完整清單相符 | 較上一步清單改善／退步 |
|---|---:|---:|---:|---:|---:|---:|
| 基本組 | 39,575 | 25,694 | — | 20,005 | 17,522 | — |
| 補回空缺 | 40,033 | 25,916 | 222／0 | 20,150 | 17,629 | 118／11 |
| 簡化部件 | 40,033 | 26,061 | 145／0 | 20,285 | 17,785 | 158／2 |
| 先取包圍內部 | 40,033 | 26,107 | 46／0 | 20,326 | 17,825 | 40／0 |

`regional-steps.json` 按模式統計扣除 B7 全部推導後的增量。補回空缺的讀法都已在其他分支提出。簡化部件在簡中新增 275 筆，命中 145 筆。先取包圍內部再新增 54 筆，命中 38 筆，其中繁中 18，簡中與打繁出簡各 6，日文 8。累計新增 183 筆，與上表單一主碼多命中的 413 筆分開計算。

`rules-order.json` 的 `priority` 將最後一組直接對照基本組。雖然命中配對全數保留，仍有 12 組首選、13 組完整清單退步。另用 `filled` 測試在 B6 只填空碼組上保留每份清單，按碼長由短至長填空碼，避免使用已有父碼的輔選鍵。兩種實驗都不會用舊版清單決定哪些字加入。

| 保留既有清單的實驗 | 命中 | 首選相符 | 完整清單相符 | 原表外字碼 |
|---|---:|---:|---:|---:|
| B6 只填空碼 | 30,632 | 23,867 | 19,162 | 49,068 |
| 再加入 B8 空碼 | 30,733 | 23,964 | 19,247 | 49,129 |

相對 B6 這個對照組，B8 新增 164 個鍵位。舊有首選與清單未失去命中，但 54 個既有前綴的下一鍵集合改變，新增 61 個前綴，其中 14 個原來只作完整碼。這些差異仍會改變使用體驗。這一組與獨立主碼、使用原順位的相容重建分開驗收。

`decoder-rules-compare` 先對每個 A2 做 3,817,216 次查詢檢查，再取相同輸出的九輪 Windows 逐鍵中位數。`regional/speed.csv` 的 28,353 次查詢從基本組 24.00 ns 到 B8 的 23.92 ns，另一次為 24.16 → 24.25 ns。`filled/speed.csv` 的 109,123 次查詢由 B6 的 22.74 ns 到 B8 的 22.83 ns。未觀察到穩定加速。

## B7 整字與子樹的大根辨識

[結構讀取器](../shared/decoder/structure.py)依地區分開建立大根索引，保留 [Unicode IDS](https://www.unicode.org/versions/Unicode17.0.0/core-spec/chapter-18/) 中左右、上下、包圍及重疊的運算子和子節點順序。這一輪只解析 ⿰ 至 ⿻。只有一個已知根符合完整結構時才合併。順序不同或有多個根吻合時維持原拆法。圈號表示筆畫數，不能用來識別大根。走之等延後取根的處理放在結構比對之後。

`decoder-a2-contract` 使用[合成結構測例](../testpilot/workloads/decoder/structure_contract.py)，包括同一組部件換方向、整字吻合、巢狀吻合、歧義、圈號、循環參照和殘缺輸入。三組實驗沿用基本組的末筆、C++17 截長補短與公開字頻排序。每字每模式至多產生一個讀法，無法組成字碼時不列入。先執行 `decoder-rules` 兩次獨立生成並凍結，然後由 `decoder-rules-compare` 重現後比對。

| 單一讀法 | 產生配對 | 命中 | 相對上列新增／失去命中 | 首選相符 | 完整清單及順序相符 |
|---|---:|---:|---:|---:|---:|
| 基本組 `basic` | 39,575 | 25,694 | — | 20,005 | 17,522 |
| 依地區描述展開，具名部件沿用基本拆法 `literal` | 34,974 | 22,005 | 31／3,720 | 17,075 | 14,721 |
| 加入整字和子樹合併 `folded` | 34,974 | 22,006 | 1／0 | 17,076 | 14,722 |
| 繼續拆解具名的非字根部件 `recursive` | 37,162 | 22,801 | 2,531／1,736 | 17,601 | 15,117 |

另一項實驗從 B6 全部推導開始，依序排除既有配對。直接展開新增 1,035 筆，命中 12 筆。合併新增 5 筆，命中 0 筆。上表多出的 1 筆已由其他規則產生。繼續拆解新增 1,507 筆，命中 23 筆。合計 35／2,547，另有 2,512 筆與舊版不符。只保留研究結果，未變更兩端出字方式。

Windows 測速取九輪中位數。每組 A2 先各驗 3,817,216 次查詢，再對兩邊回傳相同結果的逐鍵輸入計時。`subtree/speed.csv` 的 25,874 個查詢由直接展開的 22.75 ns 變成合併後的 23.08 ns。`nested/speed.csv` 的 23,312 個查詢由合併後的 22.64 ns 變成繼續拆解的 22.43 ns。重測分別為 23.52 → 23.28 ns、22.44 → 22.43 ns。兩組輸入不同，首次合併與重測的差異方向也不一致，不能據此判定加速。結構解析只在建表時執行。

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

## 共用索引的桶內搜尋

以 `9f9bb23` 為對照。同一部 Windows 主機先後在修改前後各執行一次 `testpilot --root build/testpilot liu_kai_decoder --case decoder-b3-speed --case decoder-windows-profile`。兩次都用同一組盲生成的 B2／B3 資料及同一編譯器。比較 `checks.csv`，並逐列比對 `speed.csv` 的情境、輪次、索引、查詢次數與校驗值，72 列全部一致。

| B3 測項 | 每輪查詢次數 | 原搜尋中位數（ns） | 新搜尋中位數（ns） |
|---|---:|---:|---:|
| 共同輸出的逐鍵查詢 | 53,991 | 28.65 | 18.46 |
| 完整字碼 | 62,908 | 34.64 | 18.91 |
| 下一鍵 | 19,326 | 35.42 | 28.66 |
| 反查 | 34,317 | 114.79 | 112.44 |
| Windows 繁中逐鍵 | 99,740 | 25.94 | 19.95 |

前四列是共用 C++17 查詢，最後一列出自 `windows-stroke.csv`，各取九輪中位數。Windows 繁中逐鍵耗時減少 23.1%。反查並未改動。B3 索引仍為 875,138 位元組，工作集增量中位數均為 1,015,808 位元組。載入中位數由 1,903 變為 1,929 微秒。兩次測量並非交錯執行，不據此推論 Android 裝置或整體輸入延遲。

`Section::lower` 每輪固定將剩餘跨度減半。當跨度為偶數，落在左半時容許再比較一次中點。兩側使用同一跨度，讓編譯器能以條件移動決定下一輪起點。未改磁碟格式或增加查詢表。`decoder-contract` 用合成資料對照 `std::equal_range`，包含奇偶桶、空桶、重碼、缺碼及首尾邊界。

另以 `decoder-a2-product` 執行相容索引重播。每輪 252,132 次 Windows 按鍵的第 50、95、99 百分位在前後兩版皆為 200、400、600 ns。166,691 次前綴遮罩查詢的中位數由 28.00 降至 24.77 ns。逐鍵查詢核心的改善未在這項完整引擎測試的百分位數中顯現。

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

## 共用引擎的繁中全碼測例

依 [雙線介面契約](decoder-engine-interfaces.md) 備妥 U、I、T，確認本工作樹使用自己的 TestPilot 虛擬環境與報告目錄。這個測例不需要原表、例外清單或舊索引。

```powershell
& $tp --root build/testpilot liu_kai_decoder --case decoder-engine-full-rules --repeat 1
```

測例先從 `rules.py` 的 `LESSONS` 取得八組公開例字，依字的純量值排序，逐列將字、Tab、期望碼和 LF 編成 UTF-8。147 例的 SHA-256 固定為 `a7ecbe254740469670959b7b799ea7a4f8862d7dacfa4ae1c7add9281e3c3a7c`。期望碼只在生成結束後比對。每個規則都必須通過各自的開關對照測試，另驗證筆跡讀取、幾何與分節。

`lessons.json` 記錄通過的模組編號、未通過例字的期望碼與實際碼、兩個產物的 SHA-256，以及每個部件實際用於多少個其他字。共用次數以不同輸出字計，排除該部件自身。任一項少於兩字就報錯。例字結果不代表原表命中率。

- `scope=public-ids` 供兩線整合前測試。尚無 `scope.tsv` 時，測試程式只將公開 IDS 的字形與例字字形交給 C++ 的 `generate_full`。此結果不能用來判定 S1 或 S3 出關。
- `scope=product` 時以正式 `gen --target full-rules` 讀取第二線提供的收字範圍。實際命中率、欠帳與多產以後續 `compare` 的 `report.json` 為準。

`data/roots.tsv` 以原有 `roots.py` 的共用字根族為起點，欄位為字根、單一字母、末筆類別與結構角色。`?` 表示末筆待判定。數字免補、走之後取、點與斜牆由角色欄位識別。`data/components.tsv` 只列能跨字共用的部件與切分後的根序。兩份資料由 C++ 直接讀取。S1 基線只讀單根及一層完整 IDS，S3 另用遞迴結構、筆畫與共用切法。S3 的來源列 `component.<十進位純量>` 可回查使用的部件。

### 繁中全碼分批核對（S3-A）

先以 `decoder-engine-full-rules` 核對 147 例與部件共用情形，再以 `decoder-engine-traditional` 的 `report.json` 核對命中字數。兩次生成的 `lessons.json` 應有相同的列與來源雜湊。生成時只讀規則資料與公共輸入，生成完成後才用現行字表比對。

每批提交訊息依實測順序列出條目。從父提交起逐項套用，片段定義和首次引用它的切法一起套用。每一步都重跑全碼生成與比對，依字計算新舊命中集合的差集，同字有多個碼只計一次。每項至少改變兩個字，新增命中須多於失去命中，既有例字不得退步。整批以未四捨五入的淨增字數除以分母，達 0.5 個百分點才繼續。

統計未命中字時，從繁中漢字集合扣掉已命中任一全碼的字，再依 `debt-reasons.tsv` 每字歸一類。已命中但另有未解碼的字不重計，多產的碼也不另加進未命中字數。

### 繁中備選全碼與簡碼（S4）

使用上述公開輸入及 `LIUKAI_REFERENCE_TSV` 執行 `testpilot --root build/testpilot liu_kai_decoder --case decoder-engine-traditional --repeat 1`。TSV 一律使用 UTF-8、LF。測例先建置全碼並固定雜湊。若有 `data/mappings.tsv`，同一個 C++17 產表程式會在另一個目錄以 `--target traditional` 重跑。兩個目標都在讀取對照字表前完成生成。主碼、備選全碼和簡碼分別記為 `primary`、`alternate`、`shortcut`，同字同碼有多個來源時，逐一保留。

- 根目錄的 `lessons.json`、`report.json`、`debt-reasons.tsv` 與兩個全碼命中率仍只量 S3。S3 測例不讀簡碼或例外。字根角色 `fixed-tail` 保留指定補鍵，遇到 `?` 的收框則讓內根補碼。標為 `late` 的下包框保留書寫順序。
- `traditional/report.json`、`missing.tsv`、`extra.tsv` 核對整個繁中模式，含已簽核的非漢字。測例以這份報告計算欠帳與多產。未簽核的提案不參與正式計分。原表無用途欄位，未解列仍標為未分類。
- `pipeline` 的漢字採 S1 基線，與 `nonhan` 都只套用共用清單中的非漢字例外。繁中漢字的例外由 `traditional` 核對。所有目標讀入清單時仍檢查欄位格式與字形範圍。
- `mappings.tsv` 依序為 `rule_id`、`roots`、`keys`、`tail`、`position`、`modes`。依根的身分比對，方括號中的片段是一根。單段規則替換原根序的一個連續區段，再取前三末一或補短。`any` 允許首位，`inner` 排除首位。起點超過第三根時只考慮到字尾的區段。替換直到字尾且需要補鍵時才可用 `tail` 覆寫，`-` 表示沿用原補鍵。縮根用 `shortcut.fast.*`，其餘用 `alt.*`。產表不讀原表順位。
- `shortcuts.tsv` 只可列模式、字與樣式。`style.ht` 取至少三根的首尾，`style.drop` 省去兩根的補鍵，`style.htv` 取至少兩根的首尾再加 v。四碼可用 `style.124`、`style.123`、`style.134` 選位置，或用 `style.12b`、`style.1tb` 取前二或首尾再加補鍵。每個樣式只對清單上的字產生一碼。

歸納時對主碼已命中的字以 `SHA-256(UTF-8("s4:" + 字))` 排序，前 70% 發現，後 30% 保留。按不同字碼對計算命中減多產，每條至少淨減三列且命中三字。保留組有產出但淨增非正，或至少五列且命中率比發現組低 25 個百分點以上，均剔除。逐條抽掉映射後再核對獨有貢獻。保留組已參與篩選，報告應另列否決前的結果。

S4-B 沿用主碼命中字的原分組，另對 421 個主碼未命中的字依相同方法切分，合計發現 11,817 字、保留 5,064 字。每批只計相對於前一批的差異。同一字碼對已經存在時不重複計分。對增加的映射，分別在發現組和全域拿掉各條規則後重算，至少要多出三筆例外並涉及三個字。所有新資料都要在凍結候選後才使用保留組否決。

映射的 `position` 也可用 `before`（後方還有根）、`second`（從第二根起）、`visible`（起點在前三根）、`near-end`（後方至多兩根）及 `short`（替換後至多三鍵）。位置後的 `!` 列出不允許緊接的字根。例如 `before!人` 要求還有下一根，且下一根不能是「人」。這些條件都在原始根序比對，鍵位相同的不同字根分開處理。收窄規則時以消除的多產列扣掉失去的命中列計算淨減。

部件邊界另有三種限制。`start` 從第一根開始，`end` 包含最後一根，`inner-end` 只在字尾且不從首根開始。即使部件位置符合，仍以整個替換後的根序計算截長與補短。

繁中備選也可來自同模式收錄的另一種字形。從既有、已驗證的 Unihan.zip 取 `Unihan_OtherMappings.txt` 與 `Unihan_Variants.txt`。若 Big5 常用字（A440 至 C67E）的 `kSimplifiedVariant` 直接指向此區間外的收錄字，取後者的繁中結構主碼作為前者的備選。只走一步，不傳遞簡碼、別的備選或例外。來源 `alt.variant.<十進位碼位>` 記錄提供主碼的字，輸出仍是繁中原字。

位置前綴 `common.` 只在來源字落於同一 Big5 常用區間時啟用，仍須符合後方的位置與鄰根限制。其餘規則不受此條件限制。例如 `山山` 的備選 `eu` 限常用字，避免把同根序的罕用疊山字也視為「出」。

當原根序有兩個互不重疊的匹配時，另以兩段同時替換後的根序截長補短。前段只能用不限常用字、且不展長的映射，後段仍須符合原始位置條件。兩段至少有一個縮根就歸簡碼，其餘歸備選全碼。來源以 `--` 分隔兩個規則 ID。兩段均在原根序匹配，不對替換結果再套映射。

當 `keys` 是 `style.ht`、`style.htv`、`style.124`、`style.12b` 或 `style.1tb` 時，根段只判斷整字能否採用該樣式。條件 `penultimate` 表示該段之後恰有一根。這類規則只作用於完整讀法，不參與雙段替換。無法套用的樣式跳過，明列於簽核清單的樣式則仍嚴格驗證。

位置前綴 `outside.` 適用於不在上述 Big5 常用區間的字，包含未收錄於 Big5 的字。與 `common.` 一樣，限定字集的規則不可作為雙段替換的前段。

根序也可用 `@` 後接一個 `components.tsv` 中的具名部件。讀法必須實際用過此拆法，且對應根序在指定位置連續出現。例如 `@出` 使用「出」的共用拆法，排除只有兩個「山」相鄰的字形。

### 簡中與日文備選全碼及簡碼（S5、S7）

以同樣的環境執行 `--case decoder-engine-simplified --case decoder-engine-japanese`。來源資料、產表與比對分離。兩種模式保留各自的收字範圍和主碼，套用同一套替換、雙段組合、條件簡碼與逐字樣式。沒有映射檔的地區全碼測例只產主碼。

- `modes` 依繁中 T、簡中 G、日文 J 順序，列出規則適用的模式，每條共用映射只存一次。切法與筆跡後字根覆寫先讀兩區共用的 `*-GJ.tsv`，再讀單一地區資料，同一區不允許重複定義。
- 簡中另取繁中同字主碼。日文另取繁中與簡中同字主碼，若只有末鍵不同，兩地必須一致。兩側須同時收錄同一碼位。日文也沿用繁中區內的 Big5 常用字直接異體規則。供體只使用獨立拆出的主碼，備選、簡碼及例外列都不能再轉用。
- 依 S4-B 原分組保留同字歸屬。簡日新增的相異漢字按相同雜湊規則另分 70%／30%。三區合計發現 13,450 字、保留 5,764 字。同字不同模式的列各自計分，計算不同字數時只算一次。例外數等於字面補列、排除與逐字樣式適用列的總和。
- 完整驗收仍要求零缺列、零多產。未簽核提案不進入生成資料。

### 部件與字根的其他讀法（提案）

同一根段可在組合前換成另一串鍵。讀法沿用 `mappings.tsv` 六欄，先核對原始根序、位置、模式，再套用既有截長與補鍵。新讀法只替換一次，不參與雙段配對。公開異體與 IDS 可提供較長的部件切法。若替換鍵超過四鍵，保留前三鍵及末鍵即可，外側尚有其他根時仍由最外側的末根決定最後一鍵。前綴 `alt` 表示等長或展開，`fast` 表示縮根，與最後輸出的碼長分開判斷。

- `alt.auto.*`、`fast.auto.*` 在條件成立時直接生成。
- 第一層的 `alt.opt.*`、`fast.opt.*` 須在隔離副本的 `readings.tsv` 列出。三欄依序為 `section`、`text`、`rule_id`，例如 `TRADITIONAL`、`林`、`alt.opt.001`（合成例）。不記碼、不記字根位置。清單缺席時第一層停用選用讀法，發行目標仍將符合條件的清單外替換送入第二層。重複、範圍外、未知 ID、無主碼、套不到的根段、同一讀法在同字產生相異結果都會報錯。
- 套用另一種拆法後若還要取簡碼，可在該單段讀法的補鍵欄用 `style.ht`、`style.123`、`style.124` 或 `style.134`。先替換原根段，再對替換結果取頭尾或指定鍵位，同一次計算不另加末筆覆寫。
- 來源保留讀法 ID，縮根的來源另加 `shortcut.` 前綴。打繁出簡合併繁、簡兩區的結果及本模式直接指定的對應字讀法。
- 依既有字級 70%／30% 分組找共用讀法。供選規則須由發現組至少兩個相異字支持，保留組也須至少一個相異字命中，跨區同字只算一次。逐讀法獨立驗證可含已由其他路徑生成的正確字碼。不同規則重疊的產出只補一次。
- 在隔離工作目錄分別執行 `decoder-engine-traditional`、`decoder-engine-simplified`、`decoder-engine-japanese`、`decoder-engine-tw-simplified` 及 `decoder-engine-release`。後者會比對來源、完整五欄及 A2 雜湊。審核用全開量測只將本次 `.opt.` 改成 `.auto.`，保留範圍和結構條件，逐模式比較多產集合。

### 依部件邊界取碼

`fast.opt.side.*` 只在上述三欄清單點名時使用。先採用主碼實際使用的兩根部件切法，否則取當區唯一 IDS 的第一或最後子樹。左右、上下、包圍結構分別對應左與右、上與下、外與內。多個結構、缺根、套不到或重複主碼均不能作為有效提案。這些 ID 由引擎保留，不可再於 `mappings.tsv` 定義。

- `first.raw`、`last.raw` 取該側根鍵，不加補鍵。相應的 `full` 依該側自己的末根補鍵，`ht` 對三根以上的部件取首尾。
- `last.head` 取末側第一根，可用於右側只有「寸」的「對」，不會同時附加「寸」獨立成字時的補鍵。`root` 則只省略整字單根的補鍵，另行統計。
- 執行 `decoder-engine-traditional` 會先跑 `tests/shortcuts.cpp` 的合成部件、清單與不適用案例。所有讀法都直接使用原始結構，不再串接其他替換。

### 由外而內與重新拆根

下列讀法同樣使用三欄適用清單。所有取根先於補鍵與四鍵截長。先依當區唯一 IDS 展開已具名的多根部件，保留內層已辨識的單根及片段。包圍節點維持框在內容之前，交疊不猜內外。

- `alt.opt.outer.edges` 和 `alt.opt.outer.level` 要求正常遍歷得到的根序與原主碼逐根完全一致。前者在同一軸從兩端往中央取，後者在同一軸先取單根，再取多根子樹，兩組內各自保序。這兩種才計入固定拆法的外內重排。
- `alt.opt.cut.direct` 打開整字一層，依序取各直接子部件。`alt.opt.cut.tree` 遞迴取結構順序，允許拆開原本的整字單根。`alt.opt.cut.first`、`alt.opt.cut.last` 僅打開複合字的首根或末根一層。這四項另計，不把換根、開根或還原原始結構歸功於由外而內。
- 每個讀法須能由結構重算。結構不明、未解根、超過遞迴上限或所得碼與主碼相同時，不接受該提案。引擎不枚舉根的排列，也不讀參考碼。

### 審查後的部件拆法

資料來源為外部模型提出、人工審查。盲測拆法可依字形採用，給碼後提出的拆法或讀法須能由現行表至少三個不同字支持。同字跨模式只算一次。字形與公開 IDS 或筆跡明顯不合時不採用。比對碼只供離線驗證。

可由至少兩個其他繁體字共用的切法放在 `components.tsv`，沿用 S3 實際使用數檢查。各原生模式另外讀取 `components-reviewed.tsv`，四欄依序為部件、根序或局部單鍵、適用地區和用途。只有 `key` 列的第二欄填單鍵，其他列以字根和方括號片段記錄拆法。

- `part` 依具名部件拆分，可用在其他字中。不得覆蓋現有單根或切法。
- `subtree` 只比對完整的 IDS 子樹。例如「旅、祣、玈」共用的 `⿱𠂉④`，單獨出現的 ④ 不會被當成同一部件。
- `alternate` 保留整字的獨立結構讀法，同字可列多種。只依原始字根及其指定補鍵組碼，不傳入其他字，也不接續套用簡碼。這樣能讓「亍」保留另一讀法，同時維持「行、街、衡」的原部件。
- `span` 比對主讀法中的完整根段，替換一次後才補鍵或截長。例如「亜」可取「一罒一」，連帶用在「悪、唖」。只比對原始根序，不串接其他替換。
- `key` 宣告後續審核拆法以方括號引用的局部字根及單鍵。只供 `alternate` 和 `span` 的新拆法使用，不更動原字根、筆跡切分或主碼。來源為外部模型提出、人工審查，對應字另走下節的公開關係。

繁中末筆修正使用 `roots-T.tsv`，不繼承簡中與日文的共用修正。獨立執行 `decoder-engine-full-rules` 保留 S3 共用範圍。`decoder-engine-traditional` 會再跑合成的子樹邊界、根序驗證及地區隔離測例。

### 對應字讀法

`variant-links.tsv` 每列指定輸出模式、目標字、來源字和依據。這是按模式選用的字對，沒有輸入碼或排名。對應字可以提供多個讀法，各區只從引擎直接產出的主碼、異讀與簡碼取一次快照。字面、已借來的讀法、打繁出簡的結果都不能再當來源。供體字的地區與 Unicode 純量記在 `alt.link.` 來源 ID。先套用原生模式的例外，再照既有規則打繁出簡。單模式與發行產表使用相同的三區輸入。

`unihan` 逐對核對既有 Unicode 17.0.0 的 `Unihan_Variants.txt`，採繁簡、語義、專門語義及 Z 異體的雙向直接關係，忽略標註與 `kSpoofingVariant`。不做傳遞閉包。沿用既有的 [Unicode 資料授權](https://www.unicode.org/license.txt)。`reviewed` 另列以下人工核過的對應，限定檔內的方向及模式。

| 字對或字族 | 補充依據 |
|---|---|
| 靱、靭及鷆、鷏 | IDS 同結構，分別以刄／刃、眞／真作相同位置的異體部件 |
| 胧、矓及绵、緜 | Unihan 的朧、綿各自連到表列的兩個字形，人工核准直接對應 |
| 逓／递、歴／历、変／变、衞／卫、塩／盐 | Unihan 的遞、歷、變、衛、鹽分別明列左右兩形的語義異體與簡化關係。逐對核對後直接採用來源字的結構，不借用中間字的讀法 |
| 参、參與叁 | 教育部[參的異體](https://dict.variants.moe.edu.tw/dictView.jsp?ID=5140&la=0)，直接取叁的結構 |
| 飆、飊、飇、飚、飙 | 教育部[飆的異體](https://dict.variants.moe.edu.tw/dictView.jsp?ID=75387)及 Unihan 的簡化形。風部沿用風／风的共用讀法，飊與飇可自行組碼 |
| 馍、糢 | 馍對應饃，教育部[糢](https://dict.concised.moe.edu.tw/dictView.jsp?ID=3674&la=0&powerMode=0)收通用寫法 |
| 游、遊 | [OpenCC 繁轉簡對照](https://github.com/BYVoid/OpenCC/blob/master/data/dictionary/TSCharacters.txt) |
| 演、縯 | [縯的簡轉用例](https://shyyp.net/w/%E7%B8%AF)，只用於查字。Unihan 簡化形為𬙂，繁簡轉換表不變 |

`unihan` 另核對同版 `Unihan_OtherMappings.txt` 的 `kJinmeiyoKanji`、`kJoyoKanji` 及 `Unihan_IRGSources.txt` 的 `kCompatibilityVariant`。僅採明列的 Unicode 純量，例如勳與勲、寬與寛。純年份不提供字對。

`region` 只允許借用另一原生模式中同一個 Unicode 字的直接讀法。三區共用相同的快照，既有的 `alt.region.*`、`alt.variant.*` 和新加的 `alt.link.*` 均不得再供其他字借用。這保留當區的原始筆跡與主碼。例外清單的適用列只統計 `shortcuts.tsv` 和 `readings.tsv`，字對適用數另計。

發行產表時，對應字的表外碼依[發行候選分層](decoder-engine-interfaces.md#發行候選分層)進第二層。合成測例核對直接借碼、繁中轉入及清單外替換的來源，單模式仍只輸出第一層。

## 量測解讀

- 共用索引使用 `LKAI0001` 格式，由 [編譯器](../shared/decoder/compile_index.py) 建立。實驗中四個模式均以合成順位權重編譯。每份索引核對 3,817,216 組一至四鍵的完整輸入空間，並另測輔助鍵。B3 沒有取代產品匯入、長碼、詞組或個人權重的處理。
- B1 和 B2／B3 的 `speed.csv` 保留九輪各九批的平均時間，每輪交換先後順序。每筆輸入在兩版的非空結果和順序必須相同，並核對輸出校驗值。這個比較只變動生成資料。
- `windows-load.csv` 分別以五個新行程讀取全表並建好兩個方向的索引。記錄微秒、私有位元組與工作集增量，保留作業系統檔案快取。`windows-stroke.csv` 核對繁中每個有效字碼的全部前綴，含空結果，九輪交錯測量。兩者都回傳 Unicode 純量，現行 TSV 路徑包含 UTF-8 轉換。這個比較只變動查詢實作。
- 以上量測不含 TSF、編輯框、候選視窗或 Android IME 事件。雙端正式接入及發版另需各自的操作回歸、隱私和打包驗收。
