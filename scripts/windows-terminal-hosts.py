"""彙整 Windows Terminal／WSL 真實宿主量測：文字比對、Doctor 按鍵耗時與長跑資源。

只放可在 Linux 執行的純邏輯；安裝、送鍵與取樣由 windows/native/tests/run-terminal-hosts.ps1 負責。
統計一律沿用 analyze-windows-input-performance.py，不另算。
"""

import argparse
import csv
from fractions import Fraction
import importlib
import json
from pathlib import Path
import statistics
import sys
import zipfile

analysis = importlib.import_module("analyze-windows-input-performance")
shared = analysis.shared

KEY_DOWN_CODE = 7
STARTUP_KEYS = 10
MIN_KEYS = 1000
MEDIAN_WINDOW = 10
HOSTS = ("wt-powershell", "wt-wsl", "notepad", "textbox")
INTERVALS_MS = (100, 30)
LONG_RUN_PROCESSES = ("WindowsTerminal", "ctfmon", "LiuKaiSettings")
LONG_RUN_METRICS = ("private_bytes", "handles", "cpu_seconds")
# 延遲門檻：啟動段以外看 p99，啟動段看單筆最大；剛好等於門檻算通過。
REST_P99_LIMIT_US = 10_000
STARTUP_MAX_LIMIT_US = 100_000
# 成長門檻：每小時；cpu_seconds 不判定。取樣不足 MIN_GROWTH_MINUTES 時整段多半還在暖機，不評估。
GROWTH_LIMITS_PER_HOUR = {"private_bytes": 1_048_576, "handles": 20}
MIN_GROWTH_MINUTES = 120
# 本腳本不使用慢事件清單；門檻設為 64 位元上限，避免大量按鍵變慢時被分析工具整份拒收。
NO_SLOW_EVENTS_US = analysis.LONG_MAX


def read_key_downs(zip_path):
    """回傳已通過分析工具驗證的報告與該 ZIP 內所有事件。"""
    report = analysis._analyze_zip(Path(zip_path), NO_SLOW_EVENTS_US)
    with zipfile.ZipFile(zip_path) as archive:
        events = analysis._jsonl(archive.read(analysis.EVENTS_ENTRY), True)
    return report, events


def _split_key_downs(events):
    streams = {}
    for event in events:
        if event["eventCode"] == KEY_DOWN_CODE:
            streams.setdefault(event["producerId"], []).append(event)
    startup, rest = [], []
    for producer, members in sorted(streams.items()):
        members.sort(key=lambda event: event["sequence"])
        startup.append({"producerId": producer, "keys": [
            {"order": i + 1, "sequence": e["sequence"], "durationUs": e["durationUs"]}
            for i, e in enumerate(members[:STARTUP_KEYS])]})
        rest.extend(e["durationUs"] for e in members[STARTUP_KEYS:])
    return startup, rest


def _doctor_failures(report, key_count, min_keys):
    if report is None:
        return ["Doctor 匯出無法讀取或未通過分析工具驗證"]
    failures = []
    if key_count == 0:
        failures.append("Doctor 匯出沒有 keyDown 事件")
    elif key_count < min_keys:
        failures.append(f"keyDown 只有 {key_count} 筆，少於 {min_keys}")
    for field in ("sequenceGaps", "declaredGapCount", "dropCount", "knownMissingCount"):
        if report["events"][field]:
            failures.append(f"Doctor 事件 {field}={report['events'][field]}")
    manifest = report["events"].get("zipManifest")
    if not isinstance(manifest, dict):
        failures.append("Doctor 匯出缺少 manifest，無法確認沒有丟筆")
    else:
        for field in ("sequenceGap", "ignoredLines"):
            if manifest.get(field, 0):
                failures.append(f"Doctor manifest {field}={manifest[field]}")
    return failures


def _latency_failures(label, startup, rest):
    """逐宿主逐間隔判定延遲；回傳 (失敗, 實測值)。"""
    startup_max = max((k["durationUs"] for s in startup for k in s["keys"]), default=None)
    p99 = shared.distribution(rest)["p99"] if rest else None
    failures = []
    if startup_max is not None and startup_max > STARTUP_MAX_LIMIT_US:
        failures.append(f"{label} 啟動段最大 {startup_max} µs 超過門檻 {STARTUP_MAX_LIMIT_US} µs")
    if p99 is not None and p99 > REST_P99_LIMIT_US:
        failures.append(f"{label} 啟動段以外 p99 {p99} µs 超過門檻 {REST_P99_LIMIT_US} µs")
    return failures, {"restP99Us": p99, "startupMaxUs": startup_max}


def summarize_run(run, report, events):
    """單一宿主、單一按鍵間隔；任何失敗寫入 failures，不當成零延遲。"""
    failures = []
    if run["actual"] != run["expected"]:
        failures.append(f"文字不符：預期 {run['expected']!r}，讀回 {run['actual']!r}")
    result = {key: run[key] for key in ("host", "interval_ms")}
    result["textMatches"] = run["actual"] == run["expected"]
    if run["latency"]:
        startup, rest = _split_key_downs(events)
        key_count = sum(len(s["keys"]) for s in startup) + len(rest)
        doctor_failures = _doctor_failures(report, key_count, run["min_keys"])
        failures += doctor_failures
        label = f"{run['host']}@{run['interval_ms']}ms"
        latency_failures, measured = _latency_failures(label, startup, rest)
        failures += latency_failures
        if report is not None and key_count and not rest and not doctor_failures:
            failures.append(f"{label} 沒有啟動段以外的樣本，無法判定 p99")
        result.update(latency="doctor", keyDownCount=key_count, startup=startup,
                      rest={"N": len(rest), **shared.distribution(rest)},
                      thresholds={"restP99Us": REST_P99_LIMIT_US, "startupMaxUs": STARTUP_MAX_LIMIT_US},
                      measured=measured)
    else:
        # 記事本沒有宣告欄位種類，Doctor 不留每鍵資料。
        result.update(latency="none", note="沒有延遲資料：只驗證全文正確")
    result["failures"] = failures
    return result


def summarize_all(runs, require_all=False):
    failures = [f"{r['host']}@{r['interval_ms']}ms：{f}" for r in runs for f in r["failures"]]
    if not runs:
        failures.append("沒有任何量測結果")
    if require_all:
        seen = {(r["host"], r["interval_ms"]) for r in runs}
        failures += [f"缺少 {host}@{interval}ms" for host in HOSTS for interval in INTERVALS_MS
                     if (host, interval) not in seen]
    return {"format": "liukai-windows-terminal-hosts", "schemaVersion": 1,
            "outcome": "FAIL" if failures else "PASS", "failures": failures, "runs": runs}


def check_batches(batches, minutes):
    failures = [f"第 {b['minute']} 分鐘文字不符：預期 {b['expected']!r}，讀回 {b['actual']!r}"
                for b in batches if b["actual"] != b["expected"]]
    if len(batches) < minutes:
        failures.append(f"文字批次只有 {len(batches)} 筆，少於 {minutes} 分鐘")
    return failures


def _growth(mine, intact):
    """後半段成長：(末 10 分鐘中位數 − 第 T//2 分鐘起 10 分鐘中位數) ÷ 經過的小時數。

    只用後半段是因為前段是暖機，首末相減會把暖機當成成長。
    """
    total = len(mine)
    result = {}
    for metric, limit in GROWTH_LIMITS_PER_HOUR.items():
        entry = {"thresholdPerHour": limit}
        if total < MIN_GROWTH_MINUTES:
            entry.update(status="notEvaluated",
                         reason=f"取樣只有 {total} 分鐘，少於 {MIN_GROWTH_MINUTES} 分鐘，暖機尚未結束，不評估成長")
        elif not intact:
            entry.update(status="notEvaluated", reason="取樣不連續、程序消失或 pid 改變，不計算成長")
        else:
            half = total // 2
            early = Fraction(statistics.median(r[metric] for r in mine[half:half + MEDIAN_WINDOW]))
            late = Fraction(statistics.median(r[metric] for r in mine[-MEDIAN_WINDOW:]))
            per_hour = (late - early) * 60 / (total - MEDIAN_WINDOW - half)
            entry.update(status="evaluated", windowStartMinute=half, windowMinutes=MEDIAN_WINDOW,
                         halfMedian=float(early), lastMedian=float(late), perHour=float(per_hour),
                         exceeds=per_hour > limit)
        result[metric] = entry
    return result


def check_long_run(rows, minutes):
    """逐程序檢查連續性、pid 與存活，算首末視窗的中位數與後半段資源成長。"""
    failures, medians, growth = [], {}, {}
    for name in LONG_RUN_PROCESSES:
        mine = sorted((r for r in rows if r["process"] == name), key=lambda r: r["minute"])
        if not mine:
            failures.append(f"{name} 沒有任何取樣")
            continue
        before = len(failures)
        gone = [r["minute"] for r in mine if not r["present"]]
        if gone:
            failures.append(f"{name} 在第 {gone[0]} 分鐘消失")
        pids = {r["pid"] for r in mine if r["present"]}
        if len(pids) > 1:
            failures.append(f"{name} 的 pid 改變：{sorted(pids)}")
        if [r["minute"] for r in mine] != list(range(len(mine))):
            failures.append(f"{name} 的取樣不連續，不得拼接多次執行")
        if len(mine) < minutes:
            failures.append(f"{name} 只有 {len(mine)} 分鐘取樣，少於 {minutes}")
        growth[name] = _growth(mine, len(failures) == before)
        for metric, entry in growth[name].items():
            if entry.get("exceeds"):
                failures.append(f"{name} {metric} 每小時成長 {entry['perHour']:.2f} "
                                f"超過門檻 {entry['thresholdPerHour']}")
        window = min(MEDIAN_WINDOW, len(mine) // 2)
        medians[name] = {metric: {
            "window": window,
            "first": statistics.median(r[metric] for r in mine[:window]) if window else None,
            "last": statistics.median(r[metric] for r in mine[-window:]) if window else None,
        } for metric in LONG_RUN_METRICS}
    return {"failures": failures, "medians": medians, "growth": growth}


def _load_csv(path):
    with open(path, newline="", encoding="utf-8") as source:
        return [{"minute": int(r["minute"]), "process": r["process"], "pid": int(r["pid"]),
                 "present": int(r["present"]), "private_bytes": int(r["private_bytes"]),
                 "handles": int(r["handles"]), "cpu_seconds": float(r["cpu_seconds"])}
                for r in csv.DictReader(source)]


def _summarize_command(args):
    runs = []
    for spec in json.loads(args.runs.read_text(encoding="utf-8")):
        report = events = None
        if spec["latency"]:
            try:
                report, events = read_key_downs(spec["doctor_zip"])
            except (OSError, ValueError, RuntimeError, EOFError, KeyError, zipfile.BadZipFile):
                report, events = None, []
        runs.append(summarize_run(spec, report, events or []))
    summary = summarize_all(runs, require_all=args.require_all)
    args.out.write_text(json.dumps(summary, ensure_ascii=False, indent=2), encoding="utf-8")
    return summary["failures"]


def _long_run_command(args):
    result = check_long_run(_load_csv(args.csv), args.minutes)
    batches = json.loads(args.batches.read_text(encoding="utf-8"))
    result["failures"] += check_batches(batches, args.minutes)
    result["outcome"] = "FAIL" if result["failures"] else "PASS"
    args.out.write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
    return result["failures"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    short = commands.add_parser("summarize")
    short.add_argument("--runs", type=Path, required=True)
    short.add_argument("--out", type=Path, required=True)
    short.add_argument("--require-all", action="store_true")
    short.set_defaults(handler=_summarize_command)
    long_run = commands.add_parser("long-run")
    long_run.add_argument("--csv", type=Path, required=True)
    long_run.add_argument("--batches", type=Path, required=True)
    long_run.add_argument("--minutes", type=int, required=True)
    long_run.add_argument("--out", type=Path, required=True)
    long_run.set_defaults(handler=_long_run_command)
    args = parser.parse_args()
    failures = args.handler(args)
    for failure in failures:
        print(f"FAIL: {failure}", file=sys.stderr)
    raise SystemExit(1 if failures else 0)


if __name__ == "__main__":
    main()
