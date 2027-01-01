# 共用拆字引擎介面（#46，步驟 0）

這份契約定義共用引擎的產表、排序及驗收介面。產品目前使用既有查詢核心和字表。

## 產表與來源

所有 TSV 用 UTF-8、無 BOM、LF，首列為下表指定欄名，欄間一個 Tab，無引號轉義。保留文字本身的空白與異體，不做正規化。數字為十進位整數。模式固定依 `TRADITIONAL`、`SIMPLIFIED`、`TW_SIMPLIFIED`、`JAPANESE` 排列，對應 [types.hpp](../shared/decoder/engine/types.hpp) 的 `Section` 列舉順序。

| 檔案 | 欄位（由左至右） | 約束 |
|---|---|---|
| `rows.tsv` | `section code text` | 每個三元組一列。`code` 為 1 至 4 個 `',.[]abcdefghijklmnopqrstuvwxyz` 內的 ASCII 字元。`text` 為一個 Unicode 純量，排除 NUL、Tab、CR、LF |
| `sources.tsv` | `section code text input_section input_form kind origin rule_id` | 每個三元組一至多列。每個相異的完整八欄紀錄保留一次，禁止孤立來源 |
| `overflow-rows.tsv`、`overflow-sources.tsv` | 與上述兩檔分別同欄 | 發行目標的第二層列及來源，前三欄與第一層互斥 |
| `extensions.tsv` | `section code text` | 字表範圍外的擴充字，另檔交付，排除於五欄與 A2 驗收之外 |
| `dictionary.tsv` | `section code text freq order` | `order` 的輸出，可直接交給 [compile_index.py](../shared/decoder/compile_index.py) |
| `overflow-dictionary.tsv` | `section code text freq order` | `order --overflow-out` 的第二層輸出，`freq` 固定為 0，`order` 在每模式內獨立從 0 起算 |

前三欄是輸出鍵。`input_section` 與 `input_form` 是實際取碼的模式與原始字形，字形與 `text` 使用相同的純量限制。`kind` 與 `origin` 各自獨立，值取 C++ 列舉的英文小寫名稱。

- `kind` 為 `primary` 主碼、`alternate` 全碼備選、`shortcut` 簡碼、`kana` 假名、`bopomofo` 注音、`literal` 字面例外。每個輸入模式與字形最多一個不同的主碼。
- `origin` 為 `native` 本模式、`converted` 繁碼轉簡、`self` 併入的簡體自形碼。本模式的輸入模式及字形等於輸出。後兩者的輸出模式為 `TW_SIMPLIFIED`，分別保留 `TRADITIONAL` 與 `SIMPLIFIED` 的原始輸入、碼、`kind` 和規則 ID。即使繁簡同形也按來源辨識。
- `rule_id` 是穩定、非空的規則或清單識別碼，僅用 ASCII 字母、數字、點、連字號、底線。簡碼以 `shortcut.<style>` 連回適用清單，字面例外以 `literal.<reason>` 連回原因。多項規則命中同一候選時逐項保留，禁止把主碼、備選與簡碼互相覆蓋。
- `gen` 以模式及碼的 ASCII 字典序輸出。第一層組內按字的純量值排列，由 `order` 決定正式候選順序。第二層組內直接依候選順序排列。各候選的來源再依其餘欄位的列舉順序、純量值或 ASCII 序排序。

## 資料與例外

`--data` 指向 `shared/decoder/engine/data/` 的工作副本。共用規則及審核過的結構拆法可進版控。獨立拆法記錄字根序列，對應字只記適用範圍與依據。禁止把歷代備選聯集、舊索引、核對用字碼及待查清單交給生成器。

| 檔案 | 欄位 | 用途 |
|---|---|---|
| `scope.tsv` | `section text` | 各模式收字集合，只列字 |
| `shortcuts.tsv` | `section text style` | 每種簡碼樣式一列，`style` 是樣式 ID，字碼由通用規則計算。全碼不得使用適用清單 |
| `literal.tsv` | `section code text reason` | 核准的字面例外（含符號），原因使用穩定分類 ID |
| `readings.tsv` | `section text rule_id` | 第一層採用的選用讀法及投影。同一條選用替換也可在清單外產生第二層候選 |
| `components-reviewed.tsv` | `component parts modes use` | 審核過的部件、子樹、根段、局部字根及獨立拆法 |
| `variant-links.tsv` | `section text donor source` | 指定可直接借用讀法的字對及依據，含跨區同字及打繁出簡 |
| `exclude.tsv` | `section code text reason` | 第一層排除的多產，逐類統計。發行目標保留符合第二層條件的漢字列。非漢字排除適用於兩層 |
| `order.tsv` | `section code op text rank count value` | 僅供排序和權重覆寫使用 |

對每個目標模式先依收字範圍產生碼與來源，再套排除、加字面例外。S6 的輸入是已完成這些步驟的 S4 與 S5 結果。相同模式內的重複鍵、無效樣式、範圍外項目、沒有生成對象的排除、可由規則生成的冗餘例外、排除與字面例外衝突均報錯。簡碼適用鍵含樣式，字面例外與排除鍵各取前三欄。跨模式合併須保留全部來源。S3 單測通用全碼，略過簡碼、字面例外與排除。

### 排序檔

`order.tsv` 未使用欄位填單一 `-`。`rank` 是該模式同碼內從 0 起算的名次，`value` 依操作解讀。每個操作只改既有列。

| `op` | 使用欄位（另含模式、碼） | 語意 |
|---|---|---|
| `rank` | `text rank` | 類別規則無法重現的同碼組，逐字列出整組的連續名次，必須是該組的完整排列 |
| `place` | `rank count value` | 從同碼 `rank` 起取正數 `count` 列，放到模式最終行號 `value` 起的位置，支援同碼分段與跨碼中斷 |
| `head` | `value` | 覆寫整組首位權重，每組至多一筆 |
| `freq` | `text value` | 最後覆寫單一候選權重，每鍵至多一筆 |

先按碼的 ASCII 字典序、組內類別規則及 `rank` 覆寫得到基準序。先抽出全部 `place` 片段，再依指定的最終位置放回，其他列依基準序填入空位。片段來源及目標不得重疊、越界或顛倒同碼名次。缺列、重複、過時的覆寫報錯。

`order` 是模式內從 0 起算的最終行號。預設首位權重為 `100 - 所有較早模式同碼的列數`，有 `head` 時以其值替代。`freq` 為首位權重減 `rank`，跨片段持續累計，再套 `freq` 覆寫。最終權重範圍為 0 至 127。

### 發行候選分層

第一層是現行字表的 71,897 列，保留五欄原值及順序。第二層加入 `mappings.tsv` 的 `alt.opt.*`、`fast.opt.*` 在適用清單外算得的碼，以及 `exclude.tsv` 排除的漢字多產。選用替換沿用各模式與結構條件，逐次直接套在原讀法。打繁出簡沿用轉換規則和打繁出簡的收字範圍，來源保留原模式及字形。`projections.hpp` 的 14 條投影僅依第一層清單啟用，唯一例外是 `alt.opt.cut.tree`：繁中、簡中、日文三個原生模式中，主讀法只有一個字根且該字根就是整字本身時，依 IDS 結構逐根取得且不同於主碼的字碼，若第一層沒有同一筆，就進第二層，來源規則 ID 為 `alt.opt.cut.tree.root`。結構不明或含未知根時不產生，數字與特殊字形沿用 `projection::code` 的排除。台灣簡體沿用打繁出簡的轉換。

對應字沿用[一次取讀法的規則](decoder-testpilot.md#對應字讀法)。在拆分兩層前，從三區的直接讀法取一次快照。字面、其他借碼及清單外的選用讀法都不當供體。對應字多產的漢字碼也進第二層，保留 `alt.link.<來源模式>.<十進位碼位>`。打繁出簡先保留直接指定的 `native` 讀法，再合併繁中轉入的 `converted` 和簡中自形的 `self` 讀法。相同候選只列一次，各條來源分開保存。最後以輸出模式的第一層判斷選字鍵。

每個模式的同碼候選最多兩頁，每頁 10 字。`gen` 保留第一層所有列，並由第二層依既有順序補到兩層共 20 字。第一層已達 20 字時，該碼沒有第二層候選。超額候選及其全部來源一併移除，三個平台共用同一產表結果。

第二層同碼沿用通用排序，依類別、有無較長字母碼、Unihan 字頻及 Unicode 純量值排序。較長字母碼依截取前本模式兩層的候選判斷，以保留原有順序。第一層的 `order.tsv` 覆寫與權重只套用在第一層。

### 產品查詢契約

- 一般碼的完整碼查詢以模式及碼分組，先照第一層的原序列出全部候選，再依第二層的 `order` 接上該碼的候選。每層可獨立索引。排序及分頁時保留兩層的先後。
- 兩頁上限僅適用於同碼候選。同音、注音及萬用字元查詢沿用各自的查詢規則。
- 各模式分別以第一層判斷是否觸發選字，選字鍵的第 2 至 9 位也只從第一層取值。保留第一層原有字碼的優先權。按鍵依第一層判定為選字時，即使第二層可接成字根，仍先選字。第二層移除這些選字碼的全部候選。
- 判斷能否繼續接字根、前綴是否有效、智慧鍵盤是否留白及下一鍵提示時，查本模式兩層的聯集。Android 用於續接判斷的 `hasPrefix` 查兩層，`vrsf`（v r s f w l c b 八鍵）選字分支沿用第一層的判斷。
- 查碼（由字反查字碼）、推薦碼，以及同音字排序使用的最短碼，均從本模式第一層的字碼中取值。只有該字在第一層完全沒有碼時，才改用本模式第二層的字碼。

## 命令列與資料隔離

`gen`、其模組和 `order` 使用無平台 API 的 C++17，規則與模組實作放在標頭。`compare` 和測例 workload 使用 Python。下列是實作後共用的呼叫契約。

```text
gen --target TARGET --data DIR --out DIR [--inputs DIR] [--extensions FILE]
order --rows FILE --rules FILE --inputs DIR --out FILE [--overflow-rows FILE --overflow-out FILE]
python compare.py --target TARGET --rows FILE --sources FILE --out DIR [--bridge DIR | --ordered FILE]
```

- `gen` 的 `TARGET` 為 `pipeline`、`nonhan`、`full-rules`、`traditional`、`simplified`、`tw-simplified`、`japanese` 或 `release`。`pipeline` 產四模式的 S1 基線，`nonhan` 產非漢字，`full-rules` 僅產繁中通用全碼，四個模式目標各產指定模式，`release` 產全部模式。輸出目錄接收 `rows.tsv`、`sources.tsv`。除 `nonhan` 外須指定已驗證的公開輸入目錄。`--extensions` 僅供 `release` 另存擴充字。
- `release` 讀取 `--inputs` 內的 `Unihan_OtherMappings.txt` 與 `Unihan_Readings.txt` 排第二層，並額外寫出已截取的 `overflow-rows.tsv` 和 `overflow-sources.tsv`。`order` 讀三欄列、`--rules` 指定的 `order.tsv` 及同一份 Unihan 排序資料，寫第一層五欄 TSV。成對指定 `--overflow-rows`、`--overflow-out` 時，依第二層三欄列的組內順序寫出五欄檔。`gen` 和 `order` 均不接受原表參數。
- `compare` 的 `TARGET` 同 `gen`。只有這個程序從自己的環境變數 `LIUKAI_REFERENCE_TSV` 讀取固定基準。預設以三欄集合比對目標範圍，依來源分類，輸出 `report.json`、`missing.tsv`、`extra.tsv`，後兩檔與 `rows.tsv` 同格式。未能說明的缺列列為未分類欠帳，禁止靠碼長推斷用途。逐模式、逐類計數，缺少來源以輸出鍵計數。
- `--bridge` 僅供管線自驗，在獨立暫存目錄寫出補齊缺列、扣除多產的三欄 `rows.tsv`，不回寫原始生成結果或偽造來源。`--ordered` 對四模式五欄逐列比較，包含行尾缺列、多列。兩參數互斥。有效比對即使發現差異也回傳 0，差異由指標判定。格式錯誤、輸入缺失或雜湊不符回傳非零，不採計數值。
- S1 自驗依序為四模式 `gen`、`compare --bridge`、臨時列的 `order`、原始列及來源搭配 `compare --ordered`。此時只驗管線，保留各模式實際欠帳。S8 在無舊表、舊索引與待查檔的工作區完成 `gen` 和 `order`，固定輸出雜湊後才執行 `compare --ordered`，禁用補列。驗收共 71,897 列（依模式為 29,022、14,654、14,478、13,743），另用既有 A2 編譯器驗收雜湊。
- S3 的 `engine-full-rules` 獨立檢查 13 個可開關模組和全數 147 例。另由 `engine-traditional` 的比對階段對已固定的 `full-rules` 輸出呼叫 `compare --target full-rules`，在報告列出兩個比率。分母為原表中相異繁中漢字數，分子分別計單一主碼命中現行任一碼的字數、主碼或全碼備選命中現行任一碼的字數。不得以逐字答案補測例或加入簡碼。無法通過的例字逐筆交使用者裁決。

### 第二線實作的模組

共用型別在 `shared/decoder/engine/types.hpp`，命名空間為 `liukai::engine`。`Scope` 是模式與字形的集合，`Derivations` 為一列一來源的向量。主線僅從 `gen` 呼叫模組。輸入檔或格式錯誤須回報錯誤，禁止悄悄回傳空集合。

```cpp
// scope.hpp
Scope load_scope(const std::filesystem::path& scope_file);

// nonhan.hpp
Derivations generate_nonhan(const Scope& scope);

// conversion.hpp
Derivations generate_tw_simplified(const Derivations& traditional,
                                   const Derivations& simplified,
                                   const Scope& scope,
                                   const std::filesystem::path& unihan_variants);
```

`load_scope` 讀 `scope.tsv`。`generate_nonhan` 依收字範圍生成假名與注音，符號由主線統一套用字面例外。`generate_tw_simplified` 接收 S4、S5 的完整模式結果以及 `Unihan_Variants.txt`。從繁中按 `kSimplifiedVariant` 單向映射一次，多個目標逐一處理，無映射保留原字。再併入 S5 自形碼並套用 `TW_SIMPLIFIED` 範圍。最後由 `gen` 統一按三欄去重並保留來源。

## 外部輸入與 TestPilot

所有公開檔案存於 repo 外。下表路徑相對於 `LIUKAI_BENCH_DATA/inputs/`，SHA-256 依原始位元組計算。既有版本與下載位置見 [解碼器測例說明](decoder-testpilot.md)。沿用現有快取的 CJKVI 主 IDS、CHISE 擴充 IDS、繁中與日文 AnimCJK、簡中 Make Me a Hanzi。來源與授權分別查核，產品採用方式留待 S8 前裁決。

| 代號 | 相對路徑及版本 | SHA-256 |
|---|---|---|
| U | `Unihan.zip`，Unicode 17.0.0 | `f7a48b2b545acfaa77b2d607ae28747404ce02baefee16396c5d2d7a8ef34b5e` |
| I | `ids.txt`，CJKVI 86b4d16 | `bfc70a8c09f9f5616ebf0543bd6681e67314e9f7ae2307e5ae8c6f15bdc5c6a6` |
| T | `animcjk-5bcfade/graphicsZhHant.txt` | `0ef2ff93d3b9724b6bb12d2d8c805bf075e911bd0c11e69b774339808e02c7c8` |
| G | `graphics-bddc96d.txt`，Make Me a Hanzi | `a28c478b5178e98f67f510b2d52fde08a69dc664654ef43498253b9b764d46ee` |
| J | `animcjk-5bcfade/graphicsJa.txt` | `60d53220b3b09935c912a8cf1b7d3ba256af0803b7b0abb3b1bb1ba5f1c3e795` |
| X | `chise-705448f/IDS-UCS-Ext-G.txt` | `1f8f8cc7d911ccf86c196ce4de43d7e4ca03689ee83d4e3e380120eac336c64d` |
| X | `chise-705448f/IDS-UCS-Ext-H.txt` | `e239d31373777a953c755ba99ae7a502a33823bddd0fc9af4e61e3cd8f209e0c` |
| X | `chise-705448f/IDS-UCS-Ext-I.txt` | `a84694c801290033b7e3f79303c71fcdcae595afc3a47481496dc051832369d0` |
| X | `chise-705448f/IDS-UCS-Ext-J.txt` | `0910def2870d1e4cb38c4064f060de5efc48bb73fee6d5f7447657fa121fa260` |

各 workload 在執行實際量測前核對所需雜湊，僅將所需公開檔案按上表相對路徑放入乾淨的 `--inputs`。驗證 U 後將所需的 `Unihan_*.txt` 原樣解出到該目錄。取根、繁簡映射與排序各自解析所需欄位。下載、雜湊與授權查核由第二線維護。第三方整份資料、個人路徑與密鑰均不進 git。

比對基準由 `LIUKAI_REFERENCE_TSV` 指定，取自 `3dab48bcbadd9c5b1a0cb3c6f23c92ea432f54e4` 的 `windows/assets/dictionary.tsv`，SHA-256 為 `e2457a8f88fbca1f529d8350f25cdd9d1ef2542d287c7c09f76d60d943f73261`。A2 只核對新產物 SHA-256 `3f1de18e3e25524d14e71602272f21d95a039af905664f571647283415b07e6a`。原表替換後仍使用固定基準。

每個 case ID 為 `decoder-` 加上 action，對應將 `-` 換成 `_` 的同名 Python 檔。`CXX` 指向 C++17 編譯器，預設 `g++`。編譯案另需 `ANDROID_HOME/ndk/27.0.12077973`。X 供 S8 的擴充字另檔輸出。

| action | 公開檔 | 允許轉交原表給 compare | 擁有者 |
|---|---|---|---|
| `engine-pipeline` | U、I | 是 | 第二線 |
| `engine-compile` | 無 | 否 | 第二線 |
| `engine-nonhan` | 無 | 是 | 第二線 |
| `engine-full-rules` | U、I、T | 否 | 主線 |
| `engine-traditional` | U、I、T | 是 | 主線 |
| `engine-simplified` | U、I、G | 是 | 主線 |
| `engine-tw-simplified` | U、I、T、G | 是 | 第二線 |
| `engine-japanese` | U、I、J | 是 | 主線 |
| `engine-release` | U、I、T、G、J、X | 是 | 第二線 |

`run.py` 在載入新 workload 前從環境移除原表變數。無比對的入口為 `run(tmp, output)`，其餘為 `run(tmp, output, *, reference)`。`reference` 路徑只能在呼叫 `compare` 時放進該子程序的專屬環境，禁止傳給 `gen`、`order` 或寫入報告。每案在 `tmp` 建立隔離工作目錄，只保留報告至 `output`，回傳 YAML 列出的全部整數指標。步驟 0 只檢查輸入檔存在與分派，骨架不讀原表。`reference_free` 須由各階段驗證實際產表環境後才可設為 1。

每個階段先保留有效紅燈報告，再實作和重跑。有效紅燈須有真實指標不符或原因已確認的預期編譯失敗。骨架 `-1`、缺環境、逾時或缺指標均不採計。`engine-compile` 用兩種編譯器各自建置呼叫規則的探針、`gen.cpp` 和 `order.cpp`，各平台須全數通過才算通過。步驟 0 不改 CI。

## 步驟 0 後的檔案擁有權

每個檔案由一條線維護。下表的引擎路徑相對於 `shared/decoder/engine/`，workload 路徑相對於 `testpilot/workloads/decoder/`。

| 擁有者 | 檔案或目錄 | 責任 |
|---|---|---|
| 主線（凍結） | `types.hpp`、`docs/decoder-engine-interfaces.md`、`testpilot/liu_kai_testpilot/decoder.py`、`testpilot/tests/test_decoder.py`、workload 的 `run.py` | 變動前先協調，指定單一修改者 |
| 主線 | `gen.cpp`、規則標頭、`data/roots*`、`data/components*`、既有 `shared/decoder/{formula,primary,terminal}.hpp` | 產表、取根、筆跡重採樣、規則、字根與部件，整合下列模組 |
| 主線 | `rules.py`、上表主線四個 workload、`testpilot/tests/test_engine_main_*.py`、`docs/decoder-testpilot.md`與主線的 changelog fragment（已彙整進 `CHANGELOG.md` 0.2.0） | S3、S4、S5、S7 與整合驗證 |
| 第二線 | `scope.hpp`、`nonhan.hpp`、`conversion.hpp`、`order.cpp`、`compare.py` | 三個模組的實作、排序與比對。凍結的函式簽名變動前須協調 |
| 第二線 | `data/{scope,shortcuts,literal,exclude,order}.tsv` | 四模式收字、例外與排序資料。例外由主線提案、使用者簽核後才寫入 |
| 第二線 | `testpilot/liu_kai_testpilot/decoder_cases/decoder-engine-*.yaml`、上表第二線五個 workload、`testpilot/tests/test_engine_second_*.py` | S1 管線與編譯、S2、S6、S8。只有使用者裁決後才能改期望值 |
| 第二線 | 外部資料下載與查核工具、編譯案的 CI 設定、`docs/decoder-engine-second-*.md`與第二線的 changelog fragment（已彙整進 `CHANGELOG.md` 0.2.0） | 公開資料、授權、工具鏈與驗收文件 |

兩條線各用自己的 worktree、TestPilot 虛擬環境與報告目錄，先核對外掛及 workload 來源。共用資料只讀。S1 由主線交付 `gen`、第二線交付 `order` 和 `compare`。S6 由第二線先以合成資料測試，再用 S4、S5 成果共同驗收。S8 由第二線驗收，缺陷交還該檔擁有者。產品啟用、平台整合與刪除舊表均在本步驟範圍之外。

## 規則差異報告

`rule_report.py` 提供純函式 `build_report(rows, sources, exclude)`，輸入第一層 `rows.tsv`、`sources.tsv` 與 `data/exclude.tsv` 的內容，回傳 UTF-8、LF、無 BOM 的報告位元組。第一層有列沒有來源、區段未知或欄名不符時拋出 `ValueError`。`build_product_index.py` 產表後以此比對 `shared/decoder/rule-report.tsv`，過期時失敗且不寫出 a2；加上 `--update-report` 才改寫該檔。分類口徑與欄位見[規則差異報告](decoder-testpilot.md#規則差異報告)。
