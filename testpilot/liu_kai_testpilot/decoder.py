"""TestPilot host and Android emulator cases for the shared decoder."""
from __future__ import annotations

import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

from testpilot.api import CaseValidationError, OutcomeUnknown, PluginBase, fail, load_cases_dir

DATA = "LIUKAI_BENCH_DATA"
REFERENCE = "LIUKAI_REFERENCE_TSV"
APK = "LIUKAI_REFERENCE_APK"
RELEASE_APK = "LIUKAI_RELEASE_APK"
SETUP = "LIUKAI_REFERENCE_SETUP"
PATCH = "LIUKAI_A2_PATCH"
BASE = "LIUKAI_A2_BASE"
INPUT_FILES = ("inputs/Unihan.zip", "inputs/ids.txt", "inputs/graphics-bddc96d.txt")
STROKE_FILES = ("inputs/animcjk-5bcfade/graphicsZhHant.txt", "inputs/animcjk-5bcfade/graphicsJa.txt")
EXTENSION_FILES = tuple(f"inputs/chise-705448f/IDS-UCS-Ext-{block}.txt" for block in "GHIJ")
UNIHAN, IDS, HANS = INPUT_FILES
HANT, JA = STROKE_FILES
ENGINE_INPUTS = {
    "engine-pipeline": (UNIHAN, IDS),
    "engine-compile": (),
    "engine-nonhan": (),
    "engine-full-rules": (UNIHAN, IDS, HANT),
    "engine-traditional": (UNIHAN, IDS, HANT),
    "engine-simplified": (UNIHAN, IDS, HANS),
    "engine-tw-simplified": (UNIHAN, IDS, HANT, HANS),
    "engine-japanese": (UNIHAN, IDS, JA),
    "engine-release": (UNIHAN, IDS, HANT, HANS, JA, *EXTENSION_FILES),
}
# Only workloads with a separate compare phase receive the reference path.
ENGINE_COMPARE = {"engine-pipeline", "engine-nonhan", "engine-traditional", "engine-simplified",
                  "engine-tw-simplified", "engine-japanese", "engine-release"}
REQUIREMENTS = {
    "contract": (),
    "a2-contract": (),
    "a2-compat": (DATA, REFERENCE, "JAVA_HOME"),
    "a2-rebuild": (DATA, PATCH),
    "han-scope": (DATA,),
    "han-extensions": (DATA,),
    "shortcuts": (DATA, REFERENCE),
    "rules": (DATA,),
    "rules-audit": (DATA, REFERENCE),
    "rules-compare": (DATA, REFERENCE),
    "a2-product": (BASE, REFERENCE, "JAVA_HOME"),
    "android-package": (BASE, "ANDROID_HOME", "JAVA_HOME"),
    "android-release": (APK, RELEASE_APK, "ANDROID_HOME", "JAVA_HOME"),
    "android-upgrade": (APK, RELEASE_APK, "ANDROID_HOME", "JAVA_HOME"),
    "android-profile": (APK, RELEASE_APK, "ANDROID_HOME", "JAVA_HOME"),
    "android-storage": ("ANDROID_HOME",),
    "android-layers": ("LIUKAI_LAYER_INPUTS", "ANDROID_HOME"),
    "windows-layers": ("LIUKAI_LAYER_INPUTS",),
    "reproduce": (DATA,),
    "compare": (DATA, REFERENCE),
    "ranking": (DATA, REFERENCE),
    "layouts": (DATA, REFERENCE),
    "bundle": (DATA, REFERENCE, APK),
    "benchmark": (DATA,),
    "b4": (DATA,),
    "b4-compare": (DATA, REFERENCE),
    "demand": (DATA,),
    "jni": ("JAVA_HOME",),
    "ndk": ("ANDROID_HOME",),
    "android": ("ANDROID_HOME", "JAVA_HOME"),
    "windows": (DATA,),
    "gradle": ("JAVA_HOME",),
    "windows-delta": ("JAVA_HOME",),
    "events": ("JAVA_HOME",),
    "windows-events": (),
    "windows-package": ("LIUKAI_WINDOWS_DIST",),
    "windows-portable": ("LIUKAI_WINDOWS_DIST",),
    "windows-portable-input": ("LIUKAI_WINDOWS_DIST",),
    "windows-sandbox": ("LIUKAI_WINDOWS_DIST", "LIUKAI_WSB"),
    "windows-upgrade": ("LIUKAI_WINDOWS_DIST", "LIUKAI_WSB", SETUP, "WIX_EXE", "WIX_BAL"),
    "control": (DATA, REFERENCE, "JAVA_HOME"),
}
for action, inputs in ENGINE_INPUTS.items():
    REQUIREMENTS[action] = ((DATA,) if inputs else ()) + ((REFERENCE,) if action in ENGINE_COMPARE else ())
REQUIREMENTS["engine-compile"] = ("ANDROID_HOME",)


class Plugin(PluginBase):
    api_version = "2.0"
    name = "liu_kai_decoder"
    version = "1.0.0"

    def register_cli(self, registrar):
        from liu_kai_testpilot.host_cli import register
        register(registrar, self.name)

    def discover_cases(self):
        return load_cases_dir(self.plugin_root / "decoder_cases")

    def validate_case(self, case):
        steps = case["steps"]
        if len(steps) != 1 or steps[0].get("action") not in REQUIREMENTS or "command" in steps[0]:
            raise CaseValidationError("expected one known decoder workload")
        timeout = steps[0].get("timeout")
        if type(timeout) is not int or not 0 < timeout <= 900:
            raise CaseValidationError("expected a timeout in seconds (1..900)")
        for check in case["pass_criteria"]:
            if not isinstance(check, dict) or not check.get("metric") or type(check.get("equals")) is not int:
                raise CaseValidationError("expected metric and integer equals")

    @property
    def root(self):
        return Path(os.environ.get("LIUKAI_REPO", self.plugin_root.parents[1])).resolve()

    def verify_env(self, case, topology):
        action = case["steps"][0]["action"]
        if not (self.root / "testpilot/workloads/decoder/run.py").is_file():
            return fail(case, "FailEnv", "Set LIUKAI_REPO to the Liu-Kai checkout")
        for name in REQUIREMENTS[action]:
            if not os.environ.get(name) or not Path(os.environ[name]).exists():
                return fail(case, "FailEnv", f"Missing {name}")
        if DATA in REQUIREMENTS[action]:
            files = ENGINE_INPUTS.get(action, INPUT_FILES)
            if action == "han-extensions":
                files += EXTENSION_FILES
            if action in ("rules", "rules-audit", "rules-compare", "a2-compat", "a2-rebuild"):
                files += STROKE_FILES
            for filename in files:
                if not (Path(os.environ[DATA]) / filename).is_file():
                    return fail(case, "FailEnv", f"Missing {DATA}/{filename}")
        if action in ("windows", "windows-layers", "windows-delta", "windows-events", "windows-package", "windows-portable",
                      "windows-portable-input", "windows-sandbox", "windows-upgrade", "layouts") and sys.platform != "win32":
            return fail(case, "FailEnv", "Windows with MinGW-w64 required")
        if (action == "windows-portable-input" and os.environ.get("GITHUB_ACTIONS") != "true"
                and not Path(os.environ.get("LIUKAI_WSB", "")).is_file()):
            return fail(case, "FailEnv", "The keyboard hook needs a disposable desktop. Set LIUKAI_WSB.")
        if action in (*ENGINE_INPUTS, "contract", "benchmark", "ranking", "demand", "b4", "b4-compare",
                      "a2-compat", "a2-rebuild", "a2-product", "han-scope", "han-extensions", "jni", "windows", "events",
                      "windows-events", "windows-package", "windows-portable", "windows-layers", "windows-sandbox",
                      "windows-upgrade", "control", "layouts", "shortcuts", "rules", "rules-audit", "rules-compare") and not shutil.which(os.environ.get("CXX", "g++")):
            return fail(case, "FailEnv", "C++17 compiler not found. Set CXX.")
        if action in ("android", "android-storage", "android-upgrade", "android-profile", "android-layers") and not re.fullmatch(
                r"emulator-\d+", os.getenv("LIUKAI_EMULATOR", "")):
            return fail(case, "FailEnv", "Set LIUKAI_EMULATOR to a running Android emulator serial")
        return True

    def execute_step(self, case, step, topology):
        if step["action"] in ("windows-sandbox", "windows-upgrade", "android-upgrade") and case["_attempt_index"] > 1:
            return {"success": False, "output": "Installs run once. Inspect attempt-1 before rerunning."}
        output = Path(case["_artifact_dir"]).resolve() / f"attempt-{case['_attempt_index']}"
        output.mkdir(parents=True, exist_ok=False)
        cmd = [sys.executable, "-B", "-I", "-X", "utf8", "testpilot/workloads/decoder/run.py",
               step["action"], str(output)]
        env = os.environ.copy()
        for key in (DATA, REFERENCE, APK, RELEASE_APK, PATCH, BASE, SETUP, "LIUKAI_LAYER_INPUTS"):
            if key in REQUIREMENTS[step["action"]]:
                env[key] = str(Path(env[key]).resolve())
            else:
                env.pop(key, None)
        try:
            run = subprocess.run(cmd, cwd=self.root, env=env, capture_output=True, timeout=step["timeout"])
        except subprocess.TimeoutExpired as exc:
            raise OutcomeUnknown("decoder workload timed out") from exc
        if run.returncode:
            # Never echo interpreter diagnostics containing a private reference path.
            if REFERENCE in env or PATCH in env:
                diagnostic = "Check public input hashes and offline reference or patch version"
            else:
                diagnostic = run.stderr.decode("utf-8", "replace")[:1600].strip()
            comment = f"Decoder workload exited with code {run.returncode}"
            if diagnostic:
                comment += f": {diagnostic}"
            fail(case, "FailTest", comment)
            return {"success": False, "output": diagnostic}
        metrics = json.loads((output / "metrics.json").read_bytes())
        return {"success": True, "metrics": metrics, "output": json.dumps(metrics, sort_keys=True)}

    def evaluate(self, case, results):
        metrics = results["steps"][case["steps"][0]["id"]]["metrics"]
        for check in case["pass_criteria"]:
            key, expected = check["metric"], check["equals"]
            actual = metrics.get(key)
            if type(actual) is not int or actual != expected:
                return fail(case, "FailTest", f"{key} expected {expected}, got {actual}")
        return True
