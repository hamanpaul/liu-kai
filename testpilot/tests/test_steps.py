import time
from pathlib import Path

import pytest

from liu_kai_testpilot.steps import (
    CANDIDATE_STABLE_POLLS,
    TAP_TRIES,
    UI_DUMP_TRIES,
    UNTIL_CHECKS,
    DeviceConfig,
    StepExecutor,
    keycode,
)

from .conftest import FOCUS, UI_XML, cand, ime_window_block, raw_screen, state_dump, window_dump

DUMPSYS = "dumpsys activity service"
UI_DUMP = "uiautomator dump"


@pytest.fixture
def ex(adb, tmp_path):
    config = DeviceConfig(repo_root=str(tmp_path), real_table_dir=str(tmp_path / "data"), settle_ms=0)
    return StepExecutor(adb, config, sleep=lambda s: None)


def run(ex, **step):
    return ex.execute({"id": "s", "target": "EMU", **step})


def test_step_executor_defaults_to_high_resolution_clock(adb, tmp_path):
    ex = StepExecutor(adb, DeviceConfig(repo_root=str(tmp_path)))
    assert ex._clock is time.perf_counter


def test_keycode_names():
    assert keycode("b") == "KEYCODE_B"
    assert keycode("7") == "KEYCODE_7"
    assert keycode(",") == "KEYCODE_COMMA"
    assert keycode("`") == "KEYCODE_GRAVE"
    assert keycode("PAGE_DOWN") == "KEYCODE_PAGE_DOWN"


def test_keys_text_and_combo(ex, adb):
    assert run(ex, action="keys", keys=["b", "a", "SPACE"])["success"] is True
    run(ex, action="text", text="a?")
    run(ex, action="combo", keys=["CTRL_LEFT", "J"])
    assert adb.of("keyevent") == [("keyevent", ("KEYCODE_B", "KEYCODE_A", "KEYCODE_SPACE"))]
    assert adb.of("text") == [("text", "a?")]
    assert adb.of("keycombination") == [("keycombination", ("KEYCODE_CTRL_LEFT", "KEYCODE_J"))]


def test_launch_host_and_settings_do_not_force_stop_ime(ex, adb):
    adb.queue(UI_DUMP, UI_XML.format(plain=""))
    run(ex, action="launch_host")
    run(ex, action="launch_settings")
    shells = [c[1] for c in adb.of("shell")]
    assert shells[0] == "am start -W -S -n com.hamanpaul.liukai.testhost/.HostActivity"
    assert shells[1] == "am start -W -f 0x10008000 -n com.hamanpaul.liukai/.settings.SettingsActivity"


def test_tap_field_and_read_field(ex, adb):
    adb.queue(UI_DUMP, UI_XML.format(plain="日月"))
    run(ex, action="tap_field", field="plain")
    result = run(ex, action="read_field", field="plain")
    assert adb.of("tap") == [("tap", 540, 180)]
    assert result["captured"] == {"text": "日月"}
    assert result["output"] == "plain=日月"


def test_read_text_and_tap_text(ex, adb):
    adb.queue(UI_DUMP, UI_XML.format(plain=""))
    assert run(ex, action="read_text", contains="輸入法：")["captured"] == {"text": "輸入法：已啟用／使用中"}
    run(ex, action="tap_text", text="清除字表")
    assert adb.of("tap") == [("tap", 540, 660)]


def test_ime_state_captures_summary(ex, adb):
    adb.queue(DUMPSYS, state_dump(composing="ba", candidates=[cand(0, "日", 200), cand(1, "月", 300, "ㄩㄝˋ")]))
    result = run(ex, action="ime_state")
    assert result["captured"] == {
        "mode": "CHINESE",
        "doctor_input_scope": "UNKNOWN",
        "table_loaded": True,
        "composing": "ba",
        "homophone_of": None,
        "window_shown": True,
        "keyboard_visible": False,
        "failure_hint": False,
        "candidate_row_y": 2200,
        "layer": "letters",
        "rows": [],
        "enter_label": "↵",
        "popup": [],
        "row_rects": [],
        "row_colors": [],
        "row_labels": [],
        "strip": [],
        "language": "TRADITIONAL",
        "code_hint": None,
        "shift": "off",
        "preview": None,
        "feedback": {"vibrate": 0, "sound": 0},
        "blank": [],
        "space_underline": False,
        "palette": {},
        "font_scale": 1.0,
        "row_height": 188,
        "candidate_strip": [2200, 150],
        "candidates": ["日", "月"],
        "annotations": [None, "ㄩㄝˋ"],
        "candidate_bold": [True, False],
        "candidate_colors": ["#FCAE00", "#FCAE00"],
    }
    assert "日" in result["output"]


def test_tap_candidate_by_text_and_index(ex, adb):
    adb.queue(DUMPSYS, state_dump(candidates=[cand(0, "日", 200), cand(1, "月", 300)]))
    run(ex, action="tap_candidate", text="月")
    run(ex, action="tap_candidate", index=0)
    assert adb.of("tap") == [("tap", 350, 2275), ("tap", 250, 2275)]
    # 長按候選沒有功能（對齊官方），不提供這個動作
    assert run(ex, action="long_press_candidate", text="日")["output"] == "未知的 action：long_press_candidate"


def test_tap_candidate_scrolls_row_until_visible(ex, adb):
    far = state_dump(candidates=[cand(0, "日", 200), cand(15, "丑", 1500)])
    near = state_dump(candidates=[cand(0, "日", -900), cand(15, "丑", 600)])
    adb.queue(DUMPSYS, far, near)
    run(ex, action="tap_candidate", text="丑")
    assert adb.of("swipe") == [("swipe", 864, 2275, 216, 2275, 300)]
    assert adb.of("tap") == [("tap", 650, 2275)]


def test_tap_candidate_scrolls_when_center_is_under_the_voice_key(ex, adb):
    # 候選列右端是語音鍵：候選中心在螢幕內但超出候選列時要先捲動，否則會點到語音鍵
    row = {"x": 0, "y": 2200, "w": 965, "h": 150}
    under = state_dump(candidateRow=row, candidates=[cand(0, "日", 200), cand(15, "丑", 960)])
    near = state_dump(candidateRow=row, candidates=[cand(0, "日", -900), cand(15, "丑", 600)])
    adb.queue(DUMPSYS, under, near)
    run(ex, action="tap_candidate", text="丑")
    assert len(adb.of("swipe")) == 1
    assert adb.of("tap") == [("tap", 650, 2275)]


def test_tap_candidate_waits_for_scrolled_candidate_geometry_to_stabilize(ex, adb):
    row = {"x": 0, "y": 2200, "w": 965, "h": 150}
    far = state_dump(candidateRow=row, candidates=[cand(15, "丑", 1500)])
    visible_while_moving = state_dump(candidateRow=row, candidates=[cand(15, "丑", 500)])
    later_while_moving = state_dump(candidateRow=row, candidates=[cand(15, "丑", 540)])
    settled = state_dump(candidateRow=row, candidates=[cand(15, "丑", 600)])
    adb.queue(DUMPSYS, far, visible_while_moving, later_while_moving, settled, settled, settled)
    waits = []
    ex._sleep = waits.append

    run(ex, action="tap_candidate", text="丑")

    assert adb.of("tap") == [("tap", 650, 2275)]
    assert len(waits) >= 3


def test_tap_candidate_fails_closed_when_scrolled_geometry_never_stabilizes(ex, adb):
    row = {"x": 0, "y": 2200, "w": 965, "h": 150}
    far = state_dump(candidateRow=row, candidates=[cand(15, "丑", 1500)])
    moving = [state_dump(candidateRow=row, candidates=[cand(15, "丑", 500 + i)]) for i in range(CANDIDATE_STABLE_POLLS)]
    adb.queue(DUMPSYS, far, *moving)

    result = run(ex, action="tap_candidate", text="丑")

    assert result["success"] is False
    assert "位置未穩定" in result["output"]
    assert adb.of("tap") == []


def test_tap_candidate_gives_up_after_max_scrolls(ex, adb):
    adb.queue(DUMPSYS, state_dump(candidates=[cand(15, "丑", 5000)]))
    result = run(ex, action="tap_candidate", text="丑")
    assert result["success"] is False
    assert "捲動後仍不在畫面內" in result["output"]
    assert len(adb.of("swipe")) == 8


def test_soft_keys(ex, adb):
    keys = {"b": {"x": 500, "y": 2300, "w": 100, "h": 100}, "backspace": {"x": 900, "y": 2300, "w": 100, "h": 100}}
    adb.queue(DUMPSYS, state_dump(keyboardVisible=True, keys=keys))
    run(ex, action="tap_key", key="b")
    run(ex, action="long_press_key", key="backspace", duration_ms=1500)
    assert adb.of("tap") == [("tap", 550, 2350)]
    assert adb.of("long_press") == [("long_press", 950, 2350, 1500)]


ROTATED = UI_XML.format(plain="").replace('rotation="0"', 'rotation="1"')
FOCUSED = 'content-desc="plain" focused="true"'


def test_setting_rotate_wait_and_shell(ex, adb):
    adb.queue("echo", "hi\n")
    adb.queue(UI_DUMP, ROTATED.replace('content-desc="plain"', FOCUSED))
    run(ex, action="setting", namespace="secure", key="show_ime_with_hard_keyboard", value="1")
    assert run(ex, action="rotate", rotation=1)["output"] == "rotation=1"
    run(ex, action="wait", ms=10)
    assert run(ex, action="shell", command="echo hi")["captured"] == {"output": "hi"}
    shells = [c[1] for c in adb.of("shell")]
    assert shells[:3] == [
        "settings put secure show_ime_with_hard_keyboard 1",
        "settings put system accelerometer_rotation 0",
        "settings put system user_rotation 1",
    ]


def test_import_table_demo_and_unknown_source(ex, adb):
    demo = run(ex, action="import_table", source="demo")
    assert demo["captured"] == {"result": "OK TRADITIONAL raw=31"}
    assert adb.of("broadcast")[0][3] == {"source": "demo"}
    bogus = run(ex, action="import_table", source="bogus")
    assert adb.of("broadcast")[1][3] == {"source": "bogus"}
    assert bogus["success"] is True


def test_import_table_real_and_listed_files(ex, adb, tmp_path):
    data = tmp_path / "data"
    data.mkdir()
    (data / "liu_ibus_final.txt").write_bytes(b"IBUS")
    (data / "lime_liu7.txt").write_bytes(b"LIME")
    (tmp_path / "only.txt").write_bytes(b"ONE")
    run(ex, action="import_table", source="real")
    run(ex, action="import_table", source="files", files=["only.txt"])
    assert adb.written == {
        "files/import/liu_ibus_final.txt": b"IBUS",
        "files/import/lime_liu7.txt": b"LIME",
        "files/import/only.txt": b"ONE",
    }
    assert [c[3] for c in adb.of("broadcast")] == [{"source": "files"}, {"source": "files"}]


def test_import_table_empty_files_list_broadcasts_without_writing(ex, adb):
    run(ex, action="import_table", source="files", files=[])
    assert adb.written == {}
    assert adb.of("broadcast")[0][3] == {"source": "files"}
    # 先清空暫存匯入目錄：前一次匯入若中斷，殘留的檔案會混進這次匯入
    assert ("shell", "run-as com.hamanpaul.liukai rm -rf files/import") in adb.calls


def test_corrupt_and_remove_table(ex, adb):
    assert run(ex, action="import_table", source="corrupt")["captured"] == {"result": "corrupt"}
    assert adb.written == {"files/table.liutb": b"not a liu-kai table"}
    # none：刪除字表並標記「內建字表已套用過」，下次載入不會自動改用內建字表
    assert run(ex, action="import_table", source="none")["captured"] == {"result": "removed"}
    assert adb.of("shell")[-1][1] == "run-as com.hamanpaul.liukai sh -c 'rm -f files/table.liutb && touch files/table.seeded'"
    # bundled：刪除字表與標記（等同全新安裝），下次載入改用 APK 內建字表
    assert run(ex, action="import_table", source="bundled")["captured"] == {"result": "reset to bundled"}
    assert adb.of("shell")[-1][1] == "run-as com.hamanpaul.liukai rm -f files/table.liutb files/table.seeded"


def test_ime_enable_disable(ex, adb):
    run(ex, action="ime", enabled=False)
    run(ex, action="ime", enabled=True)
    shells = [c[1] for c in adb.of("shell")]
    assert shells == [
        "ime disable com.hamanpaul.liukai/.ime.LiuKaiImeService",
        "ime enable com.hamanpaul.liukai/.ime.LiuKaiImeService",
        "ime set com.hamanpaul.liukai/.ime.LiuKaiImeService",
    ]


def test_errors_become_failed_step_with_evidence(ex, adb):
    adb.queue(DUMPSYS, "no state here")
    result = run(ex, action="ime_state")
    assert result["success"] is False
    assert "LIUKAI_STATE" in result["output"]
    adb.queue(UI_DUMP, UI_XML.format(plain=""))
    adb.fail_on = "input"
    failed = run(ex, action="tap_text", text="清除字表")
    assert failed["success"] is False
    assert failed["output"].startswith("AdbError: boom")
    assert run(ex, action="launch_host")["success"] is True


def test_unknown_action_fails():
    ex = StepExecutor(None, DeviceConfig(repo_root="."), sleep=lambda s: None)
    result = ex.execute({"id": "s", "action": "fly"})
    assert result == {"success": False, "output": "未知的 action：fly", "captured": {}}


def test_default_sleep_uses_time(monkeypatch, adb):
    slept = []
    monkeypatch.setattr("time.sleep", slept.append)
    ex = StepExecutor(adb, DeviceConfig(repo_root=".", settle_ms=250))
    ex.execute({"id": "s", "action": "wait", "ms": 100})
    assert slept == [0.1]


def test_device_config_paths_are_expanded(tmp_path):
    config = DeviceConfig(repo_root="~", real_table_dir="~/data")
    assert Path(config.repo_path("x")) == Path.home() / "x"
    assert Path(config.real_path("a.txt")) == Path.home() / "data" / "a.txt"


def test_push_file_writes_repo_file_to_device(ex, adb, tmp_path):
    (tmp_path / "bad.txt").write_bytes(b"hello")
    result = run(ex, action="push_file", src="bad.txt", dest="/sdcard/Download/bad.txt")
    assert result["output"] == "push bad.txt -> /sdcard/Download/bad.txt (5 bytes)"
    assert adb.of("write_file") == [("write_file", "/sdcard/Download/bad.txt", b"hello")]


def test_field_visible_checks_the_field_is_above_the_ime_window(ex, adb):
    # 欄位 plain 的範圍是 y 120–240：輸入法視窗頂端在 2200 時看得到，在 200 時被蓋住
    adb.queue(UI_DUMP, UI_XML.format(plain="ba"))
    adb.shell_outputs["dumpsys input"] = [window_dump(2200), window_dump(200), "  Windows:\n"]
    assert run(ex, action="field_visible", field="plain")["captured"] == {"visible": True}
    result = run(ex, action="field_visible", field="plain")
    assert result["captured"] == {"visible": False}
    assert result["output"] == "field plain visible=False"
    # 沒有輸入法視窗時不會被蓋住
    assert run(ex, action="field_visible", field="plain")["captured"] == {"visible": True}


def test_field_scrolled_out_of_view_is_not_visible(ex, adb):
    # 欄位被捲出畫面時 UI 擷取找不到節點
    adb.queue(UI_DUMP, UI_XML.format(plain="ba"))
    assert run(ex, action="field_visible", field="try_area")["captured"] == {"visible": False}


def test_rollover_presses_the_next_key_before_releasing_the_previous_one(adb, tmp_path):
    # 兩指交替：每 200ms 按下一鍵、按住 300ms；事件依時間送出，座標換算為 console 的 0–32767
    now = [0.0]
    ex = StepExecutor(adb, DeviceConfig(repo_root=str(tmp_path)), sleep=lambda s: now.__setitem__(0, now[0] + s), clock=lambda: now[0])
    keys = {"b": {"x": 0, "y": 2300, "w": 108, "h": 100}, "a": {"x": 540, "y": 2300, "w": 108, "h": 100}}
    adb.queue(DUMPSYS, state_dump(keys=keys))
    result = run(ex, action="rollover", keys=["b", "a", "b"], interval_ms=200, hold_ms=300)
    assert result["success"] is True
    sent = [c[1] for c in adb.of("emu_event")]
    down = lambda slot, tid, x: [  # noqa: E731
        f"EV_ABS:ABS_MT_SLOT:{slot}", f"EV_ABS:ABS_MT_TRACKING_ID:{tid}", f"EV_ABS:ABS_MT_POSITION_X:{x * 32767 // 1080}",
        f"EV_ABS:ABS_MT_POSITION_Y:{2350 * 32767 // 2400}", "EV_ABS:ABS_MT_PRESSURE:60", "EV_SYN:0:0",
    ]
    up = lambda slot: [f"EV_ABS:ABS_MT_SLOT:{slot}", "EV_ABS:ABS_MT_TRACKING_ID:-1", "EV_SYN:0:0"]  # noqa: E731
    # 時序：0 b↓、200 a↓、300 b↑、400 b↓、500 a↑、700 b↑
    assert sent == [tuple(down(0, 1, 54)), tuple(down(1, 2, 594)), tuple(up(0)), tuple(down(0, 3, 54)), tuple(up(1)), tuple(up(0))]
    assert result["output"] == "rollover 3 keys every 200ms hold 300ms; requested 200ms; observed host down intervals=[200, 200]ms"
    assert result["captured"]["points"] == [
        {"key": "b", "x": 54, "y": 2350, "bounds": [0, 2300, 108, 100]},
        {"key": "a", "x": 594, "y": 2350, "bounds": [540, 2300, 108, 100]},
        {"key": "b", "x": 54, "y": 2350, "bounds": [0, 2300, 108, 100]},
    ]
    assert result["captured"]["screen_size"] == [1080, 2400]


def test_rollover_uses_one_thumb_per_half_and_a_thumb_never_overlaps_itself(adb, tmp_path):
    # 左半鍵盤左手（slot 0）、右半右手（slot 1）；同一隻手連按時先放開再按下一鍵（提前到下一鍵前 20ms 放開）
    now = [0.0]
    ex = StepExecutor(adb, DeviceConfig(repo_root=str(tmp_path)), sleep=lambda s: now.__setitem__(0, now[0] + s), clock=lambda: now[0])
    keys = {"b": {"x": 0, "y": 2300, "w": 108, "h": 100}, "n": {"x": 800, "y": 2300, "w": 108, "h": 100}}
    adb.queue(DUMPSYS, state_dump(keys=keys))
    run(ex, action="rollover", keys=["b", "b", "n"], interval_ms=200, hold_ms=300)
    order = [(e[0].split(":")[-1], e[1].split(":")[-1]) for e in (c[1] for c in adb.of("emu_event"))]
    # 0 b↓(slot0) 180 b↑ 200 b↓(slot0) 400 n↓(slot1) 500 b↑ 700 n↑
    assert order == [("0", "1"), ("0", "-1"), ("0", "2"), ("1", "3"), ("0", "-1"), ("1", "-1")]


def test_rollover_does_not_wait_when_behind_schedule(adb, tmp_path):
    # console 呼叫比排程慢時（時鐘已超過）直接送出下一個事件，不再等待
    now = [0.0]
    waits = []
    def clock():
        now[0] += 1.0
        return now[0]
    ex = StepExecutor(adb, DeviceConfig(repo_root=str(tmp_path)), sleep=waits.append, clock=clock)
    adb.queue(DUMPSYS, state_dump(keys={"b": {"x": 0, "y": 2300, "w": 108, "h": 100}}))
    run(ex, action="rollover", keys=["b"])
    assert len(adb.of("emu_event")) == 2
    assert all(w > 0 for w in waits)


def test_rollover_reports_requested_and_achieved_host_timing(adb, tmp_path):
    now = [0.0]
    ex = StepExecutor(adb, DeviceConfig(repo_root=str(tmp_path)), sleep=lambda s: now.__setitem__(0, now[0] + s), clock=lambda: now[0])
    adb.queue(DUMPSYS, state_dump(keys={
        "b": {"x": 0, "y": 2300, "w": 108, "h": 100},
        "a": {"x": 540, "y": 2300, "w": 108, "h": 100},
    }))
    original = adb.emu_event

    def slow_emu_event(*events):
        original(*events)
        now[0] += 0.03

    adb.emu_event = slow_emu_event
    result = run(ex, action="rollover", keys=["b", "a"], interval_ms=20, hold_ms=40)

    assert result["captured"]["timing"] == {
        "requested_down_ms": [0, 20],
        "host_down_ms": [0, 30],
        "host_down_intervals_ms": [30],
        "host_event_ms": [0, 30, 60, 90],
        "host_lateness_ms": [0, 10, 20, 30],
        "command_duration_ms": [30, 30, 30, 30],
    }
    assert "requested 20ms; observed host down intervals=[30]ms" in result["output"]


def test_tap_point_can_probe_a_key_edge_or_the_adjacent_gap(ex, adb):
    adb.queue(DUMPSYS, state_dump(keys={"q": {"x": 8, "y": 2000, "w": 120, "h": 100}}))

    result = run(ex, action="tap_point", key="q", x_ratio=1.03, y_ratio=0.5)

    assert result["success"] is True
    assert adb.of("tap") == [("tap", 131, 2050)]
    assert result["captured"] == {"x": 131, "y": 2050, "key": "q"}
    assert result["output"] == "tap point key:q at=(131,2050)"


def test_tap_point_can_repeat_a_fixed_physical_coordinate(ex, adb):
    # Screen coordinates stay constant before/after a hit-target change, unlike key-relative ratios.
    adb.queue(DUMPSYS, state_dump(keys={"q": {"x": 6, "y": 1596, "w": 96, "h": 171}}))

    result = run(ex, action="tap_point", key="q", screen_x=2, y_ratio=0.5)

    assert result["success"] is True
    assert adb.of("tap") == [("tap", 2, 1681)]
    assert result["captured"] == {"x": 2, "y": 1681, "key": "q"}


def test_tap_point_can_probe_without_waiting_for_ime_ack(ex, adb):
    adb.queue(DUMPSYS, state_dump(keys={"q": {"x": 6, "y": 1596, "w": 96, "h": 171}}))

    result = run(ex, action="tap_point", key="q", screen_x=2, ack=False)

    assert result["success"] is True
    assert adb.of("tap") == [("tap", 2, 1681)]
    assert len([call for call in adb.of("shell") if call[1].startswith(DUMPSYS)]) == 1


def test_touch_trace_can_clear_the_main_buffer_before_a_measurement(ex, adb):
    result = run(ex, action="touch_trace", clear=True)

    assert result["success"] is True
    assert adb.of("shell")[-1] == ("shell", "logcat -c -b main")
    assert result["captured"] == {"cleared": True}


def test_touch_trace_collects_only_the_dedicated_debug_tag(ex, adb):
    adb.queue(
        "logcat -d -v brief -s LiuKaiTouch:D",
        "D/LiuKaiTouch: phase=dispatch action=ACTION_DOWN eventTimeMs=100 visualHit=key:q\n"
        "D/LiuKaiTouch: phase=dispatch_result action=ACTION_DOWN eventTimeMs=100 handled=true dispatchMs=1\n"
        "D/LiuKaiTouch: phase=slot_forward target=key:q action=ACTION_DOWN eventTimeMs=100 handled=true\n"
        "D/LiuKaiTouch: phase=dispatch action=ACTION_POINTER_DOWN eventTimeMs=140 visualHit=key:p\n"
        "D/LiuKaiTouch: phase=dispatch_result action=ACTION_POINTER_DOWN eventTimeMs=140 handled=true dispatchMs=1\n"
        "D/LiuKaiTouch: phase=dispatch action=ACTION_UP eventTimeMs=160 visualHit=key:p\n"
        "I/Other: unrelated\n",
    )

    result = run(ex, action="touch_trace")

    assert result["success"] is True
    assert result["captured"] == {
        "count": 6,
        "text": "D/LiuKaiTouch: phase=dispatch action=ACTION_DOWN eventTimeMs=100 visualHit=key:q\n"
        "D/LiuKaiTouch: phase=dispatch_result action=ACTION_DOWN eventTimeMs=100 handled=true dispatchMs=1\n"
        "D/LiuKaiTouch: phase=slot_forward target=key:q action=ACTION_DOWN eventTimeMs=100 handled=true\n"
        "D/LiuKaiTouch: phase=dispatch action=ACTION_POINTER_DOWN eventTimeMs=140 visualHit=key:p\n"
        "D/LiuKaiTouch: phase=dispatch_result action=ACTION_POINTER_DOWN eventTimeMs=140 handled=true dispatchMs=1\n"
        "D/LiuKaiTouch: phase=dispatch action=ACTION_UP eventTimeMs=160 visualHit=key:p",
        "down_event_time_ms": [100, 140],
        "down_intervals_ms": [40],
    }
    assert "guest down intervals=[40]ms" in result["output"]


def test_touch_trace_handles_an_empty_log(ex, adb):
    adb.queue("logcat -d -v brief -s LiuKaiTouch:D", "")

    result = run(ex, action="touch_trace")

    assert result["captured"] == {"count": 0, "text": "", "down_event_time_ms": [], "down_intervals_ms": []}
    assert result["output"] == "touch trace lines=0; guest down intervals=n/a"


def test_long_press_key_can_start_in_the_slot_margin(ex, adb):
    adb.queue(DUMPSYS, state_dump(keys={"q": {"x": 6, "y": 1596, "w": 96, "h": 171}}))

    result = run(ex, action="long_press_key", key="q", screen_x=54, screen_y=1592, duration_ms=600)

    assert result["success"] is True
    assert adb.of("long_press") == [("long_press", 54, 1592, 600)]


def test_space_swipe_can_start_in_the_slot_margin(ex, adb):
    adb.queue(DUMPSYS, state_dump(keys={"space": {"x": 300, "y": 2000, "w": 400, "h": 100}}))

    result = run(ex, action="swipe_key", key="space", x_ratio=-0.003, y_ratio=0.5, dx=300)

    assert result["success"] is True
    assert adb.of("swipe") == [("swipe", 298, 2050, 598, 2050, 800)]


def test_touch_key_can_cancel_a_short_slot_margin_hold(ex, adb):
    adb.queue(DUMPSYS, state_dump(keys={"backspace": {"x": 900, "y": 2000, "w": 100, "h": 100}}))

    result = run(
        ex,
        action="touch_key",
        key="backspace",
        phase="down",
        x_ratio=-0.01,
        y_ratio=0.5,
        cancel_after_ms=100,
    )

    assert result["success"] is True
    assert adb.of("motionevent") == [("motionevent", "DOWN", 899, 2050), ("motionevent", "CANCEL", 899, 2050)]


def test_tap_field_at_horizontal_ratio(ex, adb):
    adb.queue(UI_DUMP, UI_XML.format(plain="ba"))
    run(ex, action="tap_field", field="plain", x_ratio=0.02)
    assert adb.of("tap") == [("tap", 21, 180)]


def test_long_press_text(ex, adb):
    adb.queue(UI_DUMP, UI_XML.format(plain=""))
    run(ex, action="long_press_text", text="清除字表", duration_ms=1200)
    assert adb.of("long_press") == [("long_press", 540, 660, 1200)]


def test_ui_dump_is_retried_when_uiautomator_fails(ex, adb):
    adb.queue(UI_DUMP, UI_XML.format(plain="日"))
    adb.fail_on = "uiautomator"
    attempts = []
    original = adb._check

    def flaky(command):
        if command.startswith("uiautomator"):
            attempts.append(command)
            if len(attempts) < 3:
                original(command)

    adb._check = flaky
    assert run(ex, action="read_field", field="plain")["captured"] == {"text": "日"}
    # 第一次讀取：失敗 2 次後成功；read_field 再讀一次確認內容穩定
    assert len(attempts) == 4


def test_ui_dump_gives_up_after_repeated_failures(ex, adb):
    # 畫面轉場中 uiautomator 會連續回報 null root node：最多試 UI_DUMP_TRIES 次，每次間隔 0.5 秒
    adb.fail_on = "uiautomator"
    result = run(ex, action="read_field", field="plain")
    assert result["success"] is False
    assert len([c for c in adb.of("shell") if c[1].startswith("uiautomator")]) == UI_DUMP_TRIES


def test_taps_on_ime_fail_fast_when_window_hidden(ex, adb):
    keys = {"b": {"x": 500, "y": 2300, "w": 100, "h": 100}}
    adb.queue(DUMPSYS, state_dump(windowShown=False, keys=keys, candidates=[cand(0, "日", 200)]))
    for step in ({"action": "tap_key", "key": "b"}, {"action": "tap_candidate", "text": "日"}):
        result = run(ex, **step)
        assert result["success"] is False
        assert "輸入法視窗未顯示" in result["output"]
    assert adb.of("tap") == []


def test_wait_text_polls_until_text_appears(ex, adb):
    adb.queue(UI_DUMP, "<hierarchy/>", "<hierarchy/>", UI_XML.format(plain=""))
    result = run(ex, action="wait_text", contains="清除字表", timeout_ms=5000)
    assert result == {"success": True, "output": "found 清除字表", "captured": {"text": "清除字表"}}


def test_wait_text_times_out(ex, adb):
    adb.queue(UI_DUMP, "<hierarchy/>")
    result = run(ex, action="wait_text", contains="不會出現", timeout_ms=1000)
    assert result["success"] is False
    assert "不會出現" in result["output"]


def test_ime_state_captures_window_shown(ex, adb):
    adb.queue(DUMPSYS, state_dump(windowShown=False))
    assert run(ex, action="ime_state")["captured"]["window_shown"] is False


def test_ime_taps_wait_until_window_frame_matches_layout(ex, adb):
    keys = {"b": {"x": 500, "y": 2300, "w": 100, "h": 100}}
    adb.queue(DUMPSYS, state_dump(keys=keys))
    adb.shell_outputs["dumpsys input"] = [window_dump(2264), window_dump(2264), window_dump(2200)]
    run(ex, action="tap_key", key="b")
    assert adb.of("tap") == [("tap", 550, 2350)]
    assert len([c for c in adb.of("shell") if c[1].startswith("dumpsys input")]) == 3


def test_ime_taps_fail_when_window_frame_never_settles(ex, adb):
    adb.queue(DUMPSYS, state_dump(keys={"b": {"x": 500, "y": 2300, "w": 100, "h": 100}}))
    adb.shell_outputs["dumpsys input"] = [window_dump(2264)]
    result = run(ex, action="tap_key", key="b")
    assert result["success"] is False
    assert "位置尚未穩定" in result["output"]
    assert adb.of("tap") == []


def test_ime_frame_missing_from_window_dump_fails(ex, adb):
    adb.queue(DUMPSYS, state_dump(keys={"b": {"x": 500, "y": 2300, "w": 100, "h": 100}}))
    adb.shell_outputs["dumpsys input"] = ["no ime window here"]
    assert "觸控派送清單中還沒有輸入法視窗" in run(ex, action="tap_key", key="b")["output"]


def test_back_until_presses_back_until_text_appears(ex, adb):
    # 每按一次 BACK 前先檢查 3 次（畫面可能還在換）
    adb.queue(UI_DUMP, *(["<hierarchy/>"] * 6), UI_XML.format(plain=""))
    result = run(ex, action="back_until", contains="清除字表")
    assert result["captured"] == {"text": "清除字表"}
    assert adb.of("keyevent") == [("keyevent", ("KEYCODE_BACK",)), ("keyevent", ("KEYCODE_BACK",))]


def test_back_until_gives_up(ex, adb):
    adb.queue(UI_DUMP, "<hierarchy/>")
    result = run(ex, action="back_until", contains="不會出現", max_presses=2)
    assert result["success"] is False
    assert len(adb.of("keyevent")) == 2


def test_rotate_waits_until_host_is_rebuilt_and_field_refocused(ex, adb):
    # 舊方向仍有焦點 → 新方向重建中（輸入欄尚未取得焦點）→ 完成
    adb.queue(
        UI_DUMP,
        UI_XML.format(plain="").replace('content-desc="plain"', FOCUSED),
        ROTATED,
        ROTATED.replace('content-desc="plain"', FOCUSED),
    )
    assert run(ex, action="rotate", rotation=1)["success"] is True
    assert len([c for c in adb.of("shell") if c[1].startswith(UI_DUMP)]) == 3


def test_ime_taps_in_landscape_rely_on_the_screen_probe(ex, adb):
    # 觸控派送器的 frame 是實體（未旋轉）座標，橫式時不能與候選列 y 比對；改以截圖探測點確認鍵盤已畫出
    adb.queue(UI_DUMP, ROTATED.replace('content-desc="plain"', FOCUSED))
    assert run(ex, action="rotate", rotation=1)["success"] is True
    assert ex.rotation == 1
    keys = {"b": {"x": 1400, "y": 790, "w": 200, "h": 100}}
    landscape = {"x": 154, "y": 423, "w": 2246, "h": 110}
    adb.queue(DUMPSYS, state_dump(keys=keys, candidateRow=landscape))
    adb.shell_outputs["dumpsys input"] = [window_dump(128)]
    adb.screens = [raw_screen((0, 0, 0))]
    assert run(ex, action="tap_key", key="b")["success"] is True
    assert adb.of("tap") == [("tap", 1500, 840)]


def test_rotate_gives_up_when_field_never_refocuses(ex, adb):
    adb.queue(UI_DUMP, ROTATED)
    result = run(ex, action="rotate", rotation=1, field="search")
    assert result["success"] is False
    assert "search 未重新取得焦點" in result["output"]


def test_ime_window_visibility_from_window_manager(ex, adb):
    adb.queue("dumpsys window windows", ime_window_block(True), ime_window_block(False), "  Window #1 Window{x u0 Other}:\n")
    assert run(ex, action="ime_window")["captured"] == {"visible": True}
    assert run(ex, action="ime_window")["output"] == "ime window visible=False"
    assert ex.ime_window_visible() is False


def test_tap_text_waits_until_focused_window_accepts_touches(ex, adb):
    # Activity 剛啟動或剛返回時有轉場期（NOT_VISIBLE），這時的點擊會被丟掉
    adb.shell_outputs["dumpsys input"] = [window_dump(2200, "NOT_VISIBLE"), window_dump(2200, "NOT_TOUCHABLE"), window_dump(2200)]
    adb.queue(UI_DUMP, UI_XML.format(plain=""))
    assert run(ex, action="tap_text", text="清除字表")["success"] is True
    assert adb.of("tap") == [("tap", 540, 660)]
    assert [c[1] for c in adb.of("shell")].count("dumpsys input") == 3


def test_tap_text_gives_up_when_focused_window_never_accepts_touches(ex, adb):
    adb.shell_outputs["dumpsys window |"] = ["  mCurrentFocus=null\n"]
    adb.queue(UI_DUMP, UI_XML.format(plain=""))
    result = run(ex, action="tap_text", text="清除字表")
    assert result["success"] is False
    assert "無法接收觸控" in result["output"]
    assert adb.of("tap") == []
    adb.shell_outputs["dumpsys window |"] = [FOCUS.replace("a1b2c3", "ffffff")]
    assert run(ex, action="tap_text", text="清除字表")["success"] is False


def test_await_bound_waits_until_ime_is_connected_to_host_field(ex, adb):
    bound = "  mCurId=com.hamanpaul.liukai/.ime.LiuKaiImeService mBoundToMethod=true\n    packageName=com.hamanpaul.liukai.testhost fieldId=1\n"
    adb.queue("dumpsys input_method", "mCurId=other\n", bound)
    assert run(ex, action="await_bound")["output"] == "ime bound to com.hamanpaul.liukai.testhost"
    assert [c[1] for c in adb.of("shell")].count("dumpsys input_method") == 2


def test_await_bound_gives_up(ex, adb):
    adb.queue("dumpsys input_method", "mCurId=other\n")
    result = run(ex, action="await_bound")
    assert result["success"] is False
    assert "未接上" in result["output"]


def test_pixel_reads_raw_screencap_with_either_header_size(ex, adb):
    adb.screens = [raw_screen((10, 20, 30), header=16), raw_screen((40, 50, 60), header=12)]
    assert ex.pixel(3, 100) == (10, 20, 30)
    assert ex.pixel(3, 100) == (40, 50, 60)


def test_ime_taps_wait_until_keyboard_is_drawn_on_screen(ex, adb):
    # 設定剛切換時，輸入法視窗已「顯示」但畫面上還看不到（探測點仍是 App 的底色）
    adb.queue(DUMPSYS, state_dump(keys={"b": {"x": 500, "y": 2300, "w": 100, "h": 100}}))
    adb.screens = [raw_screen((241, 240, 247)), raw_screen((241, 240, 247)), raw_screen((3, 2, 1))]
    run(ex, action="tap_key", key="b")
    assert adb.of("tap") == [("tap", 550, 2350)]
    assert len(adb.of("screencap_raw")) == 3


def test_soft_taps_in_a_row_check_the_screen_only_once(ex, adb):
    # 截圖一次約 1.6 秒、10 MB，會拖垮模擬器；連續操作鍵盤之間視窗不變，確認一次畫在畫面上即可
    keys = {"b": {"x": 500, "y": 2300, "w": 100, "h": 100}}
    adb.queue(DUMPSYS, state_dump(keys=keys, candidates=[cand(0, "日", 0)]))
    run(ex, action="tap_key", key="b")
    run(ex, action="long_press_key", key="b")
    run(ex, action="ime_state")
    run(ex, action="tap_candidate", index=0)
    assert len(adb.of("tap")) == 2
    assert len(adb.of("screencap_raw")) == 1


def test_other_actions_make_the_next_soft_tap_check_the_screen_again(ex, adb):
    # 其他動作（實體鍵、點輸入欄、切換設定等）可能讓輸入法視窗收起或重新顯示
    keys = {"b": {"x": 500, "y": 2300, "w": 100, "h": 100}}
    adb.queue(DUMPSYS, state_dump(keys=keys))
    run(ex, action="tap_key", key="b")
    run(ex, action="keys", keys=["BACK"])
    run(ex, action="tap_key", key="b")
    assert len(adb.of("screencap_raw")) == 2


def test_soft_tap_checks_the_screen_again_when_window_moves(ex, adb):
    keys = {"b": {"x": 500, "y": 2300, "w": 100, "h": 100}}
    moved = {"x": 0, "y": 1400, "w": 1080, "h": 150}
    adb.queue(DUMPSYS, state_dump(keys=keys), state_dump(keys=keys, candidateRow=moved))
    adb.shell_outputs["dumpsys input"] = [window_dump(2200), window_dump(1400)]
    run(ex, action="tap_key", key="b")
    run(ex, action="tap_key", key="b")
    assert len(adb.of("tap")) == 2
    assert len(adb.of("screencap_raw")) == 2


def test_ime_taps_fail_when_keyboard_never_appears_on_screen(ex, adb):
    adb.queue(DUMPSYS, state_dump(keys={"b": {"x": 500, "y": 2300, "w": 100, "h": 100}}))
    adb.screens = [raw_screen((241, 240, 247))]
    result = run(ex, action="tap_key", key="b")
    assert result["success"] is False
    assert "尚未畫在畫面上" in result["output"]


def test_tap_field_waits_for_host_screen_during_transition(ex, adb):
    # 前一個畫面（例如設定頁）轉場中，輸入欄還沒出現在 UI 樹上
    adb.shell_outputs[UI_DUMP] = ['<hierarchy rotation="0"></hierarchy>', '<hierarchy rotation="0"></hierarchy>', UI_XML.format(plain="")]
    assert run(ex, action="tap_field", field="plain")["success"] is True
    assert adb.of("tap") == [("tap", 540, 180)]


def test_tap_field_gives_up_when_field_never_appears(ex, adb):
    adb.shell_outputs[UI_DUMP] = ['<hierarchy rotation="0"></hierarchy>']
    result = run(ex, action="tap_field", field="plain")
    assert result["success"] is False
    assert "desc=plain" in result["output"]


STALE_HOST = '<hierarchy rotation="0"><node index="0" text="" content-desc="plain" package="com.hamanpaul.liukai.testhost" bounds="[0,120][1080,240]" /></hierarchy>'


def test_launch_settings_waits_until_settings_page_is_in_ui_tree(ex, adb):
    # 切到設定頁後第一次 UI 擷取可能還是前一個畫面（testhost）
    adb.shell_outputs[UI_DUMP] = [STALE_HOST, UI_XML.format(plain="")]
    assert run(ex, action="launch_settings")["output"] == "launched settings"
    assert len([c for c in adb.of("shell") if c[1].startswith(UI_DUMP)]) == 2


def test_launch_settings_gives_up_when_page_never_appears(ex, adb):
    adb.shell_outputs[UI_DUMP] = [STALE_HOST]
    assert run(ex, action="launch_settings")["success"] is False


def test_tap_text_retries_lookup_during_transition(ex, adb):
    adb.shell_outputs[UI_DUMP] = [STALE_HOST, UI_XML.format(plain="")]
    assert run(ex, action="tap_text", text="清除字表")["success"] is True
    assert adb.of("tap") == [("tap", 540, 660)]


def test_back_until_waits_for_stale_screen_before_pressing_again(ex, adb):
    # 按 BACK 後第一次擷取還是前一個畫面：不可以立刻再按（會離開 App），要等畫面換好
    adb.queue(UI_DUMP, "<hierarchy/>", "<hierarchy/>", "<hierarchy/>", "<hierarchy/>", UI_XML.format(plain=""))
    result = run(ex, action="back_until", contains="清除字表")
    assert result["output"] == "found 清除字表 after 1 BACK"
    assert len(adb.of("keyevent")) == 1


def test_ime_window_can_wait_for_expected_visibility(ex, adb):
    adb.queue("dumpsys window windows", ime_window_block(False), ime_window_block(False), ime_window_block(True))
    assert run(ex, action="ime_window", expect=True)["captured"] == {"visible": True}
    adb.shell_outputs["dumpsys window windows"] = [ime_window_block(True)]
    assert run(ex, action="ime_window", expect=False)["captured"] == {"visible": True}


def test_state_retries_while_ime_service_is_restarting(ex, adb):
    # 旋轉等情況下輸入法服務重建中，dumpsys 暫時沒有 LIUKAI_STATE
    adb.queue(DUMPSYS, "SERVICE restarting", state_dump(composing="b"))
    assert ex.state().composing == "b"


def test_read_field_waits_until_text_is_stable(ex, adb):
    # 上屏時編輯器先刪除組字再插入：中間可能讀到空字串，連續兩次相同才採用
    adb.shell_outputs[UI_DUMP] = [UI_XML.format(plain="ba"), UI_XML.format(plain=""), UI_XML.format(plain="月"), UI_XML.format(plain="月")]
    assert run(ex, action="read_field", field="plain")["captured"] == {"text": "月"}


def test_read_field_gives_up_waiting_for_stable_text(ex, adb):
    adb.shell_outputs[UI_DUMP] = [UI_XML.format(plain=t) for t in ("a", "b", "c", "d", "e", "f", "g")]
    assert run(ex, action="read_field", field="plain")["captured"] == {"text": "f"}


def test_ime_taps_wait_until_the_ime_has_handled_the_touch(ex, adb):
    # 輸入法主執行緒忙碌時點擊還在佇列中；觸控計數增加才算點完，否則下一步會讀到舊狀態
    keys = {"b": {"x": 500, "y": 2300, "w": 100, "h": 100}}
    adb.queue(DUMPSYS, *[state_dump(keys=keys, touches=n) for n in (4, 4, 4, 5)])
    assert run(ex, action="tap_key", key="b")["success"] is True
    assert len([c for c in adb.of("shell") if c[1].startswith(DUMPSYS)]) == 4


def test_ime_taps_fail_when_the_ime_never_handles_the_touch(ex, adb):
    adb.queue(DUMPSYS, state_dump(keys={"b": {"x": 500, "y": 2300, "w": 100, "h": 100}}, touches=4))
    result = run(ex, action="tap_key", key="b")
    assert result["success"] is False
    assert "沒有處理這次點擊" in result["output"]


PICKER_XML = '<hierarchy rotation="0"><node index="0" text="Files in Download" content-desc="" bounds="[0,400][1080,500]" /></hierarchy>'


def test_tap_text_until_stops_when_target_screen_appears(ex, adb):
    adb.shell_outputs[UI_DUMP] = [UI_XML.format(plain=""), PICKER_XML]
    assert run(ex, action="tap_text", text="清除字表", until="Files in Download")["success"] is True
    assert len(adb.of("tap")) == 1


def test_tap_text_taps_again_when_the_tap_was_dropped(ex, adb):
    # 系統忙碌時點擊可能被丟掉（InputDispatcher：No new touched window）：等不到目標畫面且按鈕還在就再點一次
    settings = UI_XML.format(plain="")
    # 點擊前找按鈕、等目標 UNTIL_CHECKS 次、確認按鈕還在、再點前找按鈕，之後才出現選檔畫面
    adb.shell_outputs[UI_DUMP] = [settings] * (1 + UNTIL_CHECKS + 1 + 1) + [PICKER_XML]
    assert run(ex, action="tap_text", text="清除字表", until="Files in Download")["success"] is True
    assert len(adb.of("tap")) == 2


def test_tap_text_gives_up_after_repeated_dropped_taps(ex, adb):
    adb.queue(UI_DUMP, UI_XML.format(plain=""))
    result = run(ex, action="tap_text", text="清除字表", until="Files in Download")
    assert result["success"] is False
    assert f"點了 {TAP_TRIES} 次" in result["output"]
    assert len(adb.of("tap")) == TAP_TRIES


def test_ui_dump_file_is_removed_after_reading(ex, adb):
    # uiautomator 偶爾印出錯誤（null root node）卻沒寫檔；讀完就刪，下次失敗時才不會讀到上一個畫面
    adb.queue(UI_DUMP, UI_XML.format(plain=""))
    run(ex, action="read_text", contains="輸入法：")
    assert adb.of("shell")[-1][1].endswith("&& rm /sdcard/liukai-ui.xml")


def test_tap_text_stops_retrying_when_the_screen_has_changed(ex, adb):
    # 第一次點擊有效但目標畫面很慢：原本的按鈕已不在畫面上就不再點，交給下一步判定
    settings = UI_XML.format(plain="")
    other = '<hierarchy rotation="0"><node index="0" text="Loading" content-desc="" bounds="[0,400][1080,500]" /></hierarchy>'
    adb.shell_outputs[UI_DUMP] = [settings] + [other] * 20
    assert run(ex, action="tap_text", text="清除字表", until="Files in Download")["success"] is True
    assert len(adb.of("tap")) == 1


def test_ime_state_captures_key_labels_and_punctuation_strip(ex, adb):
    adb.queue(DUMPSYS, state_dump(rowLabels=[["Q", "W"], ["同音", "Z"]], strip=["punct:!"]))
    captured = run(ex, action="ime_state")["captured"]
    assert captured["row_labels"] == [["Q", "W"], ["同音", "Z"]]
    assert captured["strip"] == ["punct:!"]


VOICE = "com.google.android.tts/.VoiceInputMethodService"


def test_current_ime_reads_default_input_method(ex, adb):
    adb.queue("settings get secure default_input_method", "com.hamanpaul.liukai/.ime.LiuKaiImeService\n")
    assert run(ex, action="current_ime")["captured"] == {"ime": "com.hamanpaul.liukai/.ime.LiuKaiImeService"}


def test_current_ime_waits_for_expected_input_method(ex, adb):
    # 語音鍵切換輸入法需要一點時間：等到預期的輸入法成為目前輸入法
    adb.queue("settings get secure default_input_method", "com.hamanpaul.liukai/.ime.LiuKaiImeService\n", "com.hamanpaul.liukai/.ime.LiuKaiImeService\n", VOICE + "\n")
    result = run(ex, action="current_ime", expect=VOICE)
    assert result["success"] is True
    assert result["captured"] == {"ime": VOICE}


def test_current_ime_gives_up_waiting(ex, adb):
    adb.queue("settings get secure default_input_method", "com.hamanpaul.liukai/.ime.LiuKaiImeService\n")
    result = run(ex, action="current_ime", expect=VOICE)
    assert result["success"] is False
    assert VOICE in result["output"]


def test_tap_key_without_ack_does_not_wait_for_the_ime(ex, adb):
    # 語音鍵會切換到其他輸入法，liu-kai 的狀態可能再也讀不到：ack: false 時點完就結束
    adb.queue(DUMPSYS, state_dump(keys={"voice": {"x": 1000, "y": 2200, "w": 80, "h": 150}}, touches=4))
    result = run(ex, action="tap_key", key="voice", ack=False)
    assert result["success"] is True
    assert adb.of("tap") == [("tap", 1040, 2275)]
    assert len([c for c in adb.of("shell") if c[1].startswith(DUMPSYS)]) == 1


PREF = ("com.hamanpaul.liukai.DEBUG_PREF", "com.hamanpaul.liukai/.debug.DebugPrefReceiver")


def test_pref_sets_one_value_through_debug_receiver(ex, adb):
    result = run(ex, action="pref", key="number_row", value="true")
    assert result["success"] is True
    assert adb.of("broadcast") == [("broadcast", *PREF, {"key": "number_row", "value": "true"})]


def test_pref_reset_and_failure(ex, adb):
    run(ex, action="pref", reset=True)
    assert adb.of("broadcast")[-1] == ("broadcast", *PREF, {"reset": "true"})
    adb.shell_outputs["#broadcast"] = [(0, None)]
    result = run(ex, action="pref", key="x", value="y")
    assert result["success"] is False
    assert "設定偏好失敗" in result["output"]


KEY_G = {"g": {"x": 500, "y": 2300, "w": 100, "h": 100}}


def test_touch_key_down_holds_and_up_releases(ex, adb):
    # 按住時才看得到按鍵預覽：down 不等輸入法回應（沒有放開），up 等輸入法處理完
    adb.queue(DUMPSYS, state_dump(keys=KEY_G))
    assert run(ex, action="touch_key", key="g", phase="down")["success"] is True
    assert adb.of("motionevent") == [("motionevent", "DOWN", 550, 2350)]
    adb.queue(DUMPSYS, state_dump(keys=KEY_G, touches=0), state_dump(keys=KEY_G, touches=1))
    assert run(ex, action="touch_key", key="g", phase="up")["success"] is True
    assert adb.of("motionevent")[-1] == ("motionevent", "UP", 550, 2350)


def test_touch_key_cancel_sends_cancel_and_waits_for_dispatch(ex, adb):
    adb.queue(DUMPSYS, state_dump(keys=KEY_G, touches=0), state_dump(keys=KEY_G, touches=1))

    result = run(ex, action="touch_key", key="g", phase="cancel")

    assert result["success"] is True
    assert adb.of("motionevent") == [("motionevent", "CANCEL", 550, 2350)]


def test_swipe_key_moves_horizontally_from_key_center(ex, adb):
    adb.queue(DUMPSYS, state_dump(keys={"space": {"x": 300, "y": 2300, "w": 400, "h": 100}}))
    assert run(ex, action="swipe_key", key="space", dx=-300, duration_ms=800)["success"] is True
    assert adb.of("swipe") == [("swipe", 500, 2350, 200, 2350, 800)]

def test_try_area_scrolls_when_below_visible_settings(ex, adb):
    missing = '<hierarchy rotation="0"></hierarchy>'
    visible = '<hierarchy rotation="0"><node text="" content-desc="try_area" bounds="[0,120][1080,240]" /></hierarchy>'
    adb.shell_outputs[UI_DUMP] = [missing, visible, visible]
    assert run(ex, action="tap_field", field="try_area")["success"] is True
    assert adb.of("swipe") == [("swipe", 540, 1920, 540, 800, 400)]
    assert adb.of("tap") == [("tap", 540, 180)]


def test_try_area_does_not_scroll_when_visible(ex, adb):
    visible = '<hierarchy rotation="0"><node text="" content-desc="try_area" bounds="[0,120][1080,240]" /></hierarchy>'
    adb.shell_outputs[UI_DUMP] = [visible]
    assert run(ex, action="tap_field", field="try_area")["success"] is True
    assert adb.of("swipe") == []


def test_try_area_gives_up_after_bounded_scroll(ex, adb):
    adb.shell_outputs[UI_DUMP] = ['<hierarchy rotation="0"></hierarchy>']
    result = run(ex, action="tap_field", field="try_area")
    assert result["success"] is False
    assert len(adb.of("swipe")) == 4


def test_picker_scroll_finds_offscreen_document(ex, adb):
    missing = '<hierarchy rotation="0"></hierarchy>'
    visible = '<hierarchy rotation="0"><node text="target.txt" content-desc="" bounds="[0,120][1080,240]" /></hierarchy>'
    adb.shell_outputs[UI_DUMP] = [missing, visible]
    result = run(ex, action="wait_text", contains="target.txt", scroll=True)
    assert result["success"] is True
    assert result["captured"] == {"text": "target.txt"}
    assert adb.of("swipe") == [("swipe", 540, 1920, 540, 800, 400)]


def test_picker_scroll_stops_at_end_when_document_missing(ex, adb):
    adb.shell_outputs[UI_DUMP] = ['<hierarchy rotation="0"></hierarchy>']
    result = run(ex, action="wait_text", contains="missing.txt", scroll=True)
    assert result["success"] is False
    assert "missing.txt" in result["output"]
    assert "捲動後仍找不到文字" in result["output"]
    assert len(adb.of("swipe")) == 1


def test_picker_scroll_tap_uses_found_document(ex, adb):
    missing = '<hierarchy rotation="0"></hierarchy>'
    visible = '<hierarchy rotation="0"><node text="target.txt" content-desc="" bounds="[0,120][1080,240]" /></hierarchy>'
    adb.shell_outputs[UI_DUMP] = [missing, visible]
    assert run(ex, action="tap_text", text="target.txt", scroll=True)["success"] is True
    assert adb.of("tap") == [("tap", 540, 180)]


def test_picker_scroll_has_absolute_bound_for_changing_pages(ex, adb):
    adb.shell_outputs[UI_DUMP] = [f'<hierarchy rotation="0"><node text="{i}" content-desc="" bounds="[0,0][1,1]" /></hierarchy>' for i in range(17)]
    result = run(ex, action="wait_text", contains="missing.txt", scroll=True)
    assert result["success"] is False
    assert len(adb.of("swipe")) == 17


def test_picker_scroll_tap_rejects_filename_substring(ex, adb):
    wrong = '<hierarchy rotation="0"><node text="target.txt.backup" content-desc="" bounds="[0,120][1080,240]" /></hierarchy>'
    right = '<hierarchy rotation="0"><node text="target.txt" content-desc="" bounds="[0,300][1080,400]" /></hierarchy>'
    adb.shell_outputs[UI_DUMP] = [wrong, right]
    assert run(ex, action="tap_text", text="target.txt", scroll=True)["success"] is True
    assert adb.of("tap") == [("tap", 540, 350)]


API36_BOUND = (
    "  mCurId=com.hamanpaul.liukai/.ime.LiuKaiImeService\n"
    "  mHaveConnection=true\n"
    "  mBoundToMethod=true\n"
    "    packageName=com.hamanpaul.liukai.testhost autofillId=1073741826 fieldId=3\n"
)
IME = "com.hamanpaul.liukai/.ime.LiuKaiImeService"


def test_ime_bound_accepts_api36_format_with_fields_on_separate_lines(ex, adb):
    adb.queue("dumpsys input_method", API36_BOUND)
    assert ex.ime_bound(IME) is True


def test_ime_bound_accepts_component_at_end_of_dump(ex, adb):
    adb.queue("dumpsys input_method", "mBoundToMethod=true\npackageName=com.hamanpaul.liukai.testhost\nmCurId=" + IME)
    assert ex.ime_bound(IME) is True


def test_ime_bound_rejects_component_with_same_prefix(ex, adb):
    adb.queue("dumpsys input_method", API36_BOUND.replace("LiuKaiImeService\n", "LiuKaiImeServiceX\n"))
    assert ex.ime_bound(IME) is False
    adb.queue("dumpsys input_method", API36_BOUND.replace("LiuKaiImeService\n", "LiuKaiImeServiceX mBoundToMethod=true\n"))
    assert ex.ime_bound(IME) is False


def test_ime_bound_rejects_unbound_or_other_host(ex, adb):
    adb.queue("dumpsys input_method", API36_BOUND.replace("mBoundToMethod=true", "mBoundToMethod=false"))
    assert ex.ime_bound(IME) is False
    adb.queue("dumpsys input_method", API36_BOUND.replace("testhost autofillId", "otherhost autofillId"))
    assert ex.ime_bound(IME) is False
    adb.queue("dumpsys input_method", API36_BOUND.replace("testhost autofillId", "testhostX autofillId"))
    assert ex.ime_bound(IME) is False
