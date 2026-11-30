# Android #26：實作與驗收計畫

> 2026-11-29 使用者已縮定本輪範圍：只完成本機回報提示、固定預覽與完整診斷包匯出，GitHub 建單留待後續討論。本輪以[本機回報計畫](2026-11-29-android-local-report.md)為準。下列登入、網路、送出與 journal 設計保留為未來草案，不是本輪發版門檻，也不帶入 APK。

2026-11-29；依本輪唯讀確認仍 open／0 comments 的[議題26](https://github.com/hamanpaul/liu-kai/issues/26)、現有 collector 與 [官方授權文件](https://docs.github.com/en/apps/oauth-apps/building-oauth-apps/authorizing-oauth-apps)及[GitHub App user token文件](https://docs.github.com/en/apps/creating-github-apps/authenticating-with-a-github-app/generating-a-user-access-token-for-a-github-app)。下列本機離線元件已有獨立驗證；尚未修改Manifest、登入、註冊外部App或送出。尚未取得可核對的owner-controlled App設定；既有必要問題不重複詢問或推定同意。

## 已完成的必要離線元件

獨立本機分支 `feature/26-android-report-submission` 的 `cfa9cc8` 已新增純 `ReportSubmission`：固定報告身分、逐次同意、durable intent ACK後才允許POST、取消及未知結果後的晚成功receipt。初批13項先有12個assertion RED，另以審查發現的漏接條件取得17項中的1個RED，再使同17項全GREEN；完整core274／cli9與原行／分支100%門檻、規格及品質複審、canonical preflight均通過。這是本機部分提交，尚未push／PR／發布，也尚未整合本分析來源。

該獨立分支另有尚未提交的 app-private Doctor ZIP pin／用途保護／writer 配送元件。完成hook、用途隔離與完整 ZIP 實存的定向測試依序取得真正assertion RED再GREEN；review發現首次mkdir的parent同步缺口後，也取得48項中的1個RED，再使同48項全通過。最終候選core274／cli9／App JVM88、原core／CLI行與分支門檻通過；真API35正常app UID的controller同probe RED→GREEN、最終APK ART88及指定SHA冷程序讀回通過，規格與品質review CLEAR。原APK、Doctor／IME已還原，唯一模擬器已停止。本分析來源尚未整合，該App批次的完整E2E100與canonical preflight亦尚未完成。

後續新增的離線 journal 已完成bounded讀取／immutable intent／獨立receipt：15項讀取先14個assertion RED，新增10項寫入先全部assertion RED，再使同25項全通過；規格／品質review CLEAR。最新候選完整core274／cli9／App JVM113及API35 ART113通過；同nonce、不同PID冷程序讀回驗證intent／receipt／未完成staging守衛。恢復原APK／UID／Doctor／IME後亦經同一Android guest重開核對，唯一模擬器正常停止。這批來源仍未提交或整合至本分析來源；最新候選App E2E100與canonical preflight尚待完成。

模型沒有IO、token或網路；其零effect不證明真Android零DNS或零封包。真journal元件與actor契約回歸也不是完整公開快照／穩定error identity／production effect恢復。公開摘要／版本／fingerprint、真錯誤交接、journal與入口／UI串接、登入與GitHub真API仍須完成。原完整議題與跨平台驗收保持未完成。

## 完整目標與目前界線

error／fail 若已有診斷，詢問**本次**是否回報；離線預覽摘要、版本、完整 log 的檔名／大小／SHA 與實際將公開的文字、目的地。使用者確認後，以自己的 GitHub 身分直接建單；超出 body 能力時，同次動作仍須讓完整 log 可取得並驗證 SHA。取消保留原 log，失敗／未知結果明確可見，已成功不重複；不包含 Analysis、不使用維護者／agent token。預填頁及 mock 都不算完成。

現有完整「本次Doctor結果」是已固定mark／window的三-entry ZIP，整包上限32 MiB；須完整保留這次既有結果及window，不擴張成全部raw history，也不改小window來塞進上限。它不包含Analysis或效能ZIP。來源核對確認：對報告自己取得或明確交接的handle，可沿用既有`saveExport`保存完整report copy，raw records保留，來源temp則會被消耗。只有明確要求原temp identity同時存在時才需要非消耗API，不能因「取消保留log」就另造一套copy框架。

另一次使用者的活動Doctor預覽不能被自動報告搶占。上述獨立分支已在原writer補MANUAL／REPORT guard及post-copy complete hook，避免原prepare替換另一用途；保存端也已區分copy未完成與copy已commit但來源清理失敗，後者保留完整副本與可見錯誤。本分析來源尚未整合這些改動。真錯誤result handoff、after-window完成與writer drain仍是入口整合缺口，不能以pin元件宣稱全流程完成。

## 現在可先 TDD 的三個小部分

| 最小產物 | 有意義的測試／不變式 |
| --- | --- |
| `ReportSnapshot`：固定 error tag／產品版本／摘要與公開文字、明確來源的 report-owned log pin、size／SHA／穩定 fingerprint | 只讀既有 collector 已選定的診斷；以既有串流複製模式釘住完整 bytes，背景產生新 log 或原檔改動不擴大 payload。原檔仍留存；pin 不符 SHA、未確認完整表示法／目的地就拒絕送出。不讀 AnalysisStore、不帶 Analysis 匯出、原始輸入或任意 exception message。用合成小檔／tmp 檔做本機測試，不一次持有多份32 MiB／base64。 |
| 一個小型 `ReportSubmission` 狀態元件：Offer → Preview → Confirmed → Auth／Send → 結果 | 「準備回報」不是送出同意；預覽確認前取消，auth／DNS／API command皆為0。返回、旋轉、晚auth回覆、連按送出不產生額外效果；新錯誤不能換掉已確認payload。取消後不復活畫面或續傳；若POST已發出，晚回覆的已知成功仍須保存去重receipt，不能直接丟掉。回報自身失敗不遞迴觸發新回報。Fake只驗effect，不證明真Android零封包。 |
| 小型私有 journal：fingerprint、intent／Unknown、成功 issue ID／URL；不存token | 先持久保存intent再准許POST；成功receipt使同payload重開／重啟不再POST。回覆遺失為Unknown，禁止盲重送；已建單但receipt保存失敗，顯示已知URL及本機保存失敗，仍不得重送。真GET對帳能力未驗證前不宣稱exactly-once；原診斷保留。 |

fingerprint含已預覽的repo／文字／版本／artifact SHA，不能用每次隨機值破壞去重；body若含對帳識別，也先顯示。僅留兩個窄邊界：線上effect adapter、私有receipt儲存。大log方案未定就明示不可送，不先造Gist／通用uploader、DB或背景重送服務。

## 裁決／真外部條件：不能用單元測試代替

| 待完成條件 | 必須保留的範圍／不能默認的行為 |
| --- | --- |
| 網路政策與 App 設定 | user-authored issue 的網路流程與現行 `CLAUDE.md`／Manifest 無 INTERNET 規定衝突，依既有 owner 問題裁決後才改政策及 Manifest。INTERNET 是靜態 app-wide capability，不是每次 OS 動態授權。還需要 owner-controlled client ID、啟用的登入 flow／必要權限及目標存取；不自行註冊或借用 connector／maintainer token。 |
| 真 error／fail 的觸發集合 | 現有 `DoctorUiResult(success=false)`／`DoctorStoreResult.Error` 是可串的來源，IO／磁碟／權限故障、預期的 privacy／invalid request／使用者取消並非同一種意思。一般 no-match／Analysis NotSaved、recoverable app error、crash 後重開是否提示，也須明確分類；**不能只接一兩種方便測的 failure 就說涵蓋全部 error／fail**。若沒有可用 artifact，保留錯誤與本機收集途徑；不造空 ZIP 或先建空 issue。 |
| 安裝／解除安裝與 crash 的可觀察界線 | Android app 未成功安裝、已解除安裝或自身 process 正在崩潰時，無法自己顯示此流程。現有 app 也不是所有 PackageInstaller session 的 owner。需要由誰捕捉／交接這些失敗仍待裁決；不能冒稱 Android app 已處理它們，或悄悄將其從共用 issue 刪除。 |
| 取消的時間邊界 | 確認前取消，連登入／DNS 都零請求。確認後若取消登入，必須停止後續 polling／上傳／建單，保留原 log。已發生的 auth／DNS 無法追溯取消；若原需求的「取消零請求」也包含這段，須保留為待裁決，不能聲稱已滿足或自行改寫。 |
| body 上限與完整大 log | exact body limit／計數單位、真 upload／readback 能力尚未驗證。generic 422、5xx、spam denial 不能當成 size rejection。目的地、完整 bytes 的表示／重建方式及額外公開內容須先定案並列入同次預覽；Gist 只是研究候選，不能先選用或以 raw_url／截斷回應當完整檔。完整資料可取且 size／SHA 核對成功才建單；部分已公開而建單失敗時須明示狀態，不能假裝全部回滾。 |

## 串接與驗收順序

1. **先離線TDD**：依上表用既有JUnit／合成檔取得真正assertion RED，再最小GREEN；沒有production網路adapter，不宣稱已有可用送出成品。
2. **裁決後接入口／UI**：只接定案error入口與普通設定頁，重用collector；不攔每次輸入、不掃任意資料夾、不加全域exception／telemetry。一台模擬器測真返回／取消／旋轉／冷啟動、原log留存及bytes一致，仍不等於GitHub E2E。
3. **配置完成才接真登入／傳送**：遵守取消／polling，secret不放APK、token不入log／payload／journal。真驗普通user的存取、issue author／URL／公開文字、大小邊界與完整log readback／SHA、拒絕、未知POST結果及重啟去重。
4. **逐項完成原目標才驗收**：含真error觸發、確認前DNS／auth零請求、自己身分建單、超限仍有完整log、取消／失敗與原log留存、成功不重複，以及已裁決的安裝／卸載界線。mock、局部UI或模型不能代替真證據；未決不勾完成，Android子項完成也不關跨平台單。

來源：`AndroidDoctorController.kt:88–104`、`DoctorWriterCore.kt:190–220`、`DoctorStore.kt:45–51,66–85`、Manifest／CLAUDE；API事實及未證能力維持上述evidence原界線。
