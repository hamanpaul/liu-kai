"""地區 target 使用各自的筆跡檔與 IDS，且保留原生來源。"""
from hashlib import sha256
from pathlib import Path
import json
import runpy
import subprocess
from zipfile import ZipFile

import pytest


WORK = Path(__file__).resolve().parents[1] / "workloads/decoder"
PIPELINE = runpy.run_path(str(WORK / "engine_pipeline.py"))
STAGE_REGION = runpy.run_path(str(WORK / "engine_simplified.py"))["stage_region"]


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

    (data / "roots-G.tsv").write_bytes("root\tkey\tending\n日\ta\tp\n".encode())
    (data / "roots-J.tsv").write_bytes("root\tkey\tending\n日\tb\tl\n".encode())
    (data / "scope.tsv").write_bytes("section\ttext\nSIMPLIFIED\t日\nJAPANESE\t日\n".encode())
    subprocess.run([*generator, "--target", target, "--inputs", inputs, "--data", data,
                    "--out", "out"], cwd=tmp_path, env=PIPELINE["clean_environment"](), check=True)
    code = "ap" if target == "simplified" else "bl"
    assert rows.read_text(encoding="utf-8").splitlines()[1:] == [f"{target.upper()}\t{code}\t日"]


@pytest.mark.parametrize("ids,reverse,expected", [
    ("⿰木木[J]\t⿰木日[T]", False, "tdo"),
    ("⿰木木[J]\t⿰木日[T]", True, "ttn"),
    ("⿰木木[J]\t⿰木日[T]\t⿰木月[G]", False, "ttn"),
    ("⿰木月[J]\t⿰木日[T]", False, "tue"),
])
def test_local_stroke_evidence(generator, tmp_path, ids, reverse, expected):
    (tmp_path / "scope.tsv").write_bytes("section\ttext\nJAPANESE\t林\n".encode())
    (tmp_path / "roots.tsv").write_bytes(
        "root\tkey\tending\trole\n木\tt\tn\t-\n日\td\to\t-\n月\tu\te\t-\n".encode())
    (tmp_path / "components.tsv").write_bytes(b"component\tparts\n")
    (tmp_path / "ids.txt").write_bytes(f"U+6797\t林\t{ids}\n".encode())
    (tmp_path / "Unihan_IRGSources.txt").write_bytes(b"U+6797\tkTotalStrokes\t2\n")
    graphics = tmp_path / "animcjk-5bcfade/graphicsJa.txt"
    graphics.parent.mkdir()
    horizontal = [[0, 100], [100, 100]]
    vertical = [[-50 if reverse else 200, y] for y in (100, 0)]
    paths = {"木": [horizontal], "日": [vertical], "月": [vertical], "林": [horizontal, vertical]}
    graphics.write_bytes("".join(json.dumps({"character": c, "medians": lines}, ensure_ascii=False) + "\n"
                                 for c, lines in paths.items()).encode())
    subprocess.run([*generator, "--target", "japanese", "--inputs", ".", "--data", ".", "--out", "out"],
                   cwd=tmp_path, env=PIPELINE["clean_environment"](), check=True)
    assert (tmp_path / "out/rows.tsv").read_text(encoding="utf-8").splitlines()[1:] == [
        f"JAPANESE\t{expected}\t林"]


@pytest.mark.parametrize("target,graphics", [
    ("simplified", "graphics-bddc96d.txt"),
    ("japanese", "animcjk-5bcfade/graphicsJa.txt"),
])
def test_region_shortcuts(generator, tmp_path, monkeypatch, target, graphics):
    origin, public = tmp_path / "engine/data", tmp_path / "public/inputs"
    work = tmp_path / "generation"
    data, inputs = work / "data", work / "inputs"
    for folder in (origin, public, data, inputs):
        folder.mkdir(parents=True)
    (origin / "scope.tsv").write_bytes(
        "section\ttext\r\nTRADITIONAL\t林\r\nSIMPLIFIED\t林\r\nJAPANESE\t林\r\n".encode())
    (origin / "roots.tsv").write_bytes("root\tkey\tending\trole\n木\tt\tn\t-\n".encode())
    (origin / "components.tsv").write_bytes(b"component\tparts\n")
    (origin / "mappings.tsv").write_bytes((
        "rule_id\troots\tkeys\ttail\tposition\tmodes\n"
        "fast.1\t木木\th\ta\tany\tGJ\n"
        "fast.2\t木木\ts\te\tany\tTGJ\n"
        "alt.3\t木木\tab\t-\tany\tG\n"
        "alt.4\t木木\tcd\t-\tany\tJ\n"
        "fast.5\t木木\tz\te\tany\tT\n"
    ).encode())
    (origin / "shortcuts.tsv").write_bytes(
        "section\ttext\tstyle\nSIMPLIFIED\t林\tstyle.drop\nJAPANESE\t林\tstyle.htv\n".encode())
    (origin / "literal.tsv").write_bytes((
        "section\tcode\ttext\treason\nTRADITIONAL\tq\t林\tt\n"
        "SIMPLIFIED\tx\t林\tg\nJAPANESE\ty\t林\tj\n"
    ).encode())
    (origin / "exclude.tsv").write_bytes("section\tcode\ttext\treason\nSIMPLIFIED\tse\t林\ttest\n".encode())
    (origin / "order.tsv").write_bytes(b"not part of generation\n")
    (public / "ids.txt").write_bytes("U+6797\t林\t⿰木木\n".encode())
    (public / graphics).parent.mkdir(exist_ok=True)
    (public / graphics).write_bytes('{"character":"一","medians":[[[0,0],[100,0]]]}\n'.encode())
    files = {
        "Unihan_IRGSources.txt": b"U+6797\tkTotalStrokes\t8\n",
        "Unihan_OtherMappings.txt": b"U+6797\tkBigFive\tA440\n",
        "Unihan_Variants.txt": b"U+7532\tkSimplifiedVariant\tU+4E59\n",
    }
    with ZipFile(public / "Unihan.zip", "w") as archive:
        for name, content in files.items():
            archive.writestr(name, content)
        archive.writestr("Unihan_Readings.txt", b"# unrelated\n")
    monkeypatch.setenv("LIUKAI_BENCH_DATA", str(public.parent))
    hashes = {name: sha256((public / name).read_bytes()).hexdigest() for name in PIPELINE["PUBLIC_HASHES"]}
    pipeline = dict(PIPELINE, ENGINE=origin.parent, PUBLIC_HASHES=hashes)
    STAGE_REGION(pipeline, data, inputs, graphics, sha256((public / graphics).read_bytes()).hexdigest())
    assert {p.name: p.read_bytes() for p in inputs.glob("Unihan_*.txt")} == files
    assert not (data / "order.tsv").exists()
    subprocess.run([*generator, "--target", target, "--inputs", "inputs", "--data", "data", "--out", "out"],
                   cwd=work, env=PIPELINE["clean_environment"](), check=True)

    # 同一字使用兩地共用的縮根、各自的備選與樣式。簡中排除的共用碼須保留在日文。
    expected = {"ttn": ("primary", "full.structure"), "ha": ("shortcut", "shortcut.fast.1")}
    if target == "simplified":
        expected.update(abn=("alternate", "alt.3"), tt=("shortcut", "shortcut.style.drop"),
                        x=("literal", "literal.g"))
    else:
        expected.update(cdn=("alternate", "alt.4"), ttv=("shortcut", "shortcut.style.htv"),
                        y=("literal", "literal.j"), se=("shortcut", "shortcut.fast.2"))
    section = target.upper()
    assert (work / "out/rows.tsv").read_text(encoding="utf-8").splitlines()[1:] == [
        f"{section}\t{code}\t林" for code in sorted(expected)]
    assert (work / "out/sources.tsv").read_text(encoding="utf-8").splitlines()[1:] == [
        f"{section}\t{code}\t林\t{section}\t林\t{kind}\tnative\t{rule}"
        for code, (kind, rule) in sorted(expected.items())]


@pytest.mark.parametrize("name", ["mappings.tsv", "shortcuts.tsv"])
def test_region_rejects_linked_rules(tmp_path, monkeypatch, name):
    origin, data = tmp_path / "data", tmp_path / "staged"
    origin.mkdir()
    data.mkdir()
    (origin / "scope.tsv").touch()
    (origin / name).touch()
    # Windows 未開放建立符號連結的環境也要測到拒收分支。
    monkeypatch.setattr(Path, "is_symlink", lambda path: path == origin / name)
    with pytest.raises(ValueError, match=name):
        STAGE_REGION(dict(PIPELINE, ENGINE=tmp_path), data, tmp_path / "inputs", "", "")
