# android-local-error-report Specification

## Purpose
Create a user-reviewed local error report from the exact matching Doctor snapshot and export its summary plus unchanged original ZIP through Android SAF.
## Requirements
### Requirement: 本機回報採用相符的固定診斷
系統 SHALL 只使用已驗證的相符 Doctor 診斷建立本次回報，不以其他時間的記錄或空回報代替。

#### Scenario: 儲存失敗後同意建立回報
- **WHEN** 真 IO／權限失敗後仍有有效手動快照，且使用者同意建立本機回報
- **THEN** 系統交接同一快照，固定錯誤種類、版本、平台、選窗、筆數、缺漏、檔名、大小與 SHA，重建與重試不另收資料

#### Scenario: 提交失敗沒有相符資料
- **WHEN** 普通欄位提交失敗，但沒有相符 epoch、producer、session 與 operation 的可讀失敗記錄
- **THEN** 系統明示無可用對應診斷，不提供可匯出的假預覽

### Requirement: 匯出保留完整原診斷
系統 SHALL 在使用者選擇目的地後另存固定摘要與完整原 Doctor ZIP，維持原 ZIP bytes，且不加入獨立輸入分析資料。

#### Scenario: 實際另存回報包
- **WHEN** 使用者確認預覽並完成 SAF 儲存位置選擇
- **THEN** 回報包只包含相同文字的 summary.txt 及完整原 ZIP，成功關閉輸出後才回報成功

### Requirement: 取消與清理失敗保留正確責任
系統 SHALL 保留取消後的原始診斷，不背景重試；無效資料清理失敗時只能繼續明確清理，不得 PIN 或 SAVE。

#### Scenario: 再次捨棄仍失敗
- **WHEN** 驗證失敗的來源需要清理，而再次捨棄也遇到 IO 錯誤
- **THEN** 系統保留 exact H 與 cleanup-only 限制，即使來源恢復可讀也不能匯出未驗證資料

#### Scenario: 使用者取消或程序終止
- **WHEN** 使用者取消預覽／目的地，或程序已終止而遺失草稿快取
- **THEN** 原始診斷保留，取消不背景重試；程序終止後明示預覽失效，不能偷偷改用新資料
