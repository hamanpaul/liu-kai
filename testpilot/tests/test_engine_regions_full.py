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
REGIONS = runpy.run_path(str(WORK / "engine_simplified.py"))
STAGE_REGION = REGIONS["stage_region"]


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
    (origin / "readings.tsv").write_bytes(b"section\ttext\trule_id\n")
    (origin / "literal.tsv").write_bytes((
        "section\tcode\ttext\treason\nTRADITIONAL\tq\t林\tt\n"
        "SIMPLIFIED\tx\t林\tg\nJAPANESE\ty\t林\tj\n"
    ).encode())
    (origin / "exclude.tsv").write_bytes("section\tcode\ttext\treason\nSIMPLIFIED\tse\t林\ttest\n".encode())
    (origin / "order.tsv").write_bytes(b"not part of generation\n")
    (public / "ids.txt").write_bytes("U+6797\t林\t⿰木木\n".encode())
    (public / graphics).parent.mkdir(exist_ok=True)
    (public / graphics).write_bytes('{"character":"一","medians":[[[0,0],[100,0]]]}\n'.encode())
    for name in REGIONS["DONOR_STROKES"]:
        donor = public / name
        donor.parent.mkdir(exist_ok=True)
        donor.write_bytes((public / graphics).read_bytes())
        monkeypatch.setitem(REGIONS["DONOR_STROKES"], name, sha256(donor.read_bytes()).hexdigest())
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
    assert (data / "readings.tsv").read_bytes() == (origin / "readings.tsv").read_bytes()
    assert all((inputs / name).read_bytes() == (public / name).read_bytes() for name in REGIONS["DONOR_STROKES"])
    (public / REGIONS["HANT"]).write_bytes(b"wrong strokes")
    with pytest.raises(ValueError, match="graphicsZhHant"):
        STAGE_REGION(pipeline, data, inputs, graphics, sha256((public / graphics).read_bytes()).hexdigest())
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


@pytest.mark.parametrize("name", ["mappings.tsv", "shortcuts.tsv", "readings.tsv", "variant-links.tsv"])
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


@pytest.mark.parametrize("target", ["simplified", "japanese"])
def test_cross_region_primaries(generator, tmp_path, target):
    # 甲的首鍵不同。乙僅末鍵不同且兩供體一致，丙僅一個供體不同。
    # 丁缺本地主碼，戊只在日文收錄，己只在繁中收錄。
    scope = {"TRADITIONAL": "甲乙丙丁己", "SIMPLIFIED": "甲乙丙丁", "JAPANESE": "甲乙丙丁戊"}
    (tmp_path / "scope.tsv").write_bytes(("section\ttext\n" + "".join(
        f"{mode}\t{char}\n" for mode, chars in scope.items() for char in chars)).encode())
    (tmp_path / "roots.tsv").write_bytes((
        "root\tkey\tending\trole\n甲\ta\tn\t-\n乙\tx\tn\t-\n丙\tz\tn\t-\n戊\tw\tn\t-\n己\tq\tn\t-\n"
    ).encode())
    (tmp_path / "roots-GJ.tsv").write_bytes("root\tkey\tending\n丙\tz\te\n".encode())
    (tmp_path / "roots-G.tsv").write_bytes("root\tkey\tending\n甲\tb\tn\n".encode())
    (tmp_path / "roots-J.tsv").write_bytes(
        "root\tkey\tending\n甲\tc\tn\n乙\tx\te\n戊\tv\tn\n".encode())
    (tmp_path / "components.tsv").write_bytes(b"component\tparts\n")
    (tmp_path / "mappings.tsv").write_bytes((
        "rule_id\troots\tkeys\ttail\tposition\tmodes\n"
        "alt.1\t甲\txy\t-\tany\tT\nfast.2\t乙乙\tw\t-\tany\tGJ\n"
    ).encode())
    (tmp_path / "ids.txt").write_bytes("U+4E01\t丁\t⿰甲乙[T]\n".encode())
    (tmp_path / "Unihan_IRGSources.txt").write_bytes(b"U+4E01\tkTotalStrokes\t2\n")
    (tmp_path / "Unihan_OtherMappings.txt").write_bytes(b"U+7532\tkBigFive\tA440\n")
    (tmp_path / "Unihan_Variants.txt").write_bytes(b"U+7532\tkSimplifiedVariant\tU+5DF1 U+4E59\n")
    for name in (*REGIONS["DONOR_STROKES"], "animcjk-5bcfade/graphicsJa.txt"):
        (tmp_path / name).parent.mkdir(exist_ok=True)
        (tmp_path / name).write_bytes('{"character":"一","medians":[[[0,0],[100,0]]]}\n'.encode())
    subprocess.run([*generator, "--target", target, "--inputs", ".", "--data", ".", "--out", "out"],
                   cwd=tmp_path, env=PIPELINE["clean_environment"](), check=True)
    section = target.upper()
    sources = (tmp_path / "out/sources.tsv").read_text(encoding="utf-8").splitlines()[1:]
    expected = {("甲", "an", "T"), ("丁", "axn", "T")}
    if target == "simplified":
        expected.add(("丙", "zn", "T"))
    else:
        expected.update({("甲", "bn", "G"), ("乙", "xn", "TG")})
    variants = set() if target == "simplified" else {
        f"{section}\txe\t甲\t{section}\t甲\talternate\tnative\talt.variant.{ord('乙')}"}
    assert {line for line in sources if "\talternate\t" in line} == variants | {
        f"{section}\t{code}\t{c}\t{section}\t{c}\talternate\tnative\talt.region.{region}"
        for c, code, region in expected}
    assert all("\t丁\t" not in line for line in sources if "\tprimary\t" in line)


def test_readings_release_staging(tmp_path, monkeypatch):
    stage = PIPELINE["PRODUCT"]["stage_rules"]
    origin, data = tmp_path / "origin", tmp_path / "data"
    origin.mkdir()
    data.mkdir()
    for name in ("scope.tsv", "mappings.tsv", "order.tsv"):
        (origin / name).touch()
    assert "readings.tsv" not in stage(origin, data)
    readings = origin / "readings.tsv"
    readings.write_bytes("section\ttext\trule_id\nTRADITIONAL\t林\talt.opt.001\n".encode())
    assert "readings.tsv" not in PIPELINE["stage_data"](origin, data)
    assert not (data / readings.name).exists()
    assert readings.name in stage(origin, data)
    assert (data / readings.name).read_bytes() == readings.read_bytes()
    monkeypatch.setattr(Path, "is_symlink", lambda path: path == readings)
    with pytest.raises(ValueError, match="readings.tsv"):
        stage(origin, data)


def test_variant_links_stage_all_regions(tmp_path, monkeypatch):
    origin, public = tmp_path / "engine/data", tmp_path / "inputs"
    data, inputs, release = tmp_path / "data", tmp_path / "staged", tmp_path / "release"
    for folder in (origin, public, data, inputs, release):
        folder.mkdir(parents=True)
    for name in ("scope.tsv", "mappings.tsv", "variant-links.tsv", "order.tsv"):
        (origin / name).write_bytes(name.encode())
    with ZipFile(public / "Unihan.zip", "w") as archive:
        for name in ("Unihan_IRGSources.txt", "Unihan_OtherMappings.txt", "Unihan_Variants.txt"):
            archive.writestr(name, b"# synthetic\n")
    for name in REGIONS["GRAPHICS"]:
        path = public / name
        path.parent.mkdir(exist_ok=True)
        path.write_bytes(name.encode())
        monkeypatch.setitem(REGIONS["GRAPHICS"], name, sha256(path.read_bytes()).hexdigest())
    monkeypatch.setenv("LIUKAI_BENCH_DATA", str(tmp_path))
    hashes = {"Unihan.zip": sha256((public / "Unihan.zip").read_bytes()).hexdigest()}
    graphics = REGIONS["HANS"]
    STAGE_REGION(dict(PIPELINE, ENGINE=origin.parent, PUBLIC_HASHES=hashes), data, inputs,
                 graphics, REGIONS["GRAPHICS"][graphics])
    assert all((inputs / name).read_bytes() == name.encode() for name in REGIONS["GRAPHICS"])
    stage = PIPELINE["PRODUCT"]["stage_rules"]
    assert "variant-links.tsv" in stage(origin, release)
    for folder in (release, data):
        assert (folder / "variant-links.tsv").read_bytes() == b"variant-links.tsv"


@pytest.fixture
def optional_generator(generator, tmp_path):
    # 林、森共用相同合成根序，驗證選用範圍只到指定模式與字。
    sections = ("TRADITIONAL", "SIMPLIFIED", "TW_SIMPLIFIED", "JAPANESE")
    (tmp_path / "scope.tsv").write_bytes(("section\ttext\n" + "".join(
        f"{section}\t{form}\n" for section in sections for form in "林森木")).encode())
    (tmp_path / "roots.tsv").write_bytes(
        "root\tkey\tending\trole\n木\tt\tn\t-\n日\td\to\t-\n月\tu\te\t-\n".encode())
    (tmp_path / "components.tsv").write_bytes(b"component\tparts\n")
    (tmp_path / "mappings.tsv").write_bytes((
        "rule_id\troots\tkeys\ttail\tposition\tmodes\n"
        "alt.left\t木\tq\t-\tstart\tTGJ\n"
        "alt.right\t月\tr\t-\tend\tTGJ\n"
        "alt.opt.001\t木\tx\t-\tstart\tTGJ\n"
        "fast.opt.002\t日月\th\ta\tend\tTGJ\n"
        "alt.opt.003\t日\ty\t-\tinner\tJ\n"
    ).encode())
    (tmp_path / "shortcuts.tsv").write_bytes("section\ttext\tstyle\nTRADITIONAL\t林\tstyle.ht\n".encode())
    (tmp_path / "ids.txt").write_bytes("U+6797\t林\t⿲木日月\nU+68EE\t森\t⿲木日月\n".encode())
    (tmp_path / "Unihan_IRGSources.txt").write_bytes(b"U+6797\tkTotalStrokes\t8\n")
    (tmp_path / "Unihan_OtherMappings.txt").write_bytes(b"U+6797\tkBigFive\tA440\n")
    (tmp_path / "Unihan_Readings.txt").write_bytes(b"# synthetic Unihan\n")
    (tmp_path / "Unihan_Variants.txt").write_bytes(b"# synthetic Unihan\n")
    for name in (*REGIONS["DONOR_STROKES"], "animcjk-5bcfade/graphicsJa.txt"):
        (tmp_path / name).parent.mkdir(exist_ok=True)
        (tmp_path / name).write_bytes('{"character":"一","medians":[[[0,0],[100,0]]]}\n'.encode())

    def generate(target, entries=None):
        if entries is not None:
            (tmp_path / "readings.tsv").write_bytes(("section\ttext\trule_id\n" + entries).encode())
        return subprocess.run([*generator, "--target", target, "--data", ".", "--inputs", ".", "--out", "out"],
                              cwd=tmp_path, env=PIPELINE["clean_environment"](), capture_output=True)

    return generate


@pytest.mark.parametrize("target", ["traditional", "simplified", "japanese", "tw-simplified", "release"])
def test_first_layer_only_emits_selected_readings(optional_generator, tmp_path, target):
    result = optional_generator(target, (
        "TRADITIONAL\t林\talt.opt.001\nTRADITIONAL\t林\tfast.opt.002\n"
        "SIMPLIFIED\t林\tfast.opt.002\nSIMPLIFIED\t森\talt.opt.001\n"
        "JAPANESE\t森\talt.opt.003\n"))
    assert result.returncode == 0, result.stderr
    sources = (tmp_path / "out/sources.tsv").read_text(encoding="utf-8").splitlines()[1:]
    expected = {
        "TRADITIONAL\txdu\t林\tTRADITIONAL\t林\talternate\tnative\talt.opt.001",
        "TRADITIONAL\ttha\t林\tTRADITIONAL\t林\tshortcut\tnative\tshortcut.fast.opt.002",
        "SIMPLIFIED\ttha\t林\tSIMPLIFIED\t林\tshortcut\tnative\tshortcut.fast.opt.002",
        "SIMPLIFIED\txdu\t森\tSIMPLIFIED\t森\talternate\tnative\talt.opt.001",
        "JAPANESE\ttyu\t森\tJAPANESE\t森\talternate\tnative\talt.opt.003",
        "TW_SIMPLIFIED\ttha\t林\tTRADITIONAL\t林\tshortcut\tconverted\tshortcut.fast.opt.002",
        "TW_SIMPLIFIED\ttha\t林\tSIMPLIFIED\t林\tshortcut\tself\tshortcut.fast.opt.002",
        "TW_SIMPLIFIED\txdu\t森\tSIMPLIFIED\t森\talternate\tself\talt.opt.001",
    }
    section = target.replace("-", "_").upper()
    assert {line for line in sources if ".opt." in line} == {
        line for line in expected if target == "release" or line.startswith(section + "\t")}
    if target == "traditional":
        # 兩項通用替換仍可配對。選用規則不當左端、右端，也不彼此配對。
        rows = (tmp_path / "out/rows.tsv").read_text(encoding="utf-8").splitlines()[1:]
        assert {row.split("\t")[1] for row in rows if row.endswith("\t林")} == {
            "tdu", "qdu", "tdr", "qdr", "tu", "xdu", "tha"}


def test_no_readings_list_keeps_optional_rules_in_overflow_only(optional_generator, tmp_path):
    result = optional_generator("release")
    assert result.returncode == 0, result.stderr
    sources = (tmp_path / "out/sources.tsv").read_text(encoding="utf-8")
    assert ".opt." not in sources
    assert "shortcut.style.ht" in sources and "alt.pair.alt.left--alt.right" in sources
    assert "alt.opt.001" in (tmp_path / "out/overflow-sources.tsv").read_text(encoding="utf-8")


def test_product_matches_both_release_layers(optional_generator, tmp_path):
    release = optional_generator("release", "TRADITIONAL\t林\talt.opt.001\n")
    assert release.returncode == 0, release.stderr
    (tmp_path / "out").rename(tmp_path / "release")
    product = optional_generator("product")
    assert product.returncode == 0, product.stderr
    expected = {"rows.tsv", "sources.tsv", "overflow-rows.tsv", "overflow-sources.tsv"}
    assert {path.name for path in (tmp_path / "out").iterdir()} == expected
    for name in expected:
        assert (tmp_path / "out" / name).read_bytes() == (tmp_path / "release" / name).read_bytes()


def test_independent_cut_never_combines(optional_generator, tmp_path):
    with (tmp_path / "mappings.tsv").open("ab") as f:
        f.write("alt.auto.004\t木\tz\t-\tbefore\tTGJ\n".encode())
    result = optional_generator("traditional")
    assert result.returncode == 0, result.stderr
    lines = (tmp_path / "out/sources.tsv").read_text(encoding="utf-8").splitlines()
    assert {line.split("\t")[1] for line in lines if ".auto." in line} == {"zdu"}


@pytest.mark.parametrize("style,expected", [
    ("ht", "tu"), ("123", "tab"), ("124", "tau"), ("134", "tbu"),
])
def test_style_uses_replaced_roots(optional_generator, tmp_path, style, expected):
    with (tmp_path / "mappings.tsv").open("ab") as f:
        f.write(f"fast.opt.006\t日\tab\tstyle.{style}\tinner\tTGJ\n".encode())
    result = optional_generator("simplified", "SIMPLIFIED\t林\tfast.opt.006\n")
    assert result.returncode == 0, result.stderr
    lines = (tmp_path / "out/sources.tsv").read_text(encoding="utf-8").splitlines()
    assert [line.split("\t")[1] for line in lines if "shortcut.fast.opt.006" in line] == [expected]


def test_long_component_keeps_outer_tail(optional_generator, tmp_path):
    with (tmp_path / "mappings.tsv").open("ab") as f:
        f.write("alt.opt.004\t日\tabcd\t-\tinner\tTGJ\n".encode())
    result = optional_generator("traditional", "TRADITIONAL\t林\talt.opt.004\n")
    assert result.returncode == 0, result.stderr
    lines = (tmp_path / "out/sources.tsv").read_text(encoding="utf-8").splitlines()
    assert [line.split("\t")[1] for line in lines if ".opt.004" in line] == ["tabu"]


def test_reading_cannot_select_occurrence(optional_generator, tmp_path):
    (tmp_path / "ids.txt").write_bytes("U+6797\t林\t⿲木木月\n".encode())
    with (tmp_path / "mappings.tsv").open("ab") as f:
        f.write("alt.opt.005\t木\tz\t-\tany\tTGJ\n".encode())
    result = optional_generator("traditional", "TRADITIONAL\t林\talt.opt.005\n")
    assert result.returncode == 2 and b"ambiguous reading" in result.stderr


def test_regional_reading_needs_mapping_table(optional_generator, tmp_path):
    (tmp_path / "mappings.tsv").rename(tmp_path / "no-mappings.tsv")
    result = optional_generator("simplified", "SIMPLIFIED\t林\talt.opt.001\n")
    assert result.returncode == 2 and b"requires mappings.tsv" in result.stderr


@pytest.mark.parametrize("entries", [
    "TRADITIONAL\t林\talt.opt.001\n" * 2,
    "TRADITIONAL\t林\talt.opt.999\n",
    "TRADITIONAL\t林\talt.left\n",
    "TRADITIONAL\t林\talt.opt.003\n",
    "TRADITIONAL\t林\tstyle.ht\n",
    "TRADITIONAL\t林\talt.opt.001\txdu\n",
    "TRADITIONAL\t木\tfast.opt.002\n",
    "TRADITIONAL\t明\talt.opt.001\n",
    "TW_SIMPLIFIED\t林\talt.opt.001\n",
])
def test_invalid_reading_list(optional_generator, tmp_path, entries):
    result = optional_generator("release", entries)
    assert result.returncode == 2
    assert not (tmp_path / "out/rows.tsv").exists()
