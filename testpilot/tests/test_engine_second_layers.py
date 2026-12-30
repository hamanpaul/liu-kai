"""Exercise release generation and ordering with a synthetic two-layer table."""
from pathlib import Path
import runpy
import subprocess


PIPELINE = runpy.run_path(str(Path(__file__).resolve().parents[1] / "workloads/decoder/engine_pipeline.py"))
SECTION = "TRADITIONAL"


def test_release_appends_rule_readings_without_claiming_selection_keys(tmp_path):
    data, inputs = tmp_path / "data", tmp_path / "inputs"
    data.mkdir()
    inputs.mkdir()
    (inputs / "animcjk-5bcfade").mkdir()
    forms = "林杉森松桐枝梅柳村"
    files = {
        data / "scope.tsv": "section\ttext\n" + "".join(f"{SECTION}\t{form}\n" for form in forms),
        data / "roots.tsv": "root\tkey\tending\trole\n木\tt\tn\t-\n",
        data / "components.tsv": "component\tparts\n",
        data / "mappings.tsv": "rule_id\troots\tkeys\ttail\tposition\tmodes\n"
        "alt.opt.reading\t木木\tab\t-\tany\tT\n"
        + "".join(f"fast.opt.x{key}\t木木\tx\t{key}\tany\tT\n" for key in "vrsfwlcb")
        + "fast.opt.qv\t木木\tq\tv\tany\tT\n",
        data / "readings.tsv": f"section\ttext\trule_id\n{SECTION}\t林\talt.opt.reading\n",
        data / "literal.tsv": "section\tcode\ttext\treason\n"
        + "".join(f"{SECTION}\tx\t{form}\tfixture\n" for form in forms)
        + f"{SECTION}\txr\t林\tfixture\n{SECTION}\tq\t林\tfixture\n",
        data / "exclude.tsv": f"section\tcode\ttext\treason\n{SECTION}\tttn\t松\tfixture\n",
        data / "order.tsv": "section\tcode\top\ttext\trank\tcount\tvalue\n",
        inputs / "ids.txt": "".join(f"U+{ord(form):04X}\t{form}\t⿰木木\n" for form in forms[:4]),
        inputs / "Unihan_IRGSources.txt": "U+6797\tkTotalStrokes\t8\n",
        inputs / "Unihan_OtherMappings.txt": "U+6797\tkBigFive\tA441\n",
        inputs / "Unihan_Variants.txt": "# fixture\n",
        inputs / "Unihan_Readings.txt": "U+68EE\tkHanyuPinlu\tsēn(10)\n",
    }
    for name in ("animcjk-5bcfade/graphicsZhHant.txt", "graphics-bddc96d.txt",
                 "animcjk-5bcfade/graphicsJa.txt"):
        files[inputs / name] = '{"character":"一","medians":[[[0,0],[100,0]]]}\n'
    for path, content in files.items():
        path.write_text(content, encoding="utf-8", newline="\n")

    env = PIPELINE["clean_environment"]()
    gen, order = (PIPELINE["build"](PIPELINE["ENGINE"] / name, tmp_path, env)
                  for name in ("gen.cpp", "order.cpp"))

    def generate(output):
        subprocess.run([*gen, "--target", "release", "--inputs", inputs, "--data", data,
                        "--out", output], cwd=tmp_path, env=env, check=True, capture_output=True)
        assert (output / "overflow-rows.tsv").is_file()
        args = [*order, "--rows", output / "rows.tsv", "--rules", data / "order.tsv",
                "--inputs", inputs]
        subprocess.run([*args, "--out", output / "baseline.tsv"], env=env, check=True, capture_output=True)
        subprocess.run([*args, "--out", output / "dictionary.tsv",
                        "--overflow-rows", output / "overflow-rows.tsv",
                        "--overflow-out", output / "overflow-dictionary.tsv"],
                       env=env, check=True, capture_output=True)
        artifacts = {path.name: path.read_bytes() for path in output.iterdir()}
        assert artifacts["baseline.tsv"] == artifacts["dictionary.tsv"]
        return artifacts

    artifacts = generate(tmp_path / "first")
    assert artifacts == generate(tmp_path / "second")

    def entries(name):
        return [line.split("\t") for line in artifacts[name].decode().splitlines()[1:]]

    first = entries("dictionary.tsv")
    second = entries("overflow-dictionary.tsv")
    assert {tuple(row[:3]) for row in first}.isdisjoint(tuple(row[:3]) for row in second)
    assert {row[1] for row in second} == {"abn", "qv", "ttn", "xr"}
    assert [row[2] for row in second if row[1] == "ttn"] == ["松"]
    assert [row[2] for row in first + second if row[1] == "abn"] == ["林", "森", "杉", "松"]
    assert [row[2] for row in first + second if row[1] == "xr"] == ["林", "森", "杉", "松"]
    assert {tuple(row[:3]) for row in entries("overflow-sources.tsv")} == {tuple(row[:3]) for row in second}
