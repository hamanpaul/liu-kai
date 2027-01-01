# 版本紀錄

## 雙平台版本

整合後兩端各自從 **0.1.0** 起算，首版來自同一個合併提交。後續獨立遞增，例如 Android 可到 `0.1.1`，Windows 可到 `0.1.12`。下載時以平台前綴辨認新發行線。歷史 Android `v0.1.0` 和 Windows `r70` 等資產保留在原網址。

| 平台 | 正式版、標籤與來源 | 下載檔 | 系統升級身分 |
| --- | --- | --- | --- |
| Android | [android-v0.2.0](https://github.com/hamanpaul/liu-kai/releases/tag/android-v0.2.0) | `liu-kai-android-0.2.0.apk` | `com.hamanpaul.liukai`，versionName 0.2.0、versionCode 8；保留相容簽章 |
| Windows x64 | [windows-v0.2.1](https://github.com/hamanpaul/liu-kai/releases/tag/windows-v0.2.1) | `liu-kai-windows-0.2.1-x64-setup.exe`、免安裝版 `liu-kai-windows-0.2.1-x64-portable.zip` | MSI／Burn 70.2.3；沿用原 MSI 與 Bundle 的 UpgradeCode。免安裝版不註冊到系統 |

本表隨發行 PR 更新為目前來源的目標版本，成品是否已公開以對應 GitHub Release 為準。Android 公開版號在 [app/VERSION](app/VERSION)，Android 內部安裝序號在 [app/VERSION_CODE](app/VERSION_CODE)，每個正式版須大於所有已分發 APK 的安裝序號。Windows 公開版號在 [windows/VERSION](windows/VERSION)，安裝版號的換算與驗證見 [Windows 發行說明](windows/RELEASE_FLOW.md)。根層 [VERSION](VERSION) 和無平台前綴的 annotated tag 是 paulsha-conventions 的整合批次，本次為 `v0.2.1`；兩個產品各自使用自己的 lightweight tag 和 GitHub Release。

### Android 0.1.1

批次 `0.1.3` 先交付 Android Doctor 與標點輸入修正；該批次沒有升級 Windows。後續 Windows Doctor 的交付見下節，雙端驗收結果共用[同一議題](https://github.com/hamanpaul/liu-kai/issues/11)。

### Android 0.1.2

批次 `0.1.6` 已正式發布 [Android 0.1.2](https://github.com/hamanpaul/liu-kai/releases/tag/android-v0.1.2)：修正快打按鍵生命週期，新增匿名效能診斷、獨立同意的本機輸入分析，以及錯誤後固定預覽／另存完整診斷的本機回報。沒有登入、網路上傳或 GitHub 建單；該批 Windows 維持 `0.1.2`。使用者於 2026-11-30 接受[具名驗收範圍及限制](docs/android-coverage-acceptance-20261130.md)：原始行覆蓋率 97.69%、分支 87.85%，100% gate 仍為 FAIL，沒有降低門檻或宣稱全覆蓋。公開成品的來源與雜湊見對應 Release；功能紀錄分別見[效能](docs/input-performance-validation.md)、[分析](docs/input-analysis-validation.md)及[本機回報](docs/local-error-report-validation.md)。

### Windows 0.1.1

批次 `0.1.4` 已正式發布 [Windows Doctor 0.1.1](https://github.com/hamanpaul/liu-kai/releases/tag/windows-v0.1.1)，來源為 `a3f2c65cea6db99e1a4cf3e7e468d6296621296f`；Android 維持已發布的 `0.1.1`，沒有重新封裝或移動其標籤。Windows 同一成品已完成沙盒安裝／卸載、本機 R70 升級、Search／Store、Terminal／WSL 與實體 Shift 驗證，範圍及限制見 [Windows 驗證紀錄](windows/VALIDATION.md)。三個公開附件已下載核對；後續文件提交不改變已驗收安裝檔的來源及標籤。

### Windows 0.1.2

批次 `0.1.5` 的目標版本，補齊繁中安裝提示與字形、顯示原生 MSI 作業，並透過官方 WiX BAFunctions 在 Detect 前拒絕同時啟動的新安裝器。MSI 仍負責全部檔案與註冊交易。另增加離線讀音核對與 CI 門禁，兩入口維持主要音規則，未裁定讀音不自動改表。Android 維持 `0.1.1`。

本批依使用者指示只在單一 Windows Sandbox 驗證，不在本機安裝。成品來源與雜湊以 Release 的 `SOURCE.txt`、`SHA256SUMS.txt` 為準；公開與否以對應 Release 為準。實測與保留限制見 [Windows 驗證紀錄](windows/VALIDATION.md)。防重入保護只適用含新 guard 的版本，不能追溯保護舊 EXE；歷史中斷恢復及未裁定讀音仍分別保留在 [安裝議題](https://github.com/hamanpaul/liu-kai/issues/16) 與 [資料議題](https://github.com/hamanpaul/liu-kai/issues/19)。

### Windows 0.1.3

批次 `0.1.7` 發行 [PR 36](https://github.com/hamanpaul/liu-kai/pull/36) 已合併的 Windows 變更：獨立同意、預設關閉的本機輸入分析，匿名輸入階段／程序資源與離線效能摘要，以及已有重現證據的 TSF 啟用、跨 context 組字及 Doctor 所有權／收集排他修正。Android 維持已發布的 `0.1.2`，本批不重新封裝 APK。

功能驗收見 [Windows 輸入可靠性紀錄](docs/windows-input-reliability-validation.md) 及[效能分布](docs/windows-input-fixed-pairs-2026-12-02.json)。歷史首鍵漏失的共同根因仍未證實；WPF 保留 focused-view-ready 前置，Terminal／WSL 與本機安裝未納入本批新版驗收。正式成品以同一來源提交建置，草稿下載後在單一沙盒驗證安裝／升級、離線輸入、資料保留與同一 EXE 卸載，再以驗收 SHA-256 發布；具體成品來源與雜湊見 Release 的 `SOURCE.txt`、`SHA256SUMS.txt`。

### Android 0.1.3 與 Windows 0.1.4

整合批次 `0.1.8` 同時更新兩端。一般中文組字中切換英文會先送出原始字根，Android 的暫時標點模式仍會取消組字。Windows Doctor 改為附加效能紀錄，顯示停止收集的原因與可用錯誤碼。安裝程式增加 R60 舊註冊衝突提示，處理方式見[舊版轉裝說明](windows/README.md)。

本批修正可重現的[切換掉字](https://github.com/hamanpaul/liu-kai/issues/40)。其他[跨程式偶發掉字與延遲](https://github.com/hamanpaul/liu-kai/issues/13)仍在追蹤。Android 的[既有覆蓋率限制](docs/android-coverage-acceptance-20261130.md)仍保留。兩端成品的來源與雜湊以各自 Release 的 `SOURCE.txt` 和 `SHA256SUMS.txt` 為準。

### Android 0.1.4 與 Windows 0.1.5

整合批次 `0.1.9` 同時更新兩端，內容為 [PR 42](https://github.com/hamanpaul/liu-kai/pull/42)：Windows 把字表讀成精簡的排序索引，Android 直接查詢唯讀的記憶體對應檔；兩端成品縮小，並合併重複的程式碼。輸入規則、畫面、設定與資料格式不變。Android 升級後第一次載入字表會多花約 0.24 秒，在快取目錄建立約 3 MB 的索引檔。

Android App 端對端覆蓋率為行 98.2%、分支 91.0%，100% gate 仍為 FAIL，沒有降低門檻或宣稱全覆蓋；[0.1.2 的驗收決定](docs/android-coverage-acceptance-20261130.md)不自動適用本批，使用者於 2026-12-23 得知上述數字後指示兩端發版。效能與記憶體只在模擬器與本機測試環境量測，沒有 Android 實機數字。

使用者同日表示 GitHub Actions 額度不足，指示本批以本機 `preflight-ci` 全數通過及審查完成作為合併條件。兩端成品的來源與雜湊以各自 Release 的 `SOURCE.txt` 和 `SHA256SUMS.txt` 為準。

### Android 0.1.5 與 Windows 0.1.6

整合批次 `0.1.10` 同時更新兩端，內容為 [PR 44](https://github.com/hamanpaul/liu-kai/pull/44)：Doctor 靠索引檔沿用檢查過的紀錄，開啟、匯出與批次寫入變快；輸入分析頁會推測未分類錯字的原因。Android 組字中按 `?123` 會直接輸出字根，並修正輸入欄剛關閉或切換時可能當掉的錯誤。設定與字表格式不變，既有的 Doctor 與輸入分析紀錄可直接沿用。

Android App 端對端測試的行與分支覆蓋率為 100%，重新通過 0.1.1 起未達成的 100% gate，門檻與排除清單沒有更動。Doctor 的單筆寫入與停用沒有變快。Android 的效能只在模擬器量測，沒有實機數字。Windows 收集程式停頓超過五秒（例如電腦睡眠後喚醒）時，部分程式可能停止收集，切換 Doctor 開關即可恢復；先前版本也有這個限制。

兩端成品的來源與雜湊以各自 Release 的 `SOURCE.txt` 和 `SHA256SUMS.txt` 為準。

### Android 0.2.0 與 Windows 0.2.0

整合批次 `0.2.0` 更換兩端的字表來源：發行字表改由共用的 C++17 拆字引擎在建置時產出，打字時仍是查表。原有字碼、候選與順序逐筆不變，規則另外推導出的字碼排在原候選之後，每個字碼最多兩頁。Android 另修正[連接 Android Auto 後輸入法連續閃退](https://github.com/hamanpaul/liu-kai/issues/48)。設定、使用者詞庫、Doctor 與輸入分析紀錄可直接沿用。

使用者決定三個版號都用 0.2.0，標示這次更換引擎。內建字表增加第二層，因此安裝檔變大（Windows 約 4.3 → 5.6 MB、Android 約 1.3 → 3.0 MB），Windows 每個使用輸入法的程式約多用 2.7 MiB 私有記憶體。按鍵延遲與前一版相當，數字來自 Android 模擬器與 Windows 沙盒，沒有實機數字。Android Auto 的閃退以模擬器的私有虛擬螢幕重現並驗證，尚未在實車複測。

兩端成品的來源與雜湊以各自 Release 的 `SOURCE.txt` 和 `SHA256SUMS.txt` 為準。

### Windows 0.2.1

整合批次 `0.2.1` 新增 Windows [免安裝版](windows/README.md#免安裝版)：解開 ZIP 就能用，不需要系統管理員權限，也不寫入登錄。字表、引擎、候選視窗與按鍵判斷都和安裝版共用。安裝版只把按鍵判斷抽成共用程式，輸入行為、設定與資料格式不變。Android 維持已發布的 `0.2.0`，本批不重新封裝 APK。

免安裝版常駐並攔截鍵盤，沒有向 Windows 註冊輸入法，也沒有 Doctor 與輸入分析。Windows Terminal、Office 與遊戲沒有實測。使用者於 2027-01-01 試用建置產物後決定發行。

成品的來源與雜湊以 Release 的 `SOURCE.txt` 和 `SHA256SUMS.txt` 為準。

### 發行流程

1. 更新要發行的平台版號、安裝序號與本表。整合 PR 通過雙端 CI 後，以正式提交建立批次 annotated tag 及該平台的 lightweight tag。首版的兩個平台標籤指向同一提交。只有一端升版時，只新增該端的產品標籤。
2. 從同一提交製作及實測成品。Android 在有核准字表與原簽署身分的環境執行 `python3 scripts/android-release.py build <輸出目錄>`；Windows 使用 [Windows 發行入口](windows/RELEASE_FLOW.md)，另附免安裝版 ZIP。各端均會輸出安裝檔、`SOURCE.txt`（來源 SHA 與版號）及 `SHA256SUMS.txt`。以成品做離線輸入、升級與資料保留驗收，將結果附在對應 issue。
3. 在該提交執行 `python3 scripts/publish-platform-release.py --android <APK輸出目錄> --windows <EXE發布目錄>`。程式把兩端已測成品放入各自的草稿，並下載核對。只有一端發版時只給該平台參數。
4. 實測通過後以相同參數加 `--publish`，另從安裝驗收紀錄傳入 `--accepted-android-sha256` 及／或 `--accepted-windows-sha256`（安裝檔與免安裝版各一個雜湊）。首版須同時提供兩端；後續只需提供本次發布的平台。所有草稿均通過後才開始公開，GitHub 對每份 Release 各執行一次公開操作。中斷時重跑同一命令，它會讀回原草稿／已公開狀態，核對既有檔案與雜湊，再補完剩餘步驟。修正已發出的程式時增加版本，保留原下載。

## 歷史 Android 版本

| 版本 | tag | commit | APK | 摘要 |
|------|-----|--------|-----|------|
| 0.1.1 | `v0.1.1` | `355856dd743dd996508cd42aaf3417a6123f5301` | `liu-kai-0.1.1.apk`（SHA-256 `cb2218c6c007771314c88465a056337c8b4c3cf62e94370131786e76f74df824`） | 修正邊緣／鍵間隙命中與空白鍵順序，增加觸控取證；使用者實機試用順手後決定發布。沿用已試用 APK，內部 versionName／versionCode 仍為 0.1.0／1；完整模擬器 107/108、app 覆蓋率 99.9%／98.2%，保留未修 race，依使用者決定接受本次例外，遇到再開單。 |
| 0.1.0 | `v0.1.0` | `3c0b836de49a9aacfd75b8e56169d69e8be7a5f8` | `liu-kai-0.1.0.apk`（SHA-256 `59763afc31bfad6a24548f97cc4f9c2b275598751eeb94cabfd653adc3e4dc4f`） | 首個正式版：照使用者手機上的官方非 PRO「嘸蝦米輸入法」2.6.8 照刻的螢幕鍵盤與設定頁、內建使用者自建字表、候選列一定出現（直式與橫式）、語言模式（嘸／无／台／日）、同音查詢、加字加詞、快打連鍵不漏字、使用者設計的 App 圖示；core／cli／plugin／app 行＋分支覆蓋率 100%，模擬器端對端 100 個案例 |
