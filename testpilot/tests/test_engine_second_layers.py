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


def test_release_caps_each_exact_code_in_existing_order(tmp_path):
    data, inputs = tmp_path / "data", tmp_path / "inputs"
    data.mkdir()
    inputs.mkdir()
    (inputs / "animcjk-5bcfade").mkdir()
    derived = [chr(0x5B70 + offset) for offset in range(24)]
    literals = [chr(0x5C00 + offset) for offset in range(20)]
    files = {
        data / "scope.tsv": "section\ttext\n" + "".join(f"{SECTION}\t{form}\n" for form in derived + literals),
        data / "roots.tsv": "root\tkey\tending\trole\n木\tt\tn\t-\n",
        data / "components.tsv": "component\tparts\n",
        data / "mappings.tsv": "rule_id\troots\tkeys\ttail\tposition\tmodes\n"
        "alt.opt.long\t木木\tab\t-\tany\tT\nfast.opt.short\t木木\ta\tb\tany\tT\n",
        data / "literal.tsv": "section\tcode\ttext\treason\n" + "".join(
            f"{SECTION}\t{code}\t{form}\tfixture\n"
            for code, forms in (("ttn", literals), ("abn", literals[:3]), ("abcd", derived[-2:-1]))
            for form in forms
        ),
        data / "exclude.tsv": "section\tcode\ttext\treason\n"
        + "".join(f"{SECTION}\tttn\t{form}\tfixture\n" for form in derived),
        data / "order.tsv": "section\tcode\top\ttext\trank\tcount\tvalue\n",
        inputs / "ids.txt": "".join(f"U+{ord(form):04X}\t{form}\t⿰木木\n" for form in derived),
        inputs / "Unihan_IRGSources.txt": f"U+{ord(derived[0]):04X}\tkTotalStrokes\t8\n",
        inputs / "Unihan_OtherMappings.txt": f"U+{ord(derived[-1]):04X}\tkBigFive\tA441\n",
        inputs / "Unihan_Variants.txt": "",
        inputs / "Unihan_Readings.txt": f"U+{ord(derived[-3]):04X}\tkHanyuPinlu\tfixture(10)\n",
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
        subprocess.run([*order, "--rows", output / "rows.tsv", "--rules", data / "order.tsv",
                        "--inputs", inputs, "--out", output / "dictionary.tsv",
                        "--overflow-rows", output / "overflow-rows.tsv",
                        "--overflow-out", output / "overflow-dictionary.tsv"],
                       env=env, check=True, capture_output=True)
        return {path.name: path.read_bytes() for path in output.iterdir()}

    artifacts = generate(tmp_path / "first")
    assert artifacts == generate(tmp_path / "second")

    def keys(name):
        return [tuple(line.split("\t")[:3]) for line in artifacts[name].decode().splitlines()[1:]]

    first = keys("dictionary.tsv")
    second = keys("overflow-rows.tsv")
    assert len([row for row in first + second if row[:2] == (SECTION, "abn")]) == 20
    assert [text for mode, code, text in first + second if (mode, code) == (SECTION, "ttn")] == literals
    ranked = [derived[-1], derived[-3], *derived[:-3]]
    assert second == [(SECTION, code, text) for code, remaining in (("ab", 20), ("abn", 17))
                      for text in ranked[:remaining]]
    assert keys("overflow-dictionary.tsv") == second
    assert set(keys("overflow-sources.tsv")) == set(second)


def test_release_single_root_form_adds_component_cut_to_second_layer_only(tmp_path):
    data, inputs = tmp_path / "data", tmp_path / "inputs"
    data.mkdir()
    inputs.mkdir()
    (inputs / "animcjk-5bcfade").mkdir()
    # 佳、位：單根字且結構明確；立：同樣單根但該碼的兩頁已被第一層與字面列占滿；
    # 來：含未知根；隹：查無結構；林：多根字。
    fillers = [chr(0x5C00 + offset) for offset in range(20)]
    forms = "佳位立來隹林" + "".join(fillers)
    ids = {"佳": "⿰亻主", "位": "⿰亻主", "立": "⿰木亻", "來": "⿰木未", "林": "⿰木木"}
    files = {
        data / "scope.tsv": "section\ttext\n" + "".join(f"{SECTION}\t{form}\n" for form in forms)
        + f"{CONVERTED}\t佳\n",
        data / "roots.tsv": "root\tkey\tending\trole\n木\tt\tn\t-\n亻\tp\ti\t-\n主\tz\tn\t-\n"
        "佳\tv\te\t-\n位\tu\te\t-\n立\tg\te\t-\n來\tl\tn\t-\n隹\tw\te\t-\n",
        data / "components.tsv": "component\tparts\n",
        data / "mappings.tsv": "rule_id\troots\tkeys\ttail\tposition\tmodes\n",
        data / "readings.tsv": "section\ttext\trule_id\n",
        data / "literal.tsv": "section\tcode\ttext\treason\n"
        f"{SECTION}\tpzn\t位\tfixture\n"
        + "".join(f"{SECTION}\ttpi\t{form}\tfixture\n" for form in fillers),
        data / "order.tsv": "section\tcode\top\ttext\trank\tcount\tvalue\n",
        inputs / "ids.txt": "".join(f"U+{ord(form):04X}\t{form}\t{shape}\n" for form, shape in ids.items()),
        inputs / "Unihan_IRGSources.txt": "U+4F73\tkTotalStrokes\t8\n",
        inputs / "Unihan_OtherMappings.txt": "U+4F73\tkBigFive\tA441\n",
        inputs / "Unihan_Variants.txt": "",
        inputs / "Unihan_Readings.txt": "",
    }
    for name in ("animcjk-5bcfade/graphicsZhHant.txt", "graphics-bddc96d.txt",
                 "animcjk-5bcfade/graphicsJa.txt"):
        files[inputs / name] = '{"character":"一","medians":[[[0,0],[100,0]]]}\n'
    for path, content in files.items():
        path.write_text(content, encoding="utf-8", newline="\n")

    env = PIPELINE["clean_environment"]()
    gen = PIPELINE["build"](PIPELINE["ENGINE"] / "gen.cpp", tmp_path, env)
    output = tmp_path / "out"
    subprocess.run([*gen, "--target", "release", "--inputs", inputs, "--data", data,
                    "--out", output], cwd=tmp_path, env=env, check=True, capture_output=True)

    def rows(name):
        return [line.split("\t") for line in (output / name).read_text(encoding="utf-8").splitlines()[1:]]

    first, second, sources = rows("rows.tsv"), rows("overflow-rows.tsv"), rows("overflow-sources.tsv")
    assert ["佳"] == [row[2] for row in first if row[:2] == [SECTION, "ve"]]
    # 第一層不因新規則多出任何拆根碼。
    assert not any(row[1] == "pzn" and row[2] == "佳" for row in first)
    assert [SECTION, "pzn", "佳"] in [row[:3] for row in second]
    assert [SECTION, "pzn", "佳", SECTION, "佳", "alternate", "native", "alt.opt.cut.tree.root"] in sources
    assert [CONVERTED, "pzn", "佳", SECTION, "佳", "alternate", "converted", "alt.opt.cut.tree.root"] in sources
    # 與第一層同一筆的列不重複進第二層。
    assert [SECTION, "pzn", "位"] in [row[:3] for row in first]
    assert [SECTION, "pzn", "位"] not in [row[:3] for row in second]
    # 多根字、查無結構、含未知根者不產生。
    for text in "林隹來":
        assert not any(row[2] == text and row[-1].startswith("alt.opt.cut.tree") for row in sources)
    # 兩頁上限仍有效：該碼已有 20 字，立不得再進第二層。
    assert len([row for row in first + second if row[:2] == [SECTION, "tpi"]]) == 20
    assert not any(row[2] == "立" for row in second)
