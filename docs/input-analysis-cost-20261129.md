# Android Analysis OFF／ON 短輪成本

日期：2026-11-29。這是同一台 API35／x86_64 模擬器的三對描述性比較，使用正式建置型、未發布的本機候選；未加入 JaCoCo 或 debug touch tracing。

同一產品 APK、測試 APK、來源與固定合成字表；兩組均保持 Doctor OFF、效能 observer ON，只切換 Analysis。每輪輸入 32 次 `v`、空白、`q`、空白，128 DOWN／127 間距，要求完整輸出與前後語言／組字／一般欄位狀態相符。

六輪均以原生成功碼 `-1`、正常 runner 結束及 confirmed cleanup 通過。OFF 保存內容不變；ON 在任何 disable／inspect flush 之前，從真正持久快照讀到唯一 no-match key 的 count32，pairs／dropped／pruned／clockRollback 均為0。早期失敗與診斷執行均未納入。

逐輪分位數、實際樣本數、觀察窗、保存快照雜湊與三對差值見[機器可讀紀錄](validation/android-analysis-20261129-results.json)。

## 同步 span 的 ON−OFF

單位 μs。每列是各輪分位數相減後，三對差的中位數與最小／最大；不是 pooled 分位數或同一鍵逐筆配對成本。

| Phase | Δp50：median [min, max] | Δp95：median [min, max] |
| --- | ---: | ---: |
| engine_handle | 6.001 [3.877, 8.666] | 57.218 [49.885, 119.696] |
| action_return | -45.355 [-84.049, 386.920] | -1967.021 [-2865.623, 2857.915] |
| dispatch | 1.564 [-1.874, 12.012] | -9.327 [-55.586, 722.191] |
| candidate_draw | 1.102 [-11.843, 3.676] | -76.956 [-409.196, -40.506] |

只有三對且順序固定 OFF→ON，負差不代表 Analysis 使輸入加速。action_return 的 Δp99 在三對間為 −4.332／+20.942／−2.547 ms，尾延遲波動仍大；本輪不設定或宣稱通過新的 SLA。同步 span 不包含背景 writer 的完整成本。

效能 observer 各輪的 dropped／contendedDropped 為 1／0／5／0／0／1，均原樣揭露，沒有補成零耗時樣本。Analysis 的保存計數沒有遺失；兩者是不同的統計。

## 程序資源與範圍

CPU／GC 的實際觀察窗長度不同，配對總量差為 N/A；PSS 是未配對的點樣本。原始窗長、known／missing count、gap、實際值保留在 JSON，不能專屬歸因 Analysis writer，也不能由這些短輪推論長跑記憶體洩漏。

產品 release APK：`d9580d64320f22c1158b4f124ba3729298b139ce650bf3bb196611b16acd31b6`；test APK：`4fc842c3dca29962ee372125066590d280192895711aec5e9a3711d555dffad5`；來源 inventory：`1d87e61629b20f1e383fc2129445cf2fd5ace63f3da5449a50ffcbda32d8f48f`。

外部裝置與合成 fixture 的驗證由 canonical host 在修改 IME／啟動 runner 前強制執行；runner 保留正常 App UID、私有路徑、空資料與同意狀態檢查，不建立 UiAutomation 連線，以免與 host UI 擷取及 framework finish 互相干擾。

測後已還原原效能目錄及標記的身份／bytes、原 Doctor 與輸入法設定，並正常停止唯一模擬器；WSL 保留。完整 app100 與交付仍依[驗證紀錄](input-analysis-validation.md)獨立判定。
