"""地區 target 使用各自的筆跡檔與 IDS，且保留原生來源。"""
from pathlib import Path
import runpy
import subprocess

import pytest


WORK = Path(__file__).resolve().parents[1] / "workloads/decoder"
PIPELINE = runpy.run_path(str(WORK / "engine_pipeline.py"))


@pytest.fixture(scope="module")
def generator(tmp_path_factory):
    return PIPELINE["build"](PIPELINE["ENGINE"] / "gen.cpp", tmp_path_factory.mktemp("bin"),
                             PIPELINE["clean_environment"]())


@pytest.mark.parametrize("target,graphics,code", [
    ("simplified", "graphics-bddc96d.txt", "tdt"),
    ("japanese", "animcjk-5bcfade/graphicsJa.txt", "dtu"),
])
def test_region(generator, tmp_path, target, graphics, code):
    data, inputs = tmp_path / "data", tmp_path / "inputs"
    data.mkdir()
    inputs.mkdir()
    (tmp_path / "out").mkdir()
    (data / "scope.tsv").write_bytes("section\ttext\nSIMPLIFIED\t林\nJAPANESE\t林\n".encode())
    (data / "roots.tsv").write_bytes(
        "root\tkey\tending\trole\n木\tt\tn\t-\n日\td\to\t-\n月\tu\te\t-\n".encode())
    (data / "components.tsv").write_bytes(b"component\tparts\n")
    (inputs / "ids.txt").write_bytes("U+6797\t林\t⿰木木\t⿲木日木[G]\t⿲日木月[J]\n".encode())
    (inputs / "Unihan_IRGSources.txt").write_bytes(b"U+6797\tkTotalStrokes\t8\n")
    (inputs / graphics).parent.mkdir(exist_ok=True)
    (inputs / graphics).write_bytes('{"character":"一","medians":[[[0,0],[100,0]]]}\n'.encode())
    subprocess.run([*generator, "--target", target, "--inputs", inputs, "--data", data,
                    "--out", "out"], cwd=tmp_path, env=PIPELINE["clean_environment"](), check=True)
    rows, sources = tmp_path / "out/rows.tsv", tmp_path / "out/sources.tsv"
    key = f"{target.upper()}\t{code}\t林"
    assert rows.read_text(encoding="utf-8").splitlines()[1:] == [key]
    assert sources.read_text(encoding="utf-8").splitlines()[1:] == [
        f"{key}\t{target.upper()}\t林\tprimary\tnative\tfull.structure"]

    # 同一個共用單根，在兩地可由各自的部件取代。
    (data / "components-G.tsv").write_bytes("component\tparts\n木\t月日\n".encode())
    (data / "components-J.tsv").write_bytes("component\tparts\n木\t日月\n".encode())
    subprocess.run([*generator, "--target", target, "--inputs", inputs, "--data", data,
                    "--out", "out"], cwd=tmp_path, env=PIPELINE["clean_environment"](), check=True)
    code = "uddd" if target == "simplified" else "dduu"
    assert rows.read_text(encoding="utf-8").splitlines()[1:] == [f"{target.upper()}\t{code}\t林"]
    assert f"component.{ord('木')}" in sources.read_text(encoding="utf-8")
