---
type: feat
scope: decoder
issue: 49
---
產表時比對規則結果與現行字表，產生可重現的差異報告 `shared/decoder/rule-report.tsv`；報告過期時產表失敗且不寫出 a2，以 `--update-report` 更新。
