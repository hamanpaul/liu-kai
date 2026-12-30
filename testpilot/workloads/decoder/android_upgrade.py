"""Offline release APK comparison on an empty, disposable Android emulator."""
import hashlib
import json
import os
from pathlib import Path
import re
import time
from xml.etree import ElementTree

import yaml
from liu_kai_testpilot.adb import Adb
from liu_kai_testpilot.criteria import evaluate
from liu_kai_testpilot.steps import DeviceConfig, StepExecutor
from liu_kai_testpilot.ui import find_node


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def read_toggle(xml):
    # Match the checkbox in the same preference row, never a fixed screen coordinate.
    _, y = find_node(xml, text="自動大寫").rect.center
    states = []
    for node in ElementTree.fromstring(xml).iter("node"):
        if node.get("checkable") == "true":
            _, top, _, bottom = map(int, re.findall(r"-?\d+", node.get("bounds")))
            if top <= y < bottom:
                states.append(node.get("checked"))
    require(states in (["true"], ["false"]), "missing or ambiguous auto-cap preference")
    return states[0]


def upgrade(command, root, output):
    binary, _, serial = command
    adb = Adb(str(binary), serial)
    shell = adb.shell
    config = DeviceConfig(repo_root=str(root))
    ui = StepExecutor(adb, config)
    package, ime = config.app_package, config.ime_component
    host = root / "testhost/build/outputs/apk/debug/testhost-debug.apk"
    before, after = (Path(os.environ[k]) for k in ("LIUKAI_REFERENCE_APK", "LIUKAI_RELEASE_APK"))
    cases = root / "testpilot/liu_kai_testpilot/cases"

    def step(action, **args):
        result = ui.execute(dict(action=action, **args))
        require(result["success"], f"{phase} failed at {action}: {result['output']}")
        return result

    def check_input(name):
        spec = yaml.safe_load((cases / (name + ".yaml")).read_text(encoding="utf-8"))
        step("launch_host")
        step("tap_field", field="plain")
        step("await_bound")
        ui.shown_state()
        # Production APKs have no debug receiver or touch trace. Keep all text checks.
        rows = {}
        for item in spec["steps"]:
            if item["action"] != "touch_trace":
                rows[item["id"]] = step(**item)
        checks = [c for c in spec["pass_criteria"] if not c["field"].startswith("trace-")]
        passed, _ = evaluate(checks, {"steps": rows})
        require(passed, f"{phase} failed {name}")
        return {key: row["captured"]["timing"]["host_down_intervals_ms"]
                for key, row in rows.items() if "timing" in row["captured"]}

    # emulator() has already checked the serial, qemu and boot state. Never clear
    # existing apps or settings to create a passing test environment.
    require(host.is_file(), "build :testhost:assembleDebug first")
    require(not shell("pm list packages -u " + package).strip(), "empty test emulator required")
    require(shell("settings get global airplane_mode_on").strip() == "1" and
            shell("settings get global wifi_on").strip() == "0", "offline emulator required")
    adb.install(str(host))
    shell("settings put secure show_ime_with_hard_keyboard 1")
    for phase, apk in (("baseline", before), ("candidate", after)):
        adb.install(str(apk))
        installed = shell("pm path " + package).strip()
        require(re.fullmatch(r"package:/data/app/[A-Za-z0-9_.~+=/-]+\.apk", installed), "package path")
        sha = hashlib.sha256(apk.read_bytes()).hexdigest()
        require(shell("sha256sum " + installed[8:]).split()[0] == sha, "installed APK mismatch")
        identity = re.search(r"^package:" + re.escape(package) + r" uid:(\d+)$",
                             shell("pm list packages -U " + package), re.M)
        require(identity, "package UID missing")
        if phase == "baseline":
            uid = identity[1]
            shell("ime enable " + ime)
            shell("ime set " + ime)
        else:
            require(identity[1] == uid, "UID changed on upgrade")
        for _ in range(20):
            if shell("settings get secure default_input_method").strip() == ime:
                break
            time.sleep(.5)
        else:
            raise ValueError("input method not retained")
        check_input("hw-a2-product")
        intervals = check_input("real-chinese-fast-order-control")
        pss = re.search(r"TOTAL PSS:\s*(\d+)", shell("dumpsys meminfo " + package))
        require(pss, "PSS missing")
        step("launch_settings")
        step("tap_text", text="嘸蝦米鍵盤設定", until="自動大寫")
        value = read_toggle(ui.ui_xml())
        if phase == "baseline":
            step("tap_text", text="自動大寫")
            expected = read_toggle(ui.ui_xml())
            require(value != expected, "failed to change auto-cap")
        else:
            require(value == expected, "auto-cap reset on upgrade")
        adb.keyevent("KEYCODE_BACK", "KEYCODE_BACK")
        (output / (phase + ".json")).write_text(json.dumps({
            "apk_sha256": sha, "post_input_pss_kib": int(pss[1]), "host_intervals_ms": intervals,
        }), encoding="utf-8")
    return {"input_checks": 2, "settings_preserved": 1, "offline": 1}
