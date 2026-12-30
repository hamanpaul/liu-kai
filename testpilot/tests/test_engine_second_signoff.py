"""Exercise signoff replay and generation with synthetic data only."""

from pathlib import Path
import runpy
import subprocess

import pytest


ENGINE = Path(__file__).resolve().parents[2] / "shared/decoder/engine"
PIPELINE = runpy.run_path(str(Path(__file__).resolve().parents[1] / "workloads/decoder/engine_pipeline.py"))
SIGNOFF = runpy.run_path(str(ENGINE / "apply_signoff.py"))


@pytest.fixture
def data(tmp_path):
    (tmp_path / "scope.tsv").write_bytes("section\ttext\nTRADITIONAL\t★\nTRADITIONAL\t林\n".encode())
    for name in ("literal.tsv", "exclude.tsv"):
        body = "TRADITIONAL\t,s\t★\tsymbol\n" if name == "literal.tsv" else ""
        (tmp_path / name).write_bytes((SIGNOFF["EXCEPTION_HEADER"] + "\n" + body).encode())
    return tmp_path


def apply(data, *rows):
    approved = data / "approved.tsv"
    approved.write_bytes(("\n".join((SIGNOFF["SIGNOFF_HEADER"], *rows)) + "\n").encode())
    SIGNOFF["apply_signoff"](approved, data)


def snapshot(data):
    return {name: (data / name).read_bytes() for name in SIGNOFF["HEADERS"]}


def test_replay_replaces_batch_and_preserves_earlier_signoff(data):
    rows = (
        "TRADITIONAL\tx\t林\t字面\tunclassified",
        "TRADITIONAL\td\t林\t排除\textra-shortcut",
        "TRADITIONAL\ttt\t林\t適用清單\tstyle.drop",
        "TRADITIONAL\tal\t林\t適用清單\talt.opt.sample",
    )
    apply(data, *rows)
    first = snapshot(data)
    apply(data, *reversed(rows))
    assert snapshot(data) == first
    apply(data, *rows[1:3])
    assert snapshot(data) == {
        "literal.tsv": "section\tcode\ttext\treason\nTRADITIONAL\t,s\t★\tsymbol\n".encode(),
        "exclude.tsv": first["exclude.tsv"],
        "shortcuts.tsv": first["shortcuts.tsv"],
        "readings.tsv": b"section\ttext\trule_id\n",
    }


@pytest.mark.parametrize("second", ["字面\tunclassified", "排除\textra-primary"])
def test_replay_rejects_duplicate_key_before_writing(data, second):
    apply(data)
    expected = snapshot(data)
    with pytest.raises(ValueError, match="duplicate exception key"):
        apply(data, "TRADITIONAL\tx\t林\t字面\tunclassified", f"TRADITIONAL\tx\t林\t{second}")
    assert snapshot(data) == expected


@pytest.fixture(scope="module")
def generator(tmp_path_factory):
    return PIPELINE["build"](ENGINE / "gen.cpp", tmp_path_factory.mktemp("signoff-gen"),
                             PIPELINE["clean_environment"]())


@pytest.mark.parametrize(("row", "error"), [
    ("TRADITIONAL\tttn\t林\t字面\tunclassified", b"redundant literal"),
    ("TRADITIONAL\tal\t林\t適用清單\talt.opt.unknown", b"unknown or inapplicable reading ID"),
])
def test_gen_rejects_invalid_replayed_exception(generator, data, row, error):
    for name, content in {
        "roots.tsv": "root\tkey\tending\trole\n木\tt\tn\t-\n",
        "components.tsv": "component\tparts\n",
        "mappings.tsv": "rule_id\troots\tkeys\ttail\tposition\tmodes\n",
        "ids.txt": "U+6797\t林\t⿰木木\n",
        "Unihan_IRGSources.txt": "U+6797\tkTotalStrokes\t8\n",
        "Unihan_OtherMappings.txt": "U+6797\tkBigFive\tA440\n",
        "Unihan_Variants.txt": "# synthetic\n",
        "animcjk-5bcfade/graphicsZhHant.txt": '{"character":"一","medians":[[[0,0],[100,0]]]}\n',
    }.items():
        path = data / name
        path.parent.mkdir(exist_ok=True)
        path.write_bytes(content.encode())
    apply(data, row)
    result = subprocess.run([*generator, "--target", "traditional", "--data", ".", "--inputs", ".",
                             "--out", "out"], cwd=data, env=PIPELINE["clean_environment"](), capture_output=True)
    assert result.returncode == 2 and error in result.stderr, result.stderr
    assert not (data / "out").exists()
