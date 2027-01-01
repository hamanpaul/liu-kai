"""Thala 出貨 gate：TestPilot plugin 的 pytest 子集，加上 Gradle 單元測試、覆蓋率門檻與 debug 建置。

worktree-exec 會把 Python 與 shell 子程序判為失敗，所以 pytest 在同一個程序執行，Gradle 直接由 java 啟動。
需要另開 Python 的測試、Windows 建置與模擬器 E2E 不在此處，由 PR 的 GitHub CI 和發版驗收負責。
"""
from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

# 會另開 Python 子程序的測試檔，PR 的 CI 仍跑全部測試。
SPAWNS_PYTHON = (
    "test_engine_s4_traditional.py",
    "test_engine_second_layers.py",
    "test_engine_second_pipeline.py",
)
GRADLE_TASKS = (":core:check", ":cli:check", ":app:testDebugUnitTest", ":app:assembleDebug")


def run_pytest(root: Path) -> int:
    import pytest

    tests = root / "testpilot" / "tests"
    sys.path.insert(0, str(root / "testpilot"))
    import liu_kai_testpilot  # noqa: F401  確認載入的是這個 worktree 的版本

    missing = [name for name in SPAWNS_PYTHON if not (tests / name).is_file()]
    if missing:
        print(f"排除清單過期，找不到 {missing}", file=sys.stderr)
        return 2
    with tempfile.TemporaryDirectory(prefix="lkg-") as base:
        # 子集達不到全套的覆蓋率門檻，門檻由 CI 把關。
        return int(pytest.main([
            "-q", "-c", str(root / "testpilot" / "pyproject.toml"), "--no-cov", "-p", "no:cacheprovider",
            f"--basetemp={base}/t", *(f"--ignore={tests / name}" for name in SPAWNS_PYTHON), str(tests),
        ]))


def gradle_command(root: Path) -> list[str]:
    java_home = os.environ.get("JAVA_HOME")
    java = str(Path(java_home) / "bin" / "java") if java_home else shutil.which("java")
    if not java:
        raise SystemExit("找不到 Java 17，請設定 JAVA_HOME")
    installed = os.environ.get("GRADLE_HOME")
    if installed:
        # 部署環境已備妥與 wrapper 同版的 Gradle 時直接使用，省去每次下載。
        jars = sorted(Path(installed, "lib").glob("gradle-gradle-cli-main-*.jar"))
        pinned = (root / "gradle/wrapper/gradle-wrapper.properties").read_text(encoding="utf-8")
        if len(jars) == 1 and f"gradle-{jars[0].stem.rsplit('-', 1)[1]}-bin.zip" in pinned:
            return [java, "-Xmx64m", "-cp", str(jars[0]), "org.gradle.launcher.GradleMain"]
    wrapper = root / "gradle/wrapper/gradle-wrapper.jar"
    return [java, "-Xmx64m", "-cp", str(wrapper), "org.gradle.wrapper.GradleWrapperMain"]


def run_gradle(root: Path) -> int:
    # 容器的執行帳號可能沒有 passwd 資料，Java 會算不出 user.home，所以明確指定。
    home = Path(os.environ["HOME"]).resolve()
    environment = {
        **os.environ,
        "ANDROID_USER_HOME": str(home / ".android"),
        "GRADLE_USER_HOME": os.environ.get("GRADLE_USER_HOME", str(home / ".gradle")),
    }
    (home / ".android").mkdir(parents=True, exist_ok=True)
    return subprocess.run(
        [*gradle_command(root), f"-Duser.home={home}", "--no-daemon", "--max-workers=4", "--console=plain",
         *GRADLE_TASKS],
        cwd=root, env=environment, check=False,
    ).returncode


def main() -> int:
    root = Path(os.environ.get("THALA_GATE_WORKTREE") or Path(__file__).resolve().parents[3]).resolve()
    os.chdir(root)
    return run_pytest(root) or run_gradle(root)
