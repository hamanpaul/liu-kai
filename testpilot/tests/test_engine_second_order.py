"""以合成列檢查獨立排序、權重和過時覆寫。"""
import os
from pathlib import Path
import subprocess

import pytest


ENGINE = Path(__file__).resolve().parents[2] / "shared/decoder/engine"
T = "TRADITIONAL"
RULES = "section\tcode\top\ttext\trank\tcount\tvalue\n"
DICT = "section\tcode\ttext\tfreq\torder\n"


@pytest.fixture(scope="module")
def order_program(tmp_path_factory):
    path = tmp_path_factory.mktemp("engine-order-bin") / ("order.exe" if os.name == "nt" else "order")
    subprocess.run([os.environ.get("CXX", "g++"), "-std=c++17", "-Wall", "-Wextra", "-Werror",
                    "-pedantic-errors", ENGINE / "order.cpp", "-o", path],
                   capture_output=True, check=True)
    return path


@pytest.fixture
def order(order_program, tmp_path):
    def invoke(overrides, *, rows=None, readings="U+7532\tkHanyuPinlu\tjiǎ(4) jiá(2)\n",
               mappings="U+4E59\tkBigFive\tA441\nU+7532\tkBigFive\tC9A1\n"):
        inputs = tmp_path / "inputs"
        inputs.mkdir()
        (inputs / "Unihan_Readings.txt").write_bytes(readings.encode())
        (inputs / "Unihan_OtherMappings.txt").write_bytes(mappings.encode())
        rows_file = tmp_path / "rows.tsv"
        rules_file = tmp_path / "order.tsv"
        output = tmp_path / "dictionary.tsv"
        if rows is None:
            rows = f"{T}\tb\t甲\n{T}\tc\t字\n{T}\ta\t \n{T}\tb\t乙\nSIMPLIFIED\tb\t乙\n"
        rows_file.write_bytes(("section\tcode\ttext\n" + rows).encode())
        rules_file.write_bytes((RULES + overrides).encode())
        proc = subprocess.run([order_program, "--rows", rows_file, "--rules", rules_file,
                               "--inputs", inputs, "--out", output], capture_output=True)
        return proc, output

    return invoke


def test_all_operations_keep_section_and_same_code_ranks(order):
    rules = (f"{T}\tb\trank\t甲\t0\t-\t-\n{T}\tb\trank\t乙\t1\t-\t-\n"
             f"{T}\tb\tplace\t-\t1\t1\t3\n{T}\tb\thead\t-\t-\t-\t90\n"
             f"{T}\tb\tfreq\t乙\t-\t-\t77\n")
    result, output = order(rules)
    assert result.returncode == 0, result.stderr
    expected = (f"{T}\ta\t \t100\t0\n{T}\tb\t甲\t90\t1\n{T}\tc\t字\t100\t2\n"
                f"{T}\tb\t乙\t77\t3\nSIMPLIFIED\tb\t乙\t98\t0\n")
    assert output.read_bytes() == (DICT + expected).encode()


def test_category_then_full_code_and_unihan_frequency(order):
    result, output = order(
        "", rows=f"{T}\tb\t乙\n{T}\tb\t甲\n{T}\tb\t字\n{T}\tbb\t乙\n",
        mappings="U+4E59\tkBigFive\tA441\nU+7532\tkBigFive\tA442\nU+5B57\tkBigFive\tA443\n",
    )
    assert result.returncode == 0, result.stderr
    expected = f"{T}\tb\t甲\t100\t0\n{T}\tb\t字\t99\t1\n{T}\tb\t乙\t98\t2\n{T}\tbb\t乙\t100\t3\n"
    assert output.read_bytes() == (DICT + expected).encode()


@pytest.mark.parametrize("rules", [
    f"{T}\tz\thead\t-\t-\t-\t80\n",
    f"{T}\tb\trank\t乙\t0\t-\t-\n",
    f"{T}\tb\trank\t乙\t0\t-\t-\n{T}\tb\trank\t甲\t1\t-\t-\n",
    f"{T}\tb\trank\t甲\t0\t-\t-\n{T}\tb\trank\t甲\t1\t-\t-\n",
    f"{T}\tb\tplace\t-\t1\t2\t2\n",
    f"{T}\tb\tplace\t-\t1\t1\t4\n",
    f"{T}\tb\tplace\t-\t1\t1\t0\n",
    f"{T}\tb\tplace\t-\t0\t1\t1\n",
    f"{T}\tb\tplace\t-\t1\t1\t3\n" * 2,
    f"{T}\tb\tplace\t-\t1\t1\t3\n{T}\ta\tplace\t-\t0\t1\t3\n",
    f"{T}\tb\thead\t-\t-\t-\t100\n",
    f"{T}\tb\thead\t-\t-\t-\t128\n",
    f"{T}\tb\tfreq\t甲\t-\t-\t99\n",
    f"{T}\tb\tfreq\t字\t-\t-\t34\n",
])
def test_order_rejects_inapplicable_overrides(order, rules):
    result, output = order(rules)
    assert result.returncode == 2
    assert not output.exists()
