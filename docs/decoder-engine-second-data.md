# 共用拆字引擎外部資料授權查核

查核以 [`decoder.py` 的 `ENGINE_INPUTS`](../testpilot/liu_kai_testpilot/decoder.py)、[雙線介面契約](decoder-engine-interfaces.md) 與[產品的固定公開輸入清單](../shared/decoder/engine/public-inputs.json) 為範圍。下列 SHA-256 皆以本機快取的原始位元組重算。公開散布欄記錄上游條款允許的範圍。

## 產品散布裁決（2026-12-31）

- 上游整份資料與生成字表均不提交至 Git。發行建置取得固定版本的公開原檔並核對 SHA-256，快取命中時也重驗雜湊。
- 第一層與 repo 已公開的字表相同。改由引擎生成第一層不增加新的散布內容。
- 第二層產表時參考上游的拆字與筆畫資料，成品不含這些資料的內容。`overflow.a2` 每筆只記錄字碼、Unicode 碼位與順序，字頻欄位固定為 0，未收錄 IDS 拆字式或筆畫路徑。引擎未使用上游程式碼。Windows 安裝檔與 Android APK 均隨附 CHISE／CJKVI（GPL-2.0-or-later）、Arphic Public License、Unicode License 的來源聲明、致謝與授權全文，並列出發行 commit 和固定輸入。兩端封裝時由 [build_notices.py](../shared/decoder/engine/build_notices.py) 產生同一份聲明。
- 擴充字檔不進產品。
- 專案程式碼授權（根目錄 `LICENSE`）在本次裁決範圍之外，待使用者決定。

這是專案判斷，不是法律意見。以下各項未查核事項仍保留。

## 公開輸入與原檔散布

TestPilot 的路徑相對於 `LIUKAI_BENCH_DATA/inputs/`。產品建置把 U、I、T、G、J 放入指令指定的公開快取。X 用於擴充字驗收。

| 代號 | 檔案與來源版本 | SHA-256 | 原檔隨公開 repo 散布 |
|---|---|---|---|
| U | [`Unihan.zip`，Unicode 17.0.0](https://www.unicode.org/Public/17.0.0/ucd/Unihan.zip) | `f7a48b2b545acfaa77b2d607ae28747404ce02baefee16396c5d2d7a8ef34b5e` | 可以，附 Unicode License v3 的著作權及許可聲明。 |
| I | [`ids.txt`，CJKVI `86b4d16`](https://github.com/cjkvi/cjkvi-ids/blob/86b4d16159f0079437870408f0ca186e529015db/ids.txt) | `bfc70a8c09f9f5616ebf0543bd6681e67314e9f7ae2307e5ae8c6f15bdc5c6a6` | 專案明示此檔沿用 CHISE 條款。依 GPL 保留聲明、附授權全文，依散布形式提供對應來源。 |
| T | [`animcjk-5bcfade/graphicsZhHant.txt`](https://github.com/parsimonhi/animCJK/blob/5bcfadee2ecdea8f87bea22fef6985017b116191/graphicsZhHant.txt) | `0ef2ff93d3b9724b6bb12d2d8c805bf075e911bd0c11e69b774339808e02c7c8` | 可以，附原樣的 Arphic Public License 並保留上游聲明。 |
| G | [`graphics-bddc96d.txt`，Make Me a Hanzi 的 `graphics.txt`](https://github.com/skishore/makemeahanzi/blob/bddc96d41bef78427ed0e034e9f7e31d71fd1b92/graphics.txt) | `a28c478b5178e98f67f510b2d52fde08a69dc664654ef43498253b9b764d46ee` | 可以，附原樣的 Arphic Public License 並保留上游聲明。 |
| J | [`animcjk-5bcfade/graphicsJa.txt`](https://github.com/parsimonhi/animCJK/blob/5bcfadee2ecdea8f87bea22fef6985017b116191/graphicsJa.txt) | `60d53220b3b09935c912a8cf1b7d3ba256af0803b7b0abb3b1bb1ba5f1c3e795` | 可以，附原樣的 Arphic Public License 並保留上游聲明。 |
| X | [`chise-705448f/IDS-UCS-Ext-G.txt`](https://github.com/chise/ids/blob/705448fa48702f98de8a23bd69349028270c9814/IDS-UCS-Ext-G.txt) | `1f8f8cc7d911ccf86c196ce4de43d7e4ca03689ee83d4e3e380120eac336c64d` | CHISE 套件聲明 GPL-2.0-or-later，依 GPL 保留聲明、附授權全文，依散布形式提供對應來源。 |
| X | [`chise-705448f/IDS-UCS-Ext-H.txt`](https://github.com/chise/ids/blob/705448fa48702f98de8a23bd69349028270c9814/IDS-UCS-Ext-H.txt) | `e239d31373777a953c755ba99ae7a502a33823bddd0fc9af4e61e3cd8f209e0c` | 同上。 |
| X | [`chise-705448f/IDS-UCS-Ext-I.txt`](https://github.com/chise/ids/blob/705448fa48702f98de8a23bd69349028270c9814/IDS-UCS-Ext-I.txt) | `a84694c801290033b7e3f79303c71fcdcae595afc3a47481496dc051832369d0` | 同上。 |
| X | [`chise-705448f/IDS-UCS-Ext-J.txt`](https://github.com/chise/ids/blob/705448fa48702f98de8a23bd69349028270c9814/IDS-UCS-Ext-J.txt) | `0910def2870d1e4cb38c4064f060de5efc48bb73fee6d5f7447657fa121fa260` | 同上。 |

| U 的解壓檔 | 實際用途 | SHA-256 |
|---|---|---|
| `Unihan_IRGSources.txt` | 繁中全碼讀取 `kTotalStrokes`。 | `d1c817dd7db84295dab0643c277d97c2fa742c245f8824e6736c2a0935095325` |
| `Unihan_OtherMappings.txt` | `order` 讀取 `kBigFive` 判斷候選類別。 | `4fabda168d04a5ac360809a8bfa377fe54e04fbc069ba67cacad4df03d691fa0` |
| `Unihan_Readings.txt` | `order` 將 `kHanyuPinlu` 次數加總作為排序依據。正式及地區產表以 `kMandarin` 驗證核准的音縮鍵。 | `575e69c9ad85a4737a889a4f94cbd987042a90a1a6cc16dd3f4ed995c715b17c` |
| `Unihan_Variants.txt` | S1 解壓但未交給規則解析。S6 轉換模組讀取 `kSimplifiedVariant`，目前以合成資料驗收，另驗過正式檔可解析。 | `3f23cd71872633f3350875d25bd388e83b60fa71807634c9a600ec26f38a68ab` |

## 生成字表的義務

- **Unihan** 的檔頭連向 Unicode 使用條款，Unicode 17.0.0 的 UCD 說明確認該目錄是正式資料。Unicode License v3 允許使用、修改、合併和散布。若字表保留或改編 Unicode 資料，須將著作權及許可聲明隨字表或配套文件散布。僅在計算時使用筆畫數、類別與字頻，最終字表對這些欄位的保留程度須在正式產物確認。打繁出簡使用的對應關係應在發行聲明標示。 [UCD 17.0.0 說明](https://www.unicode.org/Public/17.0.0/ucd/ReadMe.txt) · [Unicode 使用條款](https://www.unicode.org/copyright.html) · [Unicode License v3](https://www.unicode.org/license.txt)
- **CJKVI／CHISE** 的 IDS 拆字資料受上游條款約束。CJKVI 固定版 README 對 `ids.txt` 指向 CHISE。CHISE 固定版的套件聲明是 GPL 第 2 版或更新版，並說明部分 `IDS-UCS*` 資料源自 CDP。CDP 的逐筆來源與額外權利屬未查核。GPL 第 2 版第 0 節規定，程式輸出僅在內容本身構成基於原作的作品時受 GPL 約束。該授權也涵蓋依 GPL 發布的非程式作品，重製或改編 IDS 受保護的內容後散布，仍須依選用的 GPL 版本提供對應來源與授權。 [CJKVI 固定版 README](https://github.com/cjkvi/cjkvi-ids/tree/86b4d16159f0079437870408f0ca186e529015db#licenses) · [CHISE 固定版 README](https://github.com/chise/ids/blob/705448fa48702f98de8a23bd69349028270c9814/README.md#license) · [GPL 第 2 版](https://www.gnu.org/licenses/old-licenses/gpl-2.0.html)
- **AnimCJK／Make Me a Hanzi** 的三份筆畫檔皆由各自固定版的 `COPYING` 指定 Arphic Public License。Arphic 條款將字形修改及格式轉換納入衍生字型。散布受其約束的修改版須保留授權、在每份修改檔顯著標明修改內容與時間，並提供適用同條款的完整修改版。產表時參考筆畫中線與幾何資料，第二層成品只收錄推算出的字碼及排序所需資料，未收錄上游筆畫路徑或字形。 [AnimCJK 固定版 COPYING](https://github.com/parsimonhi/animCJK/blob/5bcfadee2ecdea8f87bea22fef6985017b116191/licenses/COPYING.txt) · [Arphic Public License](https://github.com/parsimonhi/animCJK/blob/5bcfadee2ecdea8f87bea22fef6985017b116191/licenses/APL/english/ARPHICPL.TXT) · [Make Me a Hanzi 固定版 COPYING](https://github.com/skishore/makemeahanzi/blob/bddc96d41bef78427ed0e034e9f7e31d71fd1b92/COPYING)

台灣《著作權法》第 10-1 條的保護範圍限於著作的表達，概念、原理及操作方法不在此範圍內。自由軟體基金會的 GPL FAQ 說明，程式把輸入轉成另一種形式時，輸出沿用輸入的著作權狀態。本專案的解讀是，成品只有推算出的字碼，沒有保留 IDS 的內容，因此不沿用其著作權狀態。FAQ 並未明文列出這種情況，這項解讀仍未確定。目前也未找到直接處理此類字碼資料的判例。 [著作權法第 10-1 條](https://law.moj.gov.tw/LawClass/LawSingle.aspx?pcode=J0070017&flno=10.1) · [GPL FAQ](https://www.gnu.org/licenses/gpl-faq.html#GPLOutput)

## 工作程式讀取的資料

| 工作程式 | `ENGINE_INPUTS` | 此版實際讀取 |
|---|---|---|
| `engine-pipeline` | U、I | 核對雜湊後複製 IDS 並解壓 U 的 OtherMappings、Readings、Variants 三檔。S1 產表讀 IDS 及本庫 `scope.tsv`、`roots.tsv`、`literal.tsv`，會探查 `exclude.tsv`。它會暫存 `components.tsv`，S1 不解析該檔。排序讀前兩份 Unihan 解壓檔、`order.tsv` 及補差後的候選列。兩次 `compare` 讀固定基準與生成列、來源或排序成品。 |
| `engine-compile` | 無 | MinGW GCC 和 Android NDK clang 各自編譯並連結合成探針、`gen.cpp` 和 `order.cpp`。`compile-report.json` 依平台與檔名記錄結束碼及編譯器診斷。 |
| `engine-nonhan` | 無 | 產表讀本庫 `scope.tsv`、`literal.tsv`、`exclude.tsv`。比對讀固定基準與生成列及來源。 |
| `engine-full-rules` | U、I、T | 讀 U 的 IRGSources、I 的 IDS、T 的筆畫中線，以及本庫 `scope.tsv`、`roots.tsv` 和 `components.tsv`。比對讀 147 個固定例字及生成列與來源，並讀 `components.tsv` 核計共用次數。工作程式另外暫存 `roots_numerals.inc`。 |
| `engine-traditional`、`engine-simplified`、`engine-tw-simplified`、`engine-japanese` | 各案例的 `ENGINE_INPUTS` | 產表使用對應地區的筆畫輸入。涉及對應字讀法與復原規則時，另載入三區共用的讀法來源。各案例再與固定基準比對。 |
| `engine-release` | U、I、T、G、J、X | 產出第一層、第二層與擴充字驗收用字表。固定基準供後續比較，X 只用於擴充字。 |
| 產品索引 | U、I、T、G、J | 讀取核對過的公開輸入與 repo 規則，生成並排序四模式第一層，再編成 A2。 |

本庫規則資料以 [`shared/decoder/engine/data/`](../shared/decoder/engine/data) 的 Git 版本為準。根與共用部件承接既有規則，收字範圍、順位覆寫及本批符號例外取自固定基準。外部資料的授權與這些基準衍生檔的散布權須各自查核。

- **固定基準**是提交 `3dab48bcbadd9c5b1a0cb3c6f23c92ea432f54e4` 的 `windows/assets/dictionary.tsv`，SHA-256 為 `e2457a8f88fbca1f529d8350f25cdd9d1ef2542d287c7c09f76d60d943f73261`。Windows 說明指向 R60 套件。隨附聲明只列讀音資料的 Unihan 授權，固定基準本身的原始權利人、原表公開散布權及基於原表重建的字表授權均未查核。使用者對 5,398 筆例外的簽核是專案決策。 [固定基準](https://github.com/hamanpaul/liu-kai/blob/3dab48bcbadd9c5b1a0cb3c6f23c92ea432f54e4/windows/assets/dictionary.tsv) · [Windows 資料來源](../windows/README.md) · [隨附授權聲明](../windows/assets/THIRD_PARTY_NOTICES.md)
- **147 個例字**由本庫 `rules.py` 的 `LESSONS` 選出 `structure_contract.py` 的八組資料，固定 SHA-256 為 `a7ecbe254740469670959b7b799ea7a4f8862d7dacfa4ae1c7add9281e3c3a7c`。外部參照見行易公開教材及本庫歷次測例紀錄。教材或完整例字集合的再散布許可未查核。此集合只用來驗證產物。 [測例說明](decoder-testpilot.md#共用引擎的繁中全碼測例) · [行易字根教材](https://boshiamy.com/tutorial_beginner.php?page=2) · [行易規則教材](https://boshiamy.com/tutorial_beginner.php?page=4)

## 固定基準已知疑點

- 注音「ㄗ」在簡中與打繁出簡可用 `,p`、`,pi` 輸入，繁中收 `,z`，簡中與打繁出簡未收 `,z`。這組差異疑似舊表錯誤，共涉及 6 列。第二批簽核依固定基準保留此差異。
