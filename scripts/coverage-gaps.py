#!/usr/bin/env python3
"""列出 JaCoCo XML 報表中未覆蓋的行與分支。

用法：scripts/coverage-gaps.py <jacoco.xml>...
每個來源檔印出：未覆蓋行（mi>0）與部分覆蓋分支（mb>0）的行號，最後印總計。
全部 100% 時結束碼為 0，否則為 1。
"""
import sys
import xml.etree.ElementTree as ET


def report(path: str) -> bool:
    root = ET.parse(path).getroot()
    for package in root.iterfind("package"):
        for source in package.iterfind("sourcefile"):
            lines = [(line.get("nr"), *(int(line.get(key)) for key in ("mi", "mb", "cb")))
                     for line in source.iterfind("line")]
            missed_lines = [number for number, missed, _, _ in lines if missed > 0]
            missed_branches = [f"{number}({missed}/{missed + covered})"
                               for number, _, missed, covered in lines if missed > 0]
            if missed_lines or missed_branches:
                print(f"{package.get('name')}/{source.get('name')}\n  lines: {' '.join(missed_lines) or '-'}\n"
                      f"  branches: {' '.join(missed_branches) or '-'}")
    totals = {counter.get("type"): (int(counter.get("missed")), int(counter.get("covered")))
              for counter in root.iterfind("counter")}
    summaries = []
    for kind in ("LINE", "BRANCH"):
        missed, covered = totals.setdefault(kind, (0, 0))
        summaries.append(f"{kind} {100.0 * covered / max(missed + covered, 1):.1f}% ({missed} missed)")
    print(f"== {path}: {'  '.join(summaries)}")
    return totals["LINE"][0] == totals["BRANCH"][0] == 0


if __name__ == "__main__":
    sys.exit(not all([report(path) for path in sys.argv[1:]]))
