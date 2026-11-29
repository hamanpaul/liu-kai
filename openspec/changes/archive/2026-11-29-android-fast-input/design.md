## Context

一般鍵依賴 Android View 的 pressed 狀態及延後 performClick。AOSP 15 的 ACTION_UP 另排 UnsetPressedState，但新的 ACTION_DOWN 不移除舊 callback。實際輸入法視窗可為 NOT_FOCUSABLE，因此不能要求 hasWindowFocus 才保護有效觸控。先以產品原始 widget 取得語意 RED，再決定最小修正。

## Goals / Non-Goals

目標為完整快打輸出、有效長按、正常取消與可存取點擊；不改命中區、字表、UP 排序或輸入引擎。不引入反射、私有 framework 類名判斷、任意延遲或自製通用手勢框架。

## Decisions

使用者已授權自主規劃與 TDD。候選方式為：移除全部 pending callbacks（可能吞掉原 click，排除）、重寫全部 gesture（範圍過大，排除）、以共用 widget 追蹤有效觸控並隔離延後的視覺 reset（本次優先實測）。實作必須保留框架 onTouchEvent、performClick 與 long-click；明確的 CANCEL、disabled、失焦、隱藏、detach、取消 pending input 不得被 guard 忽略。

## Risks / Trade-offs

- 生命週期回呼與延後 visual reset 都會清除 pressed：實際取消須先使觸控失效，再執行框架清理。
- MOVE 滑出必須立即清除，不可在 UP 強制補 click。
- debug tracer 只觀察；release 與 debug 必須共用同一修正。
- 模擬器只能證明 View／IME／注入路徑，不能冒稱覆蓋實體面板／廠商防誤觸。

## Validation

先跑新 instrumentation 的穩定 RED；GREEN 後跑生命週期負向案例、40／80 ms 的合成與真實字表逐字比對、既有英文／中文／手勢、完整測試與覆蓋 gate。實測結果與純測試分開記錄。
