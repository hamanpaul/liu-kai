# liu-kai

嘸．改提供 Android 螢幕鍵盤與 Windows x64 輸入法。跨平台功能在此 repo 的同一張 issue 討論，兩端各自建置、驗收及升版。

| 平台 | 來源目標版本 | 使用說明 |
| --- | --- | --- |
| Android 11 以上 | [Android 0.2.0 APK](https://github.com/hamanpaul/liu-kai/releases/tag/android-v0.2.0) | 下方的 Android 安裝與操作說明 |
| Windows x64 | [Windows 0.2.1 安裝程式與免安裝版](https://github.com/hamanpaul/liu-kai/releases/tag/windows-v0.2.1) | [安裝、升級與卸載](windows/README.md)、[免安裝版](windows/README.md#免安裝版) |

本表隨發行 PR 更新來源目標，成品是否已公開以對應 Release 為準。每個平台的安裝檔、SHA-256、版本與來源可從發行頁查到。[版本對照](RELEASES.md) · [原 Windows issue、PR 與版本索引](docs/windows-history.md)

設計與里程碑見 [`docs/plan.md`](docs/plan.md)。

## Install

開發環境需求：JDK 17、Android SDK（platform 35、build-tools 35.0.0）。

```bash
export ANDROID_HOME=~/Android/Sdk
./gradlew assembleDebug
```

產出的 APK 位於 `app/build/outputs/apk/debug/`。安裝到裝置或模擬器後，於系統「螢幕鍵盤」設定中啟用 liu-kai。

內建字表：建置時若本機有使用者自建字表（預設 `~/prj_pri/liu-kai-data/`，可用 `-Pliukai.tableDir=<目錄>` 或環境變數 `LIU_KAI_DATA` 指定），會以 `liu-kai-cli bundle` 編譯後內建進 APK，裝好第一次使用就能打中文；沒有字表時（例如 CI）不內建，需在設定頁匯入。設定頁可匯入其他字表覆蓋，「清除字表」會改回內建字表。

正式版 APK 附在對應的 Android GitHub Release；開發中的測試 APK 放在 `test-apks` 分支，下載連結、SHA-256 與來源提交見該分支的 APKS.md。需要 Android 11 以上。

## Usage

1. 開啟 liu-kai 設定頁，依引導啟用並切換輸入法。
2. 在設定頁「匯入字表」同時選擇 `liu_ibus_final.txt` 與 `lime_liu7.txt`；匯入後會顯示各區段筆數與來源雜湊。
3. 在任何輸入欄位以嘸蝦米字碼輸入；空白上屏首選，點選候選列可直接上屏。

中文一般組字時，按 Android 的 En 或單按實體 Shift 切到英文，會先送出已輸入的字根。例如打 `ab` 後切換，接著打 `c`，欄位會得到 `abc`。Android 按 ?123 進入符號頁也會先送出字根。同音及注音查詢會取消，Android 從長按清單選標點也仍會取消未完成組字。

支援的匯入組合：`liu_ibus_final.txt`＋`lime_liu7.txt`（以後者切分區段、沿用前者頻率）、單一 CIN／LIME 多區段檔、或 `liu-kai-cli convert` 產生的中性 TSV。只有 IBus 檔時無法切分區段，會拒絕匯入。

輸入操作（實體鍵盤）：字碼後按空白上屏首選（空碼時直接出空白）；數字鍵選目前頁候選（0 為預設字，1–9 為其後候選）；字碼後加 `v`／`r`／`s`／`f` 選標籤 1～4 的候選（「字碼＋鍵」本身是字碼時當字根）；`=`／`-` 翻頁；Enter 送出字碼字母、Esc 清除組字；組字中按到標點等非字根鍵、數字超出候選數、打滿四碼後再打字根，都是組字失敗：清除組字、不出字，輸入畫面以紅框提示；`*` 為萬用字元（零到多個字根）；組字後按 `` ` `` 查首選的讀音與同音字；單按 Shift 切換中英，Shift＋字母直接輸出大寫；假名不需切換模式，直接打羅馬拼音加 `,` 為平假名、加 `.` 為片假名（例如 `ka,` → か、`ka.` → カ）。

只知道讀音時，中文模式下先按「同音」，再按同一格的「注音」。例如要查「蝦」，在注音鍵盤輸入「ㄒㄧㄚ」後按空白列出候選，再點「蝦」。輸入框會收到「蝦」，候選列顯示它的嘸蝦米碼，鍵盤也會回到 A–Z，可以接著打字根。候選取自目前字表，按每個字的主要讀音查詢。

一聲用空白確認，二、三、四聲按聲調鍵確認，輕聲輸入 `˙` 後再按空白。列出候選後，可橫滑候選列再點字、按數字選字，或再按一次空白選當頁首字。Backspace 回去改讀音，Esc 或 Enter 結束這次注音查詢。外接實體鍵盤並隱藏軟鍵時，可從候選列按「同音」、「注音」，再用標準注音鍵位輸入；候選清單可用 `-`／`=` 或 PageUp／PageDown 翻頁。

螢幕鍵盤照使用者手機上的官方非 PRO「嘸蝦米輸入法」2.6.8 的配置、外觀與行為（預設為使用者手機的「經典灰＋顯示按鍵＋直式鍵盤高度高」，尺寸在設定頁選）：
- 中文模式：鍵帽大寫，字碼以大寫顯示在輸入欄（例如 SA）；Shift 位置是「同音」鍵（按同音、打字碼、選字後列出該字的同音字；從同音字上屏後候選列顯示該字的字碼）；中英鍵顯示 En；空白鍵標示「◂ 嘸 ▸」，左右滑動依序切換語言模式 嘸（繁中）／无（簡體）／台（打繁出簡）／日（日文漢字與假名），會記住上次的選擇；輸入欄有文字時空白鍵的 ⎵ 改為橘色底線；Enter 顯示 ↵；「.'[]」鍵點按為字根「.」、長按彈出常用標點；長按「,」彈出 ⚙（開啟設定）與 🎤（語音輸入）。
- 英文模式：鍵帽小寫；最下排為 中 ?123 🎤 空白 . Enter（Enter 依欄位顯示 Next、Search…）；Shift 按一次單次大寫、再按一次大寫鎖定；a／s／c／n 長按彈出重音字母；長按「.」彈出常用標點；欄位開頭與句號後自動大寫。
- ?123 層與 ALT 層：中文模式（含組字／選字）一律暫時切到英數直接輸入；已按的字根與按 En 一樣先直接輸出，同音、注音與萬用字元查詢則取消。SYMBOLS／ALT 往返不切模式，離開後恢復中文；原英文維持英文。符號鍵直接輸出 `*` 與反引號等字元，中文字母層的長按彈出標點不變。
- 組字中「智慧鍵盤」把不能接的字根鍵、「,」「.'[]」與同音鍵留白（不顯示標籤，短按沒有反應）；唯獨空白右側「.'[]」仍可長按開既有常用標點清單。只開啟／收起不動組字；選取清單標點會取消未完成組字、直接輸出並保持中文，其他留白鍵的長按行為不變。
- 候選列：橘色候選、預設字（空白上屏的字）粗體、候選之間以灰線分隔（照官方橫式畫面；官方直式畫面不顯示候選列是官方的問題，liu-kai 直式、橫式都顯示）；橫式為全螢幕編輯區＋候選列＋鍵盤，與官方相同。
- 按住按鍵顯示放大預覽（空白鍵、Enter、🎤 也有）；在 ?123／ALT 層打符號後按空白或 Enter 自動回字母層；第一排字母長按輸入數字（組字中即選字）。
- 連鍵輸入（下一鍵在前一鍵放開前按下）採就地更新按鍵內容，換配置延到手指全部放開。40／80 毫秒的極快中文多指輸入仍有[已知偶發問題](https://github.com/hamanpaul/liu-kai/issues/22)。
- 🎤 切換到系統的語音輸入（需先在系統設定啟用，例如 Google 語音輸入）；位置依設定「語音輸入」：於主鍵盤（英文字母層）、於符號鍵盤（英文 ?123 層）或關閉。

App 圖示為使用者設計的「嘸＋改」logo（黑底橘圈，自適應圖示）。

設定頁（照官方）：
- 「加字加詞」：自訂拆碼與字詞（拆碼可用英文字母、數字、「,」「.」，第一碼不可為數字），可新增、編輯、刪除、上移下移、匯入與匯出 TSV；按「儲存」後，下一次開始輸入時生效，自訂字詞排在同碼候選前面。
- 「嘸蝦米鍵盤設定」（項目、順序與文字照官方非 PRO）：按鍵時震動、按鍵時播放音效、按鍵時顯示彈出式視窗、自動返回字元輸入模式、顯示退出鍵盤鍵、語音輸入；英文輸入設定（自動大寫）；中文輸入設定（智慧鍵盤）；鍵盤配置設定（直式／橫式的鍵盤高度與鍵大小各五段、檢視鍵盤）；關於。尺寸取自官方實測（非 PRO 2.6.8 與 PRO 3.0.9 相同）。
- 「其他設定」：官方 PRO 的鍵盤主題（質感白、沉勁黑、經典灰、魅力紅、奇想綠、星空藍、甜蜜紫、櫻花粉、靜謐黃、濃可可）、顯示按鍵、閒置時顯示常用標點（沒有組字時候選列顯示 ! ? , " : ( ) - 與麥克風），使用者 2026-09-28 決定保留為選用設定，預設照非 PRO。
- 官方的英文拼字建議、自動完成、輕觸修正與關聯字詞不提供（使用者 2026-09-27、09-28 裁決）；HTC Desire Z 切換鍵是舊機型實體鍵的支援，不適用；官方 PRO 的數字列與空白鍵滑動移游標已移除（使用者 2026-09-28 裁決）。

完整 JVM 預檢請在 Linux 或 WSL 2 的 Linux 檔案系統執行，參見 [Doctor 的測試環境與重跑方式](docs/doctor-validation.md#ci-與本機單元測試)。

```bash
./gradlew :core:check :cli:check                 # JVM 單元測試＋JaCoCo 100%（行＋分支）門檻
(cd testpilot && .venv/bin/python -m pytest)     # TestPilot plugin 單元測試＋100% 門檻
scripts/emulator-e2e.sh                          # 模擬器端對端：TestPilot 案例、報告、app 覆蓋率 100% 門檻
scripts/emulator-e2e.sh --case hw-wildcard       # 只跑指定案例
testpilot/.venv/bin/liu-kai-diff --official <IME id>   # 與官方嘸蝦米對照（模擬器需先安裝官方輸入法；報告逐項標示是否符合使用者確認的行為）
./gradlew :cli:run --args="stats <liu_ibus_final.txt> <lime_liu7.txt>"   # 桌機核對字表區段統計
```

### Doctor Mode（Android／Windows）

Doctor 在使用者開啟後，把不含輸入文字的診斷保存在本機；可標記問題時間、預覽固定內容的 ZIP、儲存及清除。
原始紀錄最多 32 MiB、最長 7 天，容量先滿時會提早淘汰。停用會保留已落盤資料，清除才會刪除紀錄與待確認的匯出。
敏感及未知欄位只保留健康狀態與生命週期，不產生逐鍵事件。判定依應用程式提供的欄位資訊，無法辨識未宣告的密碼提示。
Android 不要求網路權限；Debug `TouchDiagnostics` 的按鍵與座標資料仍只供原測試，不進 Doctor。
Android 開發候選在有對應診斷的儲存／收集或文字提交錯誤後提供本機回報：先確認固定的摘要、版本、檔名、大小與 SHA，再另存包含完整原 Doctor ZIP 的回報包。沒有登入、上傳或 GitHub 建單；操作與限制見 [本機回報](docs/local-error-report.md)。
Android 效能診斷的獨立 ZIP、程序資源、保存限制與具名裝置測試見 [輸入效能診斷](docs/input-performance-diagnosis.md)；該頁另列尚待完成的 release 基準與驗收。

Android 與 Windows 的 0.1.1 已分別正式發布，下載入口見 [發行版本](RELEASES.md)。Windows 從右下角圖示的右鍵選單開啟版本、Doctor 路徑及設定。
Android 測試來源與重跑方式見 [Doctor 驗證](docs/doctor-validation.md)；Windows 的成品雜湊、本機宿主與安裝／卸載範圍見 [Windows 驗證紀錄](windows/VALIDATION.md)。一小時穩定性與八小時非阻擋觀測分開記錄，不將未完成的長跑寫成通過。
操作、匯出與保存範圍見 [Doctor 使用說明](docs/doctor.md)。

Android 開發候選另提供「輸入分析」設定頁，預設關閉、獨立取得同意後，保存明確確認的錯字配對及一般欄位的引擎拒絕／查無匹配事實。可檢視次數、編輯分類、刪除、停止保存或清除並撤回同意；停止後仍可管理既有資料。「未分類」的錯字配對會顯示推測原因（例如少按一鍵、空白鍵按太早、同音），查無匹配的字碼會列出最多五個可能想打的字；兩者都標明「推測」，只在頁面上用本機字表即時計算，不儲存、不匯出，也不影響分類與候選。TSV 先完整預覽，再由使用者選擇位置儲存，內容保留原字元與空格。敏感及未知欄位不收集，此資料獨立於 Doctor。尚未發布，已測範圍與未過 gates 見 [分析驗證紀錄](docs/input-analysis-validation.md)。

兩個外掛都使用 TestPilot Core 1.0.0。共用解碼器實驗使用 `liu_kai_decoder`，涵蓋 B3 盲測、候選與順序、速度、Windows 記憶體及 Android JNI。安裝、執行及發版條件見[共用引擎測例](docs/decoder-testpilot.md)。

Android 端對端測試由 `liu_kai` 執行。案例位於 `testpilot/liu_kai_testpilot/cases/*.yaml`，以 adb 驅動模擬器上的 liu-kai 與 testhost，報告輸出到 `testpilot/reports/<時間>/report.{md,json}`。測試環境設定見 `testpilot/liu_kai_testpilot/testbed.yaml.example`（`scripts/emulator-e2e.sh` 會依此範本自動產生實際使用的設定檔）。`real-*` 案例需要 `~/prj_pri/liu-kai-data/` 內的真實字表。

Thala 派工的出貨檢查定義在 `.thala/gates/integration.json`，執行 pytest 子集與 Gradle 檢查。它不含模擬器、Windows 建置和另開 Python 的測試，這些仍以 GitHub CI 與發版驗收為準。

`liu-kai-cli` 指令說明：

```text
liu-kai-cli <command> [options]

commands:
  stats   <file>...                         匯入字表並印出各區段統計（不寫檔）
  convert <file>... --out <tsv>             匯入字表並輸出中性 TSV（請寫到 repo 外）
  bundle  <file>... --out <liutable>        匯入字表並輸出 app 直接載入的二進位字表（建置時內建進 APK）
  gen-readings --unihan <Unihan_Readings.txt> [--grades <Unihan_DictionaryLikeData.txt>] --out <readings.tsv>
                                            由 Unihan kMandarin 產生注音讀音表（可附 kGradeLevel 常用度）
```

## Version

根層 `VERSION` 記錄整合批次；Android 與 Windows 的產品版號分別以 `app/VERSION`、`windows/VERSION` 為準。版本、標籤及安裝序號對照見 [RELEASES.md](RELEASES.md)。變更記錄以 `changelog.d/` fragment 累積，release 時彙整進 `CHANGELOG.md`。
