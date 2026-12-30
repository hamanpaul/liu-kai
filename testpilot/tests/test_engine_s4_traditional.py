"""Exercise S3 and S4 reporting with synthetic rows and the production comparator."""
from hashlib import sha256
import json
import os
from pathlib import Path
import runpy
import subprocess
import sys
from types import SimpleNamespace
from zipfile import ZipFile

import pytest

WORKLOADS = Path(__file__).resolve().parents[1] / "workloads/decoder"
FULL = [("a", "甲", "primary"), ("c", "乙", "alternate"), ("x", "丁", "primary")]
TRADITIONAL = FULL + [("b", "甲", "shortcut"), (".", "。", "literal"), ("z", "己", "shortcut")]


def tables(directory, entries, omit_last_source=False):
    directory.mkdir()
    rows, sources = directory / "rows.tsv", directory / "sources.tsv"
    rows.write_bytes(("section\tcode\ttext\n" + "".join(
        f"TRADITIONAL\t{code}\t{form}\n" for code, form, _ in entries)).encode())
    sources.write_bytes(("section\tcode\ttext\tinput_section\tinput_form\tkind\torigin\trule_id\n" + "".join(
        f"TRADITIONAL\t{code}\t{form}\tTRADITIONAL\t{form}\t{kind}\tnative\t{kind}.test\n"
        for code, form, kind in (entries[:-1] if omit_last_source else entries))).encode())
    return rows, sources


@pytest.mark.parametrize(("lists", "missing_source"), [
    pytest.param((), False, id="s3-only"),
    pytest.param(("mappings.tsv",), False, id="mappings-only"),
    pytest.param(("mappings.tsv", "readings.tsv"), False, id="optional-readings"),
    pytest.param(("mappings.tsv", "variant-links.tsv", "roots-G.tsv", "roots-GJ.tsv", "roots-J.tsv",
                  "components-G.tsv", "components-GJ.tsv", "components-J.tsv"), False, id="variant-links"),
    pytest.param(("mappings.tsv", "literal.tsv", "exclude.tsv", "shortcuts.tsv"), False, id="signed-lists"),
    pytest.param(("mappings.tsv",), True, id="missing-source"),
])
def test_traditional_metrics(tmp_path, monkeypatch, lists, missing_source):
    run = runpy.run_path(str(WORKLOADS / "engine_traditional.py"))["run"]
    pipeline = runpy.run_path(str(WORKLOADS / "engine_pipeline.py"))
    tmp, output, engine = tmp_path / "work", tmp_path / "output", tmp_path / "engine"
    (tmp / "inputs").mkdir(parents=True)
    (tmp / "engine/data").mkdir(parents=True)
    (engine / "data").mkdir(parents=True)
    base = {"roots.tsv", "components.tsv", "scope.tsv"}
    for name in base:
        (tmp / "engine/data" / name).write_bytes(b"verified S3 data")
    for name in (*lists, "dictionary.tsv", "order.tsv"):
        (engine / "data" / name).write_bytes(name.encode())
    output.mkdir()

    unihan = {"Unihan_OtherMappings.txt": b"# mappings\n", "Unihan_Variants.txt": b"# variants\n"}
    region = runpy.run_path(str(WORKLOADS / "engine_simplified.py"))
    donors = {}
    if "variant-links.tsv" in lists:
        for name in region["GRAPHICS"]:
            if name != region["HANT"]:
                source = tmp_path / "inputs" / name
                source.parent.mkdir(parents=True, exist_ok=True)
                source.write_bytes(name.encode())
                region["GRAPHICS"][name] = sha256(source.read_bytes()).hexdigest()
                donors[name] = source.read_bytes()

    def full_rules(tmp, output):
        with ZipFile(tmp / "inputs/Unihan.zip", "w") as archive:
            for name, content in unihan.items():
                archive.writestr(name, content)
            archive.writestr("Unihan_Readings.txt", b"# unrelated\n")
        paths = tables(tmp / "result", FULL)
        manifest = {p.stem + "_sha256": sha256(p.read_bytes()).hexdigest() for p in paths}
        (output / "lessons.json").write_bytes(json.dumps(dict(manifest, scope="product")).encode())
        return {"reference_free": 1}

    reference = tmp_path / "reference.tsv"
    reference.write_bytes(("section\tcode\ttext\tfreq\torder\n" + "".join(
        f"TRADITIONAL\t{code}\t{form}\t100\t{i}\n"
        for i, (code, form) in enumerate(zip("abcd.", "甲甲乙戊。", strict=True)))).encode())
    monkeypatch.setenv("LIUKAI_REFERENCE_TSV", str(reference))
    monkeypatch.setenv("LIUKAI_BENCH_DATA", str(tmp_path))
    synthetic_compare = (
        "import runpy, sys; "
        f"main = runpy.run_path({str(pipeline['ENGINE'] / 'compare.py')!r})['main']; "
        f"main.__globals__['REFERENCE_SHA256'] = {sha256(reference.read_bytes()).hexdigest()!r}; "
        "raise SystemExit(main(sys.argv[1:]))"
    )
    monkeypatch.setitem(pipeline["compare"].__globals__, "COMPARE", [sys.executable, "-I", "-c", synthetic_compare])

    def build(source, folder, env):
        assert folder == tmp and source.parent == engine / "tests"
        assert not any(key.startswith("LIUKAI_") for key in env)
        if source.name == "component_gaps.cpp":
            assert {p.name for p in (tmp / "inputs").iterdir()} == {"Unihan.zip"}
            return [sys.executable, "-I", "-c", "pass"]
        assert source.name == "shortcuts.cpp" and lists
        return [sys.executable, "-I", "-c", "from pathlib import Path; Path('probe').touch()"]

    def invoke(command, *, cwd, env, check):
        if command[0] == sys.executable:
            return subprocess.run(command, cwd=cwd, env=env, check=check)
        assert command[0] == tmp / ("gen.exe" if os.name == "nt" else "gen")
        assert not any(key.startswith("LIUKAI_") for key in env)
        assert str(reference) not in map(str, command) and not (output / "report.json").exists()
        assert (tmp / "shortcut-tests/probe").is_file()
        flags = dict(zip(command[1::2], command[2::2], strict=True))
        assert flags["--target"] == "traditional" and (cwd / flags["--inputs"]).resolve() == tmp / "inputs"
        assert {p.relative_to(tmp / "inputs").as_posix(): p.read_bytes()
                for p in (tmp / "inputs").rglob("*.txt")} == {**unihan, **donors}
        assert {item.name for item in cwd.iterdir()} == {"data"}
        assert {item.name for item in (cwd / flags["--data"]).iterdir()} == base.union(lists)
        tables(cwd / flags["--out"], TRADITIONAL, missing_source)

    pipeline.update(ENGINE=engine, build=build)
    modules = {"engine_full_rules.py": {"run": full_rules}, "engine_pipeline.py": pipeline,
               "engine_simplified.py": region}
    monkeypatch.setitem(run.__globals__, "runpy", SimpleNamespace(run_path=lambda path: modules[Path(path).name]))
    monkeypatch.setitem(run.__globals__, "subprocess",
                        SimpleNamespace(run=invoke, check_output=subprocess.check_output))
    if missing_source:
        with pytest.raises(ValueError, match="missing traditional provenance"):
            run(tmp, output, reference=reference)
        return
    metrics = run(tmp, output, reference=reference)
    assert metrics == {
        "denominator": 3, "primary_matched": 1, "any_full_matched": 2,
        "primary_ratio": 1 / 3, "any_full_ratio": 2 / 3, "reference_free": 1,
        "traditional_debt": 1 if lists else 2, "unclassified_debt": 1 if lists else 2,
        "unexcluded_extra": 2 if lists else 1,
    }
    assert json.loads((output / "report.json").read_bytes())["target"] == "full-rules"
    assert len((output / "debt-reasons.tsv").read_text(encoding="utf-8").splitlines()) == 4
    if lists:
        report = json.loads((output / "traditional/report.json").read_bytes())
        assert report["target"] == "traditional"
        assert report["sections"]["TRADITIONAL"]["matched_by_kind"] == {
            "primary": 1, "alternate": 1, "shortcut": 1, "literal": 1}
    else:
        assert not (output / "traditional").exists()
        assert {p.name for p in (tmp / "inputs").iterdir()} == {"Unihan.zip"}
