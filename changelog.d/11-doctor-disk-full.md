---
type: fixed
scope: android
issue: 11
---
磁碟寫滿而中斷收集時，Android Doctor 會移除只寫到一半的紀錄，清出空間後重新啟用就能接著收集，新紀錄不再讀不出來；已確實寫入的事件也不會算成遺失。
