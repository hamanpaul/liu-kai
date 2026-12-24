import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
MODE_MARKERS = {
    "doctor-controller-boundaries": "Doctor Controller real thread/queued consent/serial/recovery/provider boundaries verified:",
    "doctor-export-retry": "Doctor export retry verified:",
    "doctor-local-report-manual": "Doctor manual local report verified:",
    "doctor-local-report": "Doctor local report verified:",
    "settings-boundaries": "Settings boundaries verified:",
}


@unittest.skipUnless(os.name == "posix" and shutil.which("bash") and shutil.which("timeout"),
                     "requires POSIX bash and timeout")
class EmulatorDoctorProbeLoopTests(unittest.TestCase):
    def test_adb_stdin_cannot_consume_remaining_doctor_probe_rows(self):
        source = (ROOT / "scripts/emulator-e2e.sh").read_text(encoding="utf-8")
        start = source.index("  # 本機回報與控制邊界使用真 Activity／DocumentsUI；")
        end = source.index('\n  ADB_EXE="$ADB_EXE" bash "$ROOT/scripts/performance-device-regressions.sh"', start)
        fragment = source[start:end]  # Includes the actual heredoc loop and completion guard.

        def execute(actual_fragment):
            with tempfile.TemporaryDirectory(prefix="doctor-shell-loop-") as directory:
                owned = Path(directory)
                adb = owned / "adb"
                adb.write_text(
                    f"#!{sys.executable}\n"
                    "import os, pathlib, sys\n"
                    f"markers = {MODE_MARKERS!r}\n"
                    "sys.stdin.buffer.read()  # Deliberately consume any inherited loop input.\n"
                    "args = sys.argv[1:]\n"
                    "assert args[:2] == ['-s', 'owned-fake-device']\n"
                    "args = args[2:]\n"
                    "if args[:3] == ['shell', 'am', 'instrument']:\n"
                    "    mode = args[args.index('mode') + 1]\n"
                    "    with open(os.environ['MODE_LOG'], 'a', encoding='utf-8') as log:\n"
                    "        log.write(mode + '\\n')\n"
                    "    print(markers[mode])\n"
                    "    print('INSTRUMENTATION_CODE: -1')\n"
                    "elif args[:2] == ['exec-out', 'run-as']:\n"
                    "    sys.stdout.buffer.write(b'synthetic-shell-transport-ec')\n"
                    "else:\n"
                    "    assert args == ['shell', 'run-as', 'com.hamanpaul.liukai', 'rm', '-f', 'files/coverage.ec']\n",
                    encoding="utf-8",
                )
                adb.chmod(0o700)
                mode_log = owned / "modes.txt"
                environment = dict(os.environ, ADB_EXE=str(adb), SERIAL="owned-fake-device",
                                   COVERAGE_DIR=str(owned), MODE_LOG=str(mode_log))
                prelude = 'set -euo pipefail\nlog() { printf "%s\\n" "$*"; }\nadb() { "$ADB_EXE" -s "$SERIAL" "$@"; }\n'
                result = subprocess.run([shutil.which("bash"), "-c", prelude + actual_fragment],
                                        env=environment, input="", capture_output=True, text=True,
                                        encoding="utf-8", timeout=10, check=False)
                modes = mode_log.read_text(encoding="utf-8").splitlines() if mode_log.exists() else []
                evidence = {path.stem: path.read_bytes() for path in owned.glob("*.ec")}
                return result, modes, evidence

        result, modes, evidence = execute(fragment)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(modes, list(MODE_MARKERS))
        self.assertEqual(set(evidence), set(MODE_MARKERS))
        self.assertTrue(all(evidence.values()))

        # Negative control: removing transport stdin isolation reproduces lost rows.
        broken, consumed_modes, _ = execute(fragment.replace("</dev/null", ""))
        self.assertNotEqual(broken.returncode, 0)
        self.assertEqual(consumed_modes, list(MODE_MARKERS)[:1])


if __name__ == "__main__":
    unittest.main()
