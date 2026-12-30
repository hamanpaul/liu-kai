"""核對日文新字體的欠帳及多產。"""
from pathlib import Path
import runpy


def run(tmp, output, *, reference):
    run_region = runpy.run_path(str(Path(__file__).with_name("engine_simplified.py")))["run_region"]
    return run_region(tmp, output, "japanese", "animcjk-5bcfade/graphicsJa.txt",
                      "60d53220b3b09935c912a8cf1b7d3ba256af0803b7b0abb3b1bb1ba5f1c3e795",
                      reference=reference)
