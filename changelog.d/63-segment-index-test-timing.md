---
type: test
scope: doctor
issue: 63
---
DoctorSegmentIndexTest 的「剛寫入的段不被採信」等案例，改為在 open 之前明確把記錄檔修改時間設成未來，不再依賴 12 次落盤在 2 秒內完成，磁碟忙碌時不會誤判失敗。
