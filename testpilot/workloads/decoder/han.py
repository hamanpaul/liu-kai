"""Measure native primary-code availability, without reference or exception data."""
import hashlib
import json
import os
import re
import shutil
import subprocess


# Unicode 17.0 PropList.txt, Unified_Ideograph. Excludes punctuation and kana.
HAN = re.compile(r"[\u3400-\u4DBF\u4E00-\u9FFF\uFA0E-\uFA0F\uFA11\uFA13-\uFA14\uFA1F\uFA21"
                 r"\uFA23-\uFA24\uFA27-\uFA29\U00020000-\U0002A6DF\U0002A700-\U0002B81D"
                 r"\U0002B820-\U0002CEAD\U0002CEB0-\U0002EBE0\U0002EBF0-\U0002EE5D"
                 r"\U00030000-\U0003134A\U00031350-\U00033479]")
GRAPHICS = "a28c478b5178e98f67f510b2d52fde08a69dc664654ef43498253b9b764d46ee"


def counts(chars, features, codes):
    metrics = dict(han_total=len(chars), han_generated=0, han_partial=0, han_unknown_shape=0,
                   han_unknown_root=0, han_missing_tail=0)
    for _, row, proposals in zip(chars, features.splitlines(), codes.splitlines(), strict=True):
        roots, last, _, numeral, *_ = row.split()
        # Only measure the primary reading, never an expansion or another tail.
        primary = proposals.partition(b"\t")[0]
        if primary:
            if not re.fullmatch(rb"[a-z]{1,4}", primary):
                raise ValueError("invalid primary code")
            metrics["han_generated"] += 1
            # A long code can omit unknown *interior* components.
            metrics["han_partial"] += b"?" in roots
        elif roots == b"?":
            metrics["han_unknown_shape"] += 1
        elif b"?" in roots[:3] + roots[-1:]:
            metrics["han_unknown_root"] += 1
        elif len(roots) < 3 and numeral == b"0" and last == b"?":
            metrics["han_missing_tail"] += 1
        else:
            raise ValueError("unexplained native abstention")
    metrics["han_unresolved"] = len(chars) - metrics["han_generated"]
    return metrics


BLOCKS = {"G": (0x30000, 0x3134A), "H": (0x31350, 0x323AF),
          "I": (0x2EBF0, 0x2EE5D), "J": (0x323B0, 0x33479)}


def scope_rows(chars):
    return "".join(f"TRADITIONAL\t{ch}\tT\t{ch}\t0\n" for ch in chars).encode()


def extend(job, chars, original, binary, python, invoke):
    """Only fill unassigned keys. Never borrow a code from the shipped data."""
    baseline = {ch: row.partition(b"\t")[0] for ch, row in zip(chars, original.splitlines(), strict=True)}
    pending = {chr(cp): block for block, (start, stop) in BLOCKS.items()
               for cp in range(start, stop + 1) if not baseline[chr(cp)]}
    text = "".join(pending).encode()
    invoke(*python, "b2/generate.py", "extra", "--han-extensions", data=text)
    shapes = (job / "b2/extra/shapes.tsv").read_bytes()
    (job / "shapes.tsv").write_bytes(shapes)
    (job / "scope.tsv").write_bytes(scope_rows(pending))
    features = invoke(*python, "features.py", "features")
    codes = invoke(binary, data=features)
    extra = counts(pending, features, codes)
    accepted = {}
    summary = {block: {"pending": 0, "added": 0} for block in BLOCKS}
    for (ch, block), row, result in zip(pending.items(), features.splitlines(), codes.splitlines(), strict=True):
        summary[block]["pending"] += 1
        primary = result.partition(b"\t")[0]
        if primary and b"?" not in row.split()[0]:
            summary[block]["added"] += 1
            accepted[ch] = primary
    if len(accepted) != extra["han_generated"] - extra["han_partial"]:
        raise ValueError("inconsistent extension count")
    combined = baseline | accepted
    metrics = {"extension_pending": len(pending), "extension_added": len(accepted),
               "added_partial": sum(ch in accepted and b"?" in line.split()[0]
                                    for ch, line in zip(pending, features.splitlines(), strict=True)),
               "existing_changes": sum(bool(k) and combined[c] != k for c, k in baseline.items()),
               "combined_generated": sum(map(bool, combined.values()))}
    data = b"\n".join(combined.values())
    hashes = {k: hashlib.sha256(v).hexdigest() for k, v in
              (("scope", text), ("shapes", shapes), ("features", features), ("native", codes), ("combined", data))}
    # No word frequencies or old order. Write a temporary non-BMP index source
    # in scalar order for the C++ lookup tests only.
    with (job / "extension.tsv").open("wb") as table:
        table.write(b"section\tcode\ttext\tfreq\torder\n")
        for ordinal, char in enumerate(sorted(accepted)):
            table.write(b"TRADITIONAL\t" + accepted[char] + f"\t{char}\t0\t{ordinal}\n".encode())
    hashes["table"] = hashlib.sha256((job / "extension.tsv").read_bytes()).hexdigest()
    return dict(blocks=summary, metrics=metrics, diagnostics=extra, hashes=hashes)


def measure(tmp, output, here, decoder, inputs, python, build, *, extensions=False):
    chars = "".join(ch for ch in map(chr, range(0x110000)) if HAN.fullmatch(ch))
    if len(chars) != 101996:
        raise ValueError("Unicode 17.0 Unified_Ideograph count")
    scope = scope_rows(chars)
    binary = tmp / ("compose.exe" if os.name == "nt" else "compose")
    build(here / "b4/compose.cpp", binary)
    clean = {k: v for k, v in os.environ.items() if not k.startswith("LIUKAI_")}
    sources = {
        "inputs/ids.txt": inputs / "ids.txt", "inputs/Unihan.zip": inputs / "Unihan.zip",
        "graphics.txt": inputs / "graphics-bddc96d.txt", "b2/generate.py": here / "b2/generate.py",
        "b2/roots.py": decoder / "roots.py", "geometry.py": decoder / "geometry.py",
        "features.py": here / "b4/features.py",
    }
    if extensions:
        for block in BLOCKS:
            name = f"IDS-UCS-Ext-{block}.txt"
            sources["inputs/" + name] = inputs / "chise-705448f" / name
    manifest = {}
    for attempt in ("first", "repeat"):
        job = tmp / attempt
        for name, source in sources.items():
            dest = job / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, dest)
        (job / "scope.tsv").write_bytes(scope)
        hashes = {name: hashlib.sha256((job / name).read_bytes()).hexdigest() for name in sources}
        hashes["scope.tsv"] = hashlib.sha256(scope).hexdigest()
        hashes["compose.cpp"] = hashlib.sha256((here / "b4/compose.cpp").read_bytes()).hexdigest()
        hashes["formula.hpp"] = hashlib.sha256((decoder / "formula.hpp").read_bytes()).hexdigest()
        # The isolated B2 generator verifies IDS and Unihan before deriving shapes.
        if hashes["graphics.txt"] != GRAPHICS or manifest.setdefault("inputs", hashes) != hashes:
            raise ValueError("unexpected Unicode workload inputs")

        def invoke(*command, data=b""):
            return subprocess.check_output(command, input=data, env=clean, cwd=job).replace(b"\r\n", b"\n")

        invoke(*python, "b2/generate.py", "han", "--han", data=chars.encode())
        shapes = (job / "b2/han/shapes.tsv").read_bytes()
        (job / "shapes.tsv").write_bytes(shapes)
        features = invoke(*python, "features.py", "features")
        codes = invoke(binary, data=features)
        results = {name: hashlib.sha256(blob).hexdigest()
                   for name, blob in (("shapes.tsv", shapes), ("features", features), ("native", codes))}
        if manifest.setdefault("results", results) != results:
            raise ValueError("non-reproducible Unicode generation")
        if extensions:
            current = extend(job, chars, codes, binary, python, invoke)
            if manifest.setdefault("extended", current) != current:
                raise ValueError("non-reproducible extension readings")
    metrics = {**counts(chars, features, codes), "han_reproducible": 1}
    if extensions:
        metrics.update(manifest["extended"]["metrics"])
        metrics["combined_unresolved"] = len(chars) - metrics["combined_generated"]
        metrics["complete_roots"] = metrics["combined_generated"] - metrics["han_partial"]
        if current["hashes"]["combined"] != "51a06ed53143b22385c6c8f2e6960c9f9961e4029aa43333995cd89bd281b0b3":
            raise ValueError("unexpected Unicode key assignment")
    manifest["metrics"] = metrics
    (output / "han-unicode.json").write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    return metrics
