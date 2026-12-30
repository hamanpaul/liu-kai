"""Exercise release generation and ordering with a synthetic two-layer table."""
from pathlib import Path
import runpy
import subprocess


PIPELINE = runpy.run_path(str(Path(__file__).resolve().parents[1] / "workloads/decoder/engine_pipeline.py"))
SECTION = "TRADITIONAL"
CONVERTED = "TW_SIMPLIFIED"


def test_release_appends_rule_readings_without_claiming_selection_keys(tmp_path):
    data, inputs = tmp_path / "data", tmp_path / "inputs"
    data.mkdir()
    inputs.mkdir()
    (inputs / "animcjk-5bcfade").mkdir()
    forms = "林杉森松桐枝梅柳村柏杏"
    files = {
        data / "scope.tsv": "section\ttext\n" + "".join(f"{SECTION}\t{form}\n" for form in forms)
        + f"{CONVERTED}\t字\n",
        data / "roots.tsv": "root\tkey\tending\trole\n木\tt\tn\t-\n",
        data / "components.tsv": "component\tparts\n",
        data / "mappings.tsv": "rule_id\troots\tkeys\ttail\tposition\tmodes\n"
        "alt.opt.reading\t木木\tab\t-\tany\tT\n"
        + "".join(f"fast.opt.x{key}\t木木\tx\t{key}\tany\tT\n" for key in "vrsfwlcb")
        + "fast.opt.qv\t木木\tq\tv\tany\tT\n",
        data / "readings.tsv": f"section\ttext\trule_id\n{SECTION}\t林\talt.opt.reading\n",
        data / "variant-links.tsv": "section\ttext\tdonor\tsource\n"
        f"{SECTION}\t杉\t林\treviewed\n{CONVERTED}\t字\t林\tunihan\n",
        data / "literal.tsv": "section\tcode\ttext\treason\n"
        + "".join(f"{SECTION}\tx\t{form}\tfixture\n" for form in "林森桐枝梅柳村柏杏")
        + f"{SECTION}\txr\t林\tfixture\n{SECTION}\tq\t林\tfixture\n",
        data / "exclude.tsv": f"section\tcode\ttext\treason\n{SECTION}\tttn\t松\tfixture\n"
        f"{SECTION}\tabn\t杉\tfixture\n"
        f"{CONVERTED}\tabn\t字\tfixture\n",
        data / "order.tsv": "section\tcode\top\ttext\trank\tcount\tvalue\n",
        inputs / "ids.txt": "".join(f"U+{ord(form):04X}\t{form}\t⿰木木\n" for form in forms[:4]),
        inputs / "Unihan_IRGSources.txt": "U+6797\tkTotalStrokes\t8\n",
        inputs / "Unihan_OtherMappings.txt": "U+6797\tkBigFive\tA441\n",
        inputs / "Unihan_Variants.txt": "U+6797\tkSimplifiedVariant\tU+5B57\nU+6749\tkSimplifiedVariant\tU+5B57\n",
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
    traditional = [row for row in second if row[0] == SECTION]
    assert {row[1] for row in traditional} == {"abn", "qv", "ttn", "xr"}
    assert [row[2] for row in traditional if row[1] == "ttn"] == ["松"]
    for code in ("abn", "xr"):
        assert [row[2] for row in first + traditional if row[:2] == [SECTION, code]] == ["林", "森", "杉", "松"]
    assert {tuple(row[:3]) for row in second if row[0] == CONVERTED} == {
        (CONVERTED, "abn", "字"), (CONVERTED, "qv", "字"),
        *((CONVERTED, "x" + key, "字") for key in "vsfwlcb"),
    }
    sources = entries("overflow-sources.tsv")
    assert {tuple(row[:3]) for row in sources} == {tuple(row[:3]) for row in second}
    assert [CONVERTED, "xv", "字", SECTION, "林", "shortcut", "converted", "shortcut.fast.opt.xv"] in sources
    # The same second-layer key can have a direct link and a converted link.
    # Its original optional reading must survive candidate deduplication too.
    link = f"alt.link.{SECTION}.{ord('林')}"
    assert [SECTION, "abn", "杉", SECTION, "杉", "alternate", "native", link] in sources
    assert [SECTION, "abn", "杉", SECTION, "杉", "alternate", "native", "alt.opt.reading"] in sources
    assert [CONVERTED, "abn", "字", CONVERTED, "字", "alternate", "native", link] in sources
    assert [CONVERTED, "abn", "字", SECTION, "杉", "alternate", "converted", link] in sources
    assert not any(row[1] == "qv" and row[-1] == link for row in sources)

    single = tmp_path / "converted"
    subprocess.run([*gen, "--target", "tw-simplified", "--inputs", inputs, "--data", data,
                    "--out", single], cwd=tmp_path, env=env, check=True, capture_output=True)
    assert not list(single.glob("overflow-*"))
    for name in ("rows.tsv", "sources.tsv"):
        expected = [row for row in entries(name) if row[0] == CONVERTED]
        assert [line.split("\t") for line in (single / name).read_text(encoding="utf-8").splitlines()[1:]] == expected

    def next_roots(rows, section, prefix):
        return {code[len(prefix)] for mode, code, *_ in rows
                if mode == section and len(code) > len(prefix) and code.startswith(prefix)}

    assert next_roots(first, CONVERTED, "a") == set()
    assert next_roots(first + second, CONVERTED, "a") == {"b"}
    assert next_roots(first + second, CONVERTED, "ab") == {"n"}
    assert next_roots(first + second, SECTION, "x") == {"r"}
    assert "v" in next_roots(first + second, CONVERTED, "x")
    for section, code, *_ in second:
        for length, key in enumerate(code):
            assert key in next_roots(first + second, section, code[:length])

    def reverse_codes(rows, section, text):
        return {code for mode, code, candidate, *_ in rows if mode == section and candidate == text}

    first_codes = reverse_codes(first, SECTION, "杉")
    assert first_codes == {"ttn"}
    assert "qv" in reverse_codes(second, SECTION, "杉")
    assert min(first_codes or reverse_codes(second, SECTION, "杉"), key=len) == "ttn"
    assert reverse_codes(first, SECTION, "松") == set()
    fallback_codes = reverse_codes(first, SECTION, "松") or reverse_codes(second, SECTION, "松")
    assert fallback_codes == {"abn", "qv", "ttn", "xr"}
    assert min(map(len, fallback_codes)) == 2
