"""One synthetic contract for the Windows adapter and Android JNI engine."""
from pathlib import Path
import runpy


ROOT = Path(__file__).resolve().parents[3]
CONTRACT = ROOT / "shared/testdata/decoder/layers.tsv"


def fixture(tmp):
    compiler = runpy.run_path(str(ROOT / "shared/decoder/compile_index.py"))
    lines = CONTRACT.read_text(encoding="utf-8").splitlines()[1:]
    for layer, name, encoder in (("base", "dictionary", "encode"), ("extra", "overflow", "encode_overflow")):
        tables = {m: [] for m in compiler["MODES"]}
        for line in lines:
            mode, operation, code, texts = line.split("\t")
            if operation == layer:
                rows = tables[compiler["MODES"][int(mode)]]
                for text in texts:
                    rows.append((compiler["key"](code), ord(text), 0, len(rows), len(code)))
        (tmp / (name + ".a2")).write_bytes(compiler[encoder](tables))
    return CONTRACT
