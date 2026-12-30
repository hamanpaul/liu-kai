"""以合成的生成結果驗證真實排序、補差及程序隔離。"""
from hashlib import sha256
import json
from pathlib import Path
import runpy
from types import SimpleNamespace
import sys
from zipfile import ZipFile


ROOT = Path(__file__).resolve().parents[2]
WORKLOADS = ROOT / "testpilot/workloads/decoder"
ENGINE = ROOT / "shared/decoder/engine"
REFERENCE = "LIUKAI_REFERENCE_TSV"


def test_pipeline_repairs_missing_and_extra_without_hiding_debt(tmp_path, monkeypatch):
    run = runpy.run_path(str(WORKLOADS / "engine_pipeline.py"))["run"]
    workload = run.__globals__
    public = tmp_path / "public" / "inputs"
    public.mkdir(parents=True)
    (public / "ids.txt").write_bytes(b";synthetic IDS\n")
    with ZipFile(public / "Unihan.zip", "w") as archive:
        for member in workload["UNIHAN_FILES"]:
            archive.writestr(member, "# synthetic Unihan\n")
    monkeypatch.setitem(workload, "PUBLIC_HASHES",
                        {path.name: sha256(path.read_bytes()).hexdigest() for path in public.iterdir()})
    monkeypatch.setenv("LIUKAI_BENCH_DATA", str(public.parent))

    source = tmp_path / "source"
    data = source / "data"
    data.mkdir(parents=True)
    (data / "scope.tsv").write_bytes("section\ttext\nTRADITIONAL\t字\n".encode())
    (data / "order.tsv").write_bytes(b"section\tcode\top\ttext\trank\tcount\tvalue\n")
    (data / "dictionary.tsv").write_bytes(b"must remain outside the generation directory\n")
    monkeypatch.setitem(workload, "ENGINE", source)

    reference = tmp_path / "reference.tsv"
    reference.write_bytes("section\tcode\ttext\tfreq\torder\n"
                          "TRADITIONAL\ta\t字\t100\t0\nTRADITIONAL\tb\t文\t100\t1\n".encode())
    monkeypatch.setenv(REFERENCE, str(reference))
    generator = tmp_path / "synthetic_generator.py"
    generator.write_text(
        r"""
from pathlib import Path
import os
import sys
flags = dict(zip(sys.argv[1::2], sys.argv[2::2], strict=True))
assert set(flags) == {"--target", "--data", "--inputs", "--out"} and flags["--target"] == "pipeline"
assert not any(name.startswith("LIUKAI_") for name in os.environ)
assert sorted(path.name for path in Path.cwd().iterdir()) == ["data", "inputs", "out"]
assert sorted(path.name for path in Path(flags["--data"]).iterdir()) == ["scope.tsv"]
assert Path(flags["--inputs"], "ids.txt").is_file()
out = Path(flags["--out"])
out.joinpath("rows.tsv").write_bytes("section\tcode\ttext\n"
                                     "TRADITIONAL\ta\t字\nTRADITIONAL\tz\t \n".encode())
out.joinpath("sources.tsv").write_bytes(
    "section\tcode\ttext\tinput_section\tinput_form\tkind\torigin\trule_id\n"
    "TRADITIONAL\ta\t字\tTRADITIONAL\t字\tprimary\tnative\troot.a\n"
    "TRADITIONAL\tz\t \tTRADITIONAL\t \tliteral\tnative\tliteral.space\n".encode()
)
""",
        encoding="utf-8",
    )
    build = workload["build"]

    def build_probe(program, folder, env):
        if program.name == "gen.cpp":
            return [sys.executable, "-I", generator]
        return build(ENGINE / program.name, folder, env)

    monkeypatch.setitem(workload, "build", build_probe)
    synthetic_compare = (
        "import runpy, sys; "
        f"main = runpy.run_path({str(ENGINE / 'compare.py')!r})['main']; "
        f"main.__globals__['REFERENCE_SHA256'] = {sha256(reference.read_bytes()).hexdigest()!r}; "
        "raise SystemExit(main(sys.argv[1:]))"
    )
    monkeypatch.setitem(workload, "COMPARE", [sys.executable, "-I", "-c", synthetic_compare])

    output = tmp_path / "output"
    actual = run(tmp_path / "scratch", output, reference=reference)
    assert actual == {"row_mismatch": 0, "reference_free": 1}
    report = json.loads((output / "report.json").read_bytes())
    assert report["totals"] == {"reference": 2, "generated": 2, "matched": 1, "missing": 1,
                                "extra": 1, "missing_source": 0}
    assert str(reference) not in (output / "report.json").read_text(encoding="utf-8")


def test_compile_rejects_gcc_for_a_non_mingw_target(tmp_path, monkeypatch):
    compile_platform = runpy.run_path(str(WORKLOADS / "engine_compile.py"))["compile_platform"]
    calls = []

    def compiler(command, **kwargs):
        calls.append(command)
        return SimpleNamespace(stdout="x86_64-linux-gnu\n")

    with monkeypatch.context() as patch:
        patch.setattr(compile_platform.__globals__["subprocess"], "run", compiler)
        report = compile_platform(["g++"], r"[^\s]+-w64-mingw32", [tmp_path / "probe.cpp"], tmp_path / "mingw")
    assert calls == [["g++", "-dumpmachine"]]
    assert report == {"target": "x86_64-linux-gnu", "target_ok": 0, "files": {}, "ok": 0}
