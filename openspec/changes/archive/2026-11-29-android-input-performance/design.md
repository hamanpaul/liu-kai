## Context

詳細定案為 [Android 效能規格](../../../docs/superpowers/specs/2026-11-29-android-performance.md)。使用者已要求自主規劃與 TDD。先於獨立 worktree 做 native Python 合成資料 TDD，不干擾 issue22 的唯一 AVD；裝置階段整合 issue22 後串行。

## Goals / Non-Goals

保留全鏈、慢事件、資源、OFF／ON 及真實接線驗收；分析器不代替整項完成。不收內容、不新增網路、不改 Doctor v1，不先猜查表或 UI 是瓶頸。

## Decisions

採固定新格式與原背景 writer 的有界 drain，明確 operation 群組、每 action context 與時鐘邊界。直接擴 v1 會造成 Windows／舊 reader 相容性問題；另建一般 tracing framework 則超出需求，均不採用。所有具體欄位與分析定義只在上述規格維護。

## Risks / Trade-offs

IC reads／nextKeys lookup 可能在 render 中；不得漏列或重複加總。View 與欄位 generation 分開。writer 永久 loop 內的匯出可能使新 channel drop／stale，須如實記錄。唯一活動慢窗口合併重疊觸發，避免逐鍵建立 episode。
