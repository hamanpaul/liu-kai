"""Host workloads invoked by the liu_kai_decoder TestPilot plugin."""
import csv
import hashlib
import json
import os
from pathlib import Path
import random
import re
import runpy
import shutil
import statistics
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
import zipfile

from liu_kai_testpilot.decoder import ENGINE_COMPARE, ENGINE_INPUTS, INPUT_FILES, REFERENCE, STROKE_FILES

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
DECODER = ROOT / "shared/decoder"
SYNTHETIC = ROOT / "shared/testdata/decoder/entries.tsv"
PYTHON = [sys.executable, "-B", "-I", "-S", "-X", "utf8"]
FREEZE = "6b773f9746c5bb14ba5d342a47999d9b08d3806d9e2a2b1d094f94b15fd52a91"
B4_FREEZE = "93ba8e860db3f72afedaa063481b824250dbbef50f41a171c87867bb331d2f18"
PRODUCT_SHA256 = "3f1de18e3e25524d14e71602272f21d95a039af905664f571647283415b07e6a"
BASE_COMMIT = "9217964f96665fbbfb409d47bfd9591fb0f13f0d"
A2_CONTROL = "4bcfde2d309c1749d2d0712ccc9880b23b53150f"
EXE = ".exe" if os.name == "nt" else ""


def check(ok, reason):
    if not ok:
        raise ValueError(reason)


def run(*command, env=None):
    subprocess.run(command, check=True, env=env, stdout=subprocess.DEVNULL)


def write(path, obj):
    path.write_text(json.dumps(obj, indent=2, sort_keys=True) + "\n", encoding="utf-8")


def build(source, binary, *flags):
    run(os.environ.get("CXX", "g++"), "-std=c++17", "-O3", "-Wall", "-Wextra", "-Werror",
        "-pedantic-errors", "-finput-charset=UTF-8", "-I", DECODER, source, *flags, "-o", binary)


def compile_index(source, dest):
    run(*PYTHON, DECODER / "compile_index.py", source, dest)


def contract(tmp):
    image = tmp / "test.bin"
    binary = tmp / ("test" + EXE)
    compile_index(SYNTHETIC, image)
    build(DECODER / "test.cpp", binary)
    run(binary, image)
    primary = tmp / ("primary" + EXE)
    build(HERE / "primary.cpp", primary)
    runpy.run_path(str(HERE / "structure_contract.py"))["check_sections"](DECODER, primary)
    # Exercise the benchmark writer with more candidates than its synthetic
    # frequency scale can distinguish. The A2 order field must retain ties.
    fixture = tmp / "crowded/first"
    fixture.mkdir(parents=True)
    rows = ["section\tcode\ttext\tposition\tvariant\n"]
    rows.extend(f"TRADITIONAL\t,q\t{chr(0x4e00+i)}\t{i+1}\t0\n" for i in range(66))
    (fixture / "dictionary.tsv").write_text("".join(rows), encoding="utf-8")
    files, metrics = prepare_images(tmp, ("crowded",))
    read = runpy.run_path(str(DECODER / "compile_index.py"))["source_rows"]
    decoded = read(files[0].read_bytes())["TRADITIONAL"]
    check([r[1] for r in decoded] == list(range(0x4e00, 0x4e00+66)), "lost or reordered candidates")
    check([r[2] for r in decoded] == list(range(63, -1, -1)) + [0, 0], "bad synthetic frequency")
    return {"verified": 1, "bytes": image.stat().st_size, **metrics}


def reproduce(tmp, output):
    # No baseline or evaluator is staged until BOTH blinded generations finish.
    data = Path(os.environ["LIUKAI_BENCH_DATA"])
    b3 = tmp / "b3"
    b3.mkdir()
    for name in INPUT_FILES:
        target = tmp / name
        target.parent.mkdir(exist_ok=True, parents=True)
        shutil.copyfile(data / name, target)
    shutil.copyfile(DECODER / "geometry.py", b3 / "geometry.py")
    shutil.copyfile(HERE / "b3/generate.py", b3 / "generate.py")
    clean = {k: v for k, v in os.environ.items() if not k.startswith("LIUKAI_")}
    b2 = tmp / "b2"
    b2.mkdir()
    shutil.copyfile(HERE / "b2/generate.py", b2 / "generate.py")
    shutil.copyfile(DECODER / "roots.py", b2 / "roots.py")
    # B2 regenerates its B1 layered control. B3 pins both intermediate hashes.
    run(*PYTHON, b2 / "generate.py", "first", env=clean)
    shutil.copyfile(b2 / "first/freeze.json", output / "b2-freeze.json")
    for attempt in ("first", "repeat"):
        run(*PYTHON, b3 / "generate.py", attempt, env=clean)
    first, repeat = b3 / "first", b3 / "repeat"
    freeze = (first / "freeze.json").read_bytes()
    check(hashlib.sha256(freeze).hexdigest() == FREEZE, "unknown B3 freeze")
    manifest = json.loads(freeze)
    check(manifest["reads"] == sorted(manifest["inputs"]), "unexpected generator reads")
    for file, digest in {**manifest["files"], "freeze.json": FREEZE}.items():
        payload = (first / file).read_bytes()
        check(payload == (repeat / file).read_bytes(), "non-reproducible generation")
        check(hashlib.sha256(payload).hexdigest() == digest, "changed generated data")
    (output / "freeze.json").write_bytes(freeze)
    return {"identical": 1, **{k: sum(s[k] for s in manifest["sections"].values())
                              for k in ("pairs", "keys")}}


def stage_strokes(tmp):
    data = Path(os.environ["LIUKAI_BENCH_DATA"])
    hashes = ("0ef2ff93d3b9724b6bb12d2d8c805bf075e911bd0c11e69b774339808e02c7c8",
              "60d53220b3b09935c912a8cf1b7d3ba256af0803b7b0abb3b1bb1ba5f1c3e795")
    for name, expected in zip(STROKE_FILES, hashes, strict=True):
        payload = (data / name).read_bytes()
        check(hashlib.sha256(payload).hexdigest() == expected, "unexpected stroke data: " + Path(name).name)
        (tmp / "inputs" / Path(name).name).write_bytes(payload)


def component_rules(tmp, output):
    # The two independent runs only see public inputs and B2/B3 outputs.
    folder = tmp / "b4"
    folder.mkdir()
    clean = {k: v for k, v in os.environ.items() if not k.startswith("LIUKAI_")}
    sources = {
        "features.py": HERE / "b4/features.py", "geometry.py": tmp / "b3/geometry.py",
        "graphics.txt": tmp / INPUT_FILES[2], "shapes.tsv": tmp / "b2/first/shapes.tsv",
        "scope.tsv": tmp / "b2/first/scope.tsv", "b3.tsv": tmp / "b3/first/dictionary.tsv",
        "changes.tsv": tmp / "b3/first/changes.tsv", "formula.hpp": DECODER / "formula.hpp",
        "compose.cpp": HERE / "b4/compose.cpp",
    }
    binary = folder / ("compose" + EXE)
    build(sources["compose.cpp"], binary)
    manifest = {"inputs": {key: hashlib.sha256(src.read_bytes()).hexdigest() for key, src in sources.items()}}
    for attempt in ("first", "repeat"):
        job = folder / attempt
        job.mkdir()
        for key, source in sources.items():
            shutil.copyfile(source, job / key)

        def invoke(*command, data=b""):
            return subprocess.check_output(command, input=data, env=clean, cwd=job).replace(b"\r\n", b"\n")

        features = invoke(*PYTHON, "features.py", "features")
        (job / "features.txt").write_bytes(features)
        codes = invoke(binary, data=features)
        (job / "codes.tsv").write_bytes(codes)
        files = {"features": features, "native": codes}
        for profile, filename in (("inclusive", "dictionary.tsv"), ("compact", "compact.tsv")):
            files[filename] = invoke(*PYTHON, "features.py", profile)
            (job / filename).write_bytes(files[filename])
        hashes = {name: hashlib.sha256(buf).hexdigest() for name, buf in files.items()}
        check(manifest.setdefault("files", hashes) == hashes, "non-reproducible B4")
    frozen = (json.dumps(manifest, indent=2, sort_keys=True) + "\n").encode()
    check(hashlib.sha256(frozen).hexdigest() == B4_FREEZE, "unknown B4 freeze")
    (output / "b4-freeze.json").write_bytes(frozen)
    native = codes.decode("ascii").splitlines()
    scope = (folder / "first/scope.tsv").read_text(encoding="utf-8").splitlines()
    aliases = {tuple(s.split("\t")[:2]): k.split("\t") for s, k in zip(scope, native, strict=True)}
    check("pyy" in aliases["TRADITIONAL", "佳"], "component expansion")
    result = {"structural_alias": 1, "b4_reproducible": 1}
    for name in ("dictionary.tsv", "compact.tsv"):
        entries = [row.split("\t") for row in files[name].decode().splitlines()[1:]]
        prefix = "b4" if name == "dictionary.tsv" else "compact"
        result[prefix + "_alias"] = int(any(row[:3] == ["TRADITIONAL", "pyy", "佳"] for row in entries))
        result[prefix + "_pairs"] = len(entries)
        result[prefix + "_keys"] = len({(s, k) for s, k, *_ in entries})
    return result


def compare(tmp, output, profile="b3"):
    b3 = tmp / "b3"
    shutil.copyfile(HERE / "b3/evaluate.py", b3 / "evaluate.py")
    run(*PYTHON, b3 / "evaluate.py", profile)
    shutil.copyfile(b3 / "evaluation.json", output / "evaluation.json")
    results = json.loads((output / "evaluation.json").read_bytes())
    if profile == "ranking":
        return {name + "_" + k: v for name, scores in results.items() for k, v in scores.items()}
    stats = results["ALL"]
    if profile == "b4":
        return {name.lower() + "_" + k: v for name, scores in stats.items() for k, v in scores.items()}
    metrics = stats["B3"]
    metrics["different_lists"] = metrics["ref_keys"] - metrics["full"]
    for rule in ("geometry", "order", "short"):
        metrics[rule] = stats[rule]["new_hits"]
    return metrics


def prepare_images(tmp, names):
    files, metrics = [], {}
    modes = ("TRADITIONAL", "SIMPLIFIED", "TW_SIMPLIFIED", "JAPANESE")
    for name in names:
        rows = tmp / (name + ".tsv")
        expected = tmp / (name + ".rows")
        image = tmp / (name + ".bin")
        counts = dict.fromkeys(modes, 0)
        with rows.open("w", encoding="utf-8") as table, expected.open("w", encoding="ascii") as oracle:
            table.write("section\tcode\ttext\tfreq\torder\n")
            source = (tmp / "b2/first" / (name + ".tsv") if name in ("plain", "layered")
                      else tmp / name / "first/dictionary.tsv")
            for line in source.read_text(encoding="utf-8").splitlines()[1:]:
                mode, code, text, pos, _ = line.split("\t")
                # Synthetic frequencies bottom out at zero. Keep every row
                # in its original order, including positions beyond 64.
                position = int(pos)
                check(position >= 1, "invalid candidate position")
                freq, order = max(0, 64 - position), counts[mode]
                metrics[name + "_max_position"] = max(metrics.get(name + "_max_position", 0), position)
                table.write(f"{mode}\t{code}\t{text}\t{freq}\t{order}\n")
                oracle.write(f"{modes.index(mode)} {code} {ord(text)} {freq} {order}\n")
                counts[mode] += 1
        compile_index(rows, image)
        metrics[name + "_bytes"] = image.stat().st_size
        files.extend((image, expected))
    return files, metrics


def split_extension(tmp):
    # Use only frozen B2 and B3. No production data or user input in this trace.
    def lines(stage):
        return (tmp / stage / "first/dictionary.tsv").read_text(encoding="utf-8").splitlines()

    base, new = lines("b2"), lines("b3")
    known = {tuple(line.split("\t")[:3]) for line in base[1:]}
    delta = [line for line in new[1:] if tuple(line.split("\t")[:3]) not in known]
    check(len(base) + len(delta) == len(new), "lost primary entries")
    folder = tmp / "extension/first"
    folder.mkdir(parents=True)
    (folder / "dictionary.tsv").write_text("\n".join([new[0], *delta]) + "\n", encoding="utf-8")


def demand_metrics(records):
    metrics = {}
    for percent in (0, 1, 10, 100):
        for name in ("main", "demand", "eager"):
            series = [r for r in records if int(r["percent"]) == percent and r["policy"] == name]
            check([(int(r["round"]), int(r["batch"])) for r in series] ==
                  [(i, j) for i in range(9) for j in range(9)], "missing policy sample")
            ns = [float(r["ns"]) for r in series]
            check(min(ns) > 0, "invalid timing")
            key = f"{name}_{percent}_"
            metrics[key + "ns"] = statistics.median(statistics.median(ns[i:i+9]) for i in range(0, 81, 9))
            metrics[key + "reads"] = int(series[0]["reads"])
    return {**metrics, "samples": len(records)}


def benchmark(tmp, output, names=("b2", "b3")):
    if names[1] == "extension":
        split_extension(tmp)
    binary = tmp / ("bench" + EXE)
    # The scratch directory belongs to this one action. Use the exact same
    # executable for all paired measurements in the action.
    if not binary.exists():
        build(HERE / "benchmark.cpp", binary)
    files, metrics = prepare_images(tmp, names)
    metrics["rounds"] = 9
    checks, speed = output / "checks.csv", output / "speed.csv"
    run(binary, *files, checks, speed, *names)
    with checks.open(encoding="ascii") as f:
        for name, row in zip(names, csv.DictReader(f), strict=True):
            metrics.update({name + "_" + k: int(v) for k, v in row.items()})
    check(metrics[names[0]+"_probes"] == metrics[names[1]+"_probes"], "probe counts")
    metrics["probes_per_index"] = metrics[names[0]+"_probes"]
    with speed.open(encoding="ascii") as f:
        records = list(csv.DictReader(f))
    if names[1] == "extension":
        return {**metrics, **demand_metrics(records)}
    for scenario in ("stroke", "exact", "reverse", "next"):
        for name in names:
            series = [r for r in records if r["scenario"] == scenario and r["index"] == name]
            check([int(r["round"]) for r in series] == list(range(9)), "missing timing sample")
            ns = [float(r["ns"]) for r in series]
            check(min(ns) > 0, "invalid timing")
            metrics[scenario + "_queries"] = int(series[0]["count"])
            metrics[name.lower() + "_" + scenario + "_ns"] = statistics.median(ns)
    return metrics


def windows_events(tmp):
    binary, image, result = tmp / ("events" + EXE), tmp / "test.bin", tmp / "result.json"
    compile_index(SYNTHETIC, image)
    build(HERE / "events.cpp", binary, "-I", ROOT / "windows/native")
    run(binary, SYNTHETIC, image, result)
    build(ROOT / "windows/native/tests/engine_long_english_tests.cpp", binary)
    run(binary)
    build(ROOT / "windows/native/tests/engine_loader_tests.cpp", binary)
    run(binary)
    return json.loads(result.read_bytes())


def windows_dist():
    root = ROOT / "windows"
    dist = Path(os.environ["LIUKAI_WINDOWS_DIST"]).resolve()
    check(dist.is_relative_to((root / "dist").resolve()), "expected a build under windows/dist")
    package = dist / "source/bundle/package"
    # Exercise a newer test build before the release version is bumped.
    if (dist / "wix/TEST-ONLY.txt").is_file():
        version = json.loads((package / "manifest.json").read_bytes())["version"]
    else:
        version = (root / "VERSION").read_text().strip()
    check(re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", version), "invalid product version")
    runtime = package / "versions" / version / "x64"
    image = runtime / "dictionary.a2"
    check(not (runtime / "dictionary.tsv").exists(), "duplicate dictionary")
    check(hashlib.sha256(image.read_bytes()).hexdigest() == PRODUCT_SHA256, "packaged A2 differs")
    expected = runpy.run_path(str(DECODER / "compile_index.py"))["OVERFLOW_SHA256"]
    check(hashlib.sha256((runtime / "overflow.a2").read_bytes()).hexdigest() == expected,
          "packaged overflow index differs")
    check((runtime / "THIRD_PARTY_NOTICES.md").is_file(), "missing licensing information")
    installer = dist / "release" / f"liu-kai-windows-{version}-x64-setup.exe"
    return version, dist, runtime, installer


def windows_sandbox(tmp, output, upgrade=False):
    version, dist, runtime, installer = windows_dist()
    packet = tmp / "packet"
    scripts = packet / "windows/native/tests"
    scripts.mkdir(parents=True)
    tests = ROOT / "windows/native/tests"
    host = tmp / "host"
    toolchain = Path(shutil.which(os.environ.get("CXX", "g++"))).parent
    run("pwsh", "-NoProfile", "-File", tests / "run-input-host-tests.ps1",
        "-ToolchainBin", toolchain, "-WorkDir", host)
    for name in ("input_host_fixture.exe", "input_host_identity.dll", "host-contract-result.json"):
        shutil.copyfile(host / name, packet / name)
    for name in ("input_host_identity.cpp", "input_host_fixture.cs", "input_host_oracle.hpp",
                 "input-host-process.ps1", "run-input-sandbox-tests.ps1"):
        shutil.copyfile(tests / name, scripts / name)
    shutil.copyfile(HERE / "sandbox-guest.ps1", packet / "guest.ps1")
    shutil.copyfile(installer, packet / "setup.exe")
    expected = {"version": version, "image": PRODUCT_SHA256,
                "setup": hashlib.sha256((packet / "setup.exe").read_bytes()).hexdigest(),
                "dll": hashlib.sha256((runtime / "BoshiamyTsf.dll").read_bytes()).hexdigest()}
    check(f"{expected['setup']}  {installer.name}" in (dist / "release/SHA256SUMS.txt").read_text().splitlines(),
          "release setup mismatch")
    if upgrade:
        check(tuple(map(int, version.split("."))) > (0, 1, 6), "expected a newer version")
        previous = packet / "previous.exe"
        shutil.copyfile(os.environ["LIUKAI_REFERENCE_SETUP"], previous)
        expected["previous"] = hashlib.sha256(previous.read_bytes()).hexdigest()
        check(expected["previous"] == "5325f850ee7cb68b3a33f0cd1681c97ede4ab6c9c67d6374d45aaab955ad2cfa",
              "expected Windows 0.1.6")
        run("pwsh", "-NoProfile", "-File", HERE / "rollback-bundle.ps1",
            "-Dist", dist, "-OutputDir", tmp, "-RuntimeVersion", version)
        rollback = packet / "rollback.exe"
        shutil.copyfile(tmp / rollback.name, rollback)
        expected["rollback"] = hashlib.sha256(rollback.read_bytes()).hexdigest()
    write(packet / "expected.json", expected)
    write(output / "expected.json", expected)
    guest = output / "guest"
    guest.mkdir()
    run("pwsh", "-NoProfile", "-File", HERE / "sandbox.ps1", "-Packet", packet, "-Guest", guest)
    result = json.loads((guest / "result.json").read_bytes())
    check(result["verified"] == expected, "unexpected installation")
    return {"installed_image": 1, "os_input_cases": len(result["passed"]),
            "upgraded_and_removed": int(result.get("upgraded_and_removed") is True),
            "focus_shift": int("winforms_textbox-shift_english-focus_away_back" in result["passed"])}


def windows_flags():
    return subprocess.check_output(["pwsh", "-NoProfile", "-NonInteractive", "-File",
                                    ROOT / "windows/native/windows-target-flags.ps1"], text=True).splitlines()


def windows_package(tmp, output):
    root = ROOT / "windows"
    _, dist, runtime, installer = windows_dist()
    package = dist / "source/bundle/package"
    image = runtime / "dictionary.a2"
    tests = root / "native/tests"
    flags = windows_flags()
    (root / "build").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=root / "build", prefix="decoder-tsf-") as work:
        exe = Path(work) / "test.exe"
        for test in ("tsf_binary_uiless_input_tests", "installer_package_uninstall_tests"):
            run(os.environ.get("CXX", "g++"), *flags, "-std=c++17", "-static", "-municode", "-O2",
                tests / (test + ".cpp"), "-lole32", "-loleaut32", "-luuid", "-lgdi32",
                "-ladvapi32", "-lbcrypt", "-lshlwapi", "-o", exe)
            if test == "tsf_binary_uiless_input_tests":
                run("pwsh", "-NoProfile", "-NonInteractive", "-File", tests / "run-tsf-binary-uiless-tests.ps1",
                    "-TestExe", exe, "-ReleaseRoot", dist / "source")
            else:
                run(exe, package, tmp / "inventory")
    files = (image, runtime / "overflow.a2", runtime / "THIRD_PARTY_NOTICES.md",
             runtime / "BoshiamyTsf.dll", dist / "wix/LiuKai.msi", installer)
    write(output / "payload.json", {f.name: {"bytes": f.stat().st_size,
          "sha256": hashlib.sha256(f.read_bytes()).hexdigest()} for f in files})
    return {"image_verified": 1, "tsf_verified": 1, "inventory_verified": 1}


def baseline(tmp, *paths, commit=BASE_COMMIT):
    archive = tmp / "base.zip"
    run("git", "archive", "--format=zip", "-o", archive, commit, *paths)
    base = tmp / ("base-" + commit[:12])
    with zipfile.ZipFile(archive) as source:
        source.extractall(base)
    return base


def build_comparison(tmp, source, binary):
    # Use the actual pre-A2 TSV reader. Never measure the new adapter as the old release.
    old = baseline(tmp, "windows/native/*.hpp")
    build(source, binary, "-I", old / "windows/native", "-lpsapi")


def windows(tmp, output):
    contract = runpy.run_path(str(HERE / "layers.py"))["fixture"](tmp)
    binary = tmp / "layers.exe"
    build(HERE / "windows_layers.cpp", binary, "-I", ROOT / "windows/native", "-static")
    run(binary, tmp, contract)
    files, metrics = prepare_images(tmp, ("b3",))
    return {**metrics, **windows_profile(tmp, output, tmp / "b3.tsv", files[0])}


def windows_profile(tmp, output, table, image):
    binary = tmp / "profile.exe"
    build_comparison(tmp, HERE / "windows.cpp", binary)
    metrics = {"tsv_bytes": table.stat().st_size, "baseline_commit": BASE_COMMIT}

    def collect(action):
        return subprocess.check_output([binary, action, table, image], text=True)

    timings = "round,shared,pairs,keys,strokes,ns\n" + collect("compare")
    (output / "windows-stroke.csv").write_text(timings, encoding="ascii")
    rows = list(csv.DictReader(timings.splitlines()))
    check(len(rows) == 18, "missing timing samples")
    metrics.update({k: int(rows[0][k]) for k in ("pairs", "keys", "strokes")})
    samples = ["format,pairs,load_us,private_delta,working_set_delta\n"]
    for trial in range(5):
        for name in (("index", "tsv") if trial % 2 else ("tsv", "index")):
            samples.append(name + "," + collect(name))
    (output / "windows-load.csv").write_text("".join(samples), encoding="ascii")
    for which, name in enumerate(("tsv", "index")):
        metrics[name + "_stroke_ns"] = statistics.median(
            float(r["ns"]) for r in rows if int(r["shared"]) == which)
        loads = [s for s in csv.DictReader(samples) if s["format"] == name]
        check(len(loads) == 5 and all(int(s["pairs"]) == metrics["pairs"] for s in loads), "load samples")
        for key in ("load_us", "private_delta", "working_set_delta"):
            metrics[name + "_" + key] = statistics.median(int(s[key]) for s in loads)
    return metrics


def gradle(*tasks):
    wrapper = ROOT / ("gradlew.bat" if os.name == "nt" else "gradlew")
    options = ["--offline"] if os.environ.get("LIUKAI_GRADLE_OFFLINE") == "1" else []
    run(wrapper, "--no-daemon", "--max-workers=2", "-Pkotlin.compiler.execution.strategy=in-process",
        "--console=plain", *options, *tasks)


def portable_package(tmp):
    version, dist, runtime, _ = windows_dist()
    package = dist / "release" / f"liu-kai-windows-{version}-x64-portable.zip"
    check(f"{hashlib.sha256(package.read_bytes()).hexdigest()}  {package.name}" in
          (dist / "release/SHA256SUMS.txt").read_text().splitlines(), "release portable mismatch")
    with zipfile.ZipFile(package) as archive:
        archive.extractall(tmp / "portable")
    folder, = (tmp / "portable").iterdir()
    names = {path.name for path in folder.iterdir()}
    shared = {path.name for path in runtime.iterdir()
              if path.name != "BoshiamyTsf.dll" and not path.name.endswith("-source.json")}
    check(names == shared | {"LiuKaiPortable.exe", "README.txt"}, "unexpected portable files")
    check(all((folder / name).read_bytes() == (runtime / name).read_bytes() for name in shared),
          "portable files differ from the installed edition")
    return package, folder


def windows_portable(tmp, output):
    _, folder = portable_package(tmp)
    # The parity test loads the packaged tables, never the hook program.
    binary, result = folder / "parity.exe", output / "parity.json"
    run(os.environ.get("CXX", "g++"), *windows_flags(), "-std=c++17", "-static", "-municode", "-O1",
        ROOT / "windows/native/tests/portable_parity_tests.cpp", "-lole32", "-loleaut32", "-luuid",
        "-lgdi32", "-ladvapi32", "-lbcrypt", "-o", binary)
    run(binary, result)
    return {**json.loads(result.read_bytes()), "package": 1}


def windows_portable_input(tmp, output):
    package, _ = portable_package(tmp)
    packet, guest = tmp / "packet", output / "guest"
    packet.mkdir()
    guest.mkdir()
    tests = ROOT / "windows/native/tests"
    framework = Path(os.environ["WINDIR"]) / "Microsoft.NET/Framework64/v4.0.30319"
    runner = packet / "portable_input_tests.exe"
    references = ["WPF/PresentationFramework.dll", "WPF/PresentationCore.dll", "WPF/WindowsBase.dll",
                  "WPF/UIAutomationClient.dll", "WPF/UIAutomationTypes.dll", "System.Xaml.dll", "System.Windows.Forms.dll", "System.Drawing.dll"]
    run(framework / "csc.exe", "/nologo", "/target:exe", "/platform:x64", "/codepage:65001", f"/out:{runner}",
        *(f"/r:{framework / name}" for name in references), tests / "portable_input_tests.cs")
    script = tests / "run-portable-input-tests.ps1"
    if os.environ.get("GITHUB_ACTIONS") == "true":
        # The hosted runner is itself a disposable machine; the script verifies that.
        run("powershell", "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File", script,
            "-Package", package, "-OutputDir", guest, "-Runner", runner)
    else:
        shutil.copyfile(package, packet / "portable.zip")
        shutil.copyfile(script, packet / script.name)
        shutil.copyfile(HERE / "portable-guest.ps1", packet / "guest.ps1")
        run("pwsh", "-NoProfile", "-File", HERE / "sandbox.ps1", "-Packet", packet, "-Guest", guest)
    result = json.loads((guest / "result.json").read_bytes())
    return {"passed": len(result["passed"]), "failed": len(result["failed"]),
            "hooked_us_per_key": round(result["hooked_us_per_key"])}


def windows_gradle_delta(tmp, output):
    # Compare baseline failures, never use this control as a release gate.
    base = baseline(tmp)

    def failures(root):
        try:
            gradle("--project-dir", root, ":core:test")
        except subprocess.CalledProcessError as exc:
            if exc.returncode != 1:
                raise
        reports = root / "core/build/test-results/test"
        tests = [test for xml in reports.glob("TEST-*.xml") for test in ET.parse(xml).iter("testcase")]
        check(tests, "missing core test reports")
        return {t.get("classname") + "." + t.get("name"): t.find("failure").get("type")
                for t in tests if t.find("failure") is not None}

    before, after = failures(base), failures(ROOT)
    write(output / "core-failures.json", {"revision": BASE_COMMIT, "before": before, "after": after})
    return {"baseline_failed": len(before), "current_failed": len(after),
            "new_failures": len(after.items() - before.items())}


def java_probe(tmp):
    java = Path(os.environ["JAVA_HOME"])
    run(java / "bin" / ("javac" + EXE), "--release", "8", "-encoding", "UTF-8", "-d", tmp,
        DECODER / "jni/NativeIndex.java", HERE / "DecoderSmoke.java")
    image = tmp / "synthetic.bin"
    compile_index(SYNTHETIC, image)
    return image


def jni_metrics(times):
    ns = json.loads(times.read_bytes())
    check(len(ns) == 9 and min(ns) > 0, "invalid JNI timing")
    return {"verified": 1, "jni_exact_ns": statistics.median(ns) / 100000}


def host_library(tmp):
    java = Path(os.environ["JAVA_HOME"])
    include, src = java / "include", DECODER / "jni"
    platform, library = {"win32": ("win32", "liukai_decoder.dll"),
                         "linux": ("linux", "libliukai_decoder.so")}[sys.platform]
    flags = ["-static"] if os.name == "nt" else ["-fPIC"]
    build(src / "decoder.cpp", tmp / library, "-shared", "-fno-exceptions", "-I", include, "-I", include / platform, *flags)
    return java / "bin" / ("java" + EXE)


def jni(tmp, output):
    java = host_library(tmp)
    image, times = java_probe(tmp), output / "jni-batches-ns.json"
    run(java, "-Djava.library.path=" + str(tmp), "-cp", tmp,
        "DecoderSmoke", image, times)
    return jni_metrics(times)


def event_jar():
    gradle(":core:decoderProbeJar")
    return ROOT / "core/build/libs/decoder-probe.jar"


def events(tmp, source=SYNTHETIC, compiled=None):
    java = host_library(tmp)
    fixture = tmp / "layered-fixture"
    fixture.mkdir()
    contract = runpy.run_path(str(HERE / "layers.py"))["fixture"](fixture)
    image = compiled or tmp / "synthetic.bin"
    if not compiled:
        compile_index(source, image)
    jar = event_jar()
    pair = [image, image.with_name("overflow.a2")] if image.with_name("overflow.a2").is_file() else []
    run(java, "-Djava.library.path=" + str(tmp), "-cp", jar, "ProductLayersKt",
        fixture / "dictionary.a2", fixture / "overflow.a2", contract, *pair)
    run(java, "-Djava.library.path=" + str(tmp), "-cp", jar, "DecoderEventsKt",
        source, image, tmp / "events.json")
    return json.loads((tmp / "events.json").read_bytes())


def control_table(tmp):
    # This is an independent *reader* check after the B3 freeze. Never ship this image.
    source = Path(os.environ.pop("LIUKAI_REFERENCE_TSV"))
    content = source.read_bytes()
    check(hashlib.sha256(content).hexdigest() == "e2457a8f88fbca1f529d8350f25cdd9d1ef2542d287c7c09f76d60d943f73261",
          "unrecognised reference")
    table = tmp / "control.tsv"
    table.write_bytes(content)
    return table


def bundle(tmp):
    control_table(tmp)
    apk = os.environ.pop("LIUKAI_REFERENCE_APK")
    subprocess.run([*PYTHON, HERE / "layouts/images.py", apk], cwd=tmp, check=True)
    return {"bundle_identical": 1}


def layouts(tmp, output):
    """Only the frozen comparison phase can create historical format images."""
    table = control_table(tmp)
    subprocess.run([*PYTHON, HERE / "layouts/images.py"], cwd=tmp, check=True)
    binary = tmp / "layouts.exe"
    build_comparison(tmp, HERE / "layouts/bench.cpp", binary)
    names = ["tsv", "sorted", "prefix", "tight", "mph", "trie", "hint"]
    metrics = {"layouts": len(names), "rounds": 9}
    seen = {}

    def probe(action, name):
        raw = subprocess.check_output([binary, action, name, table.name, ".", "9"], cwd=tmp, encoding="ascii")
        return list(csv.reader(raw.splitlines()))

    with (output / "verified.csv").open("w", newline="", encoding="ascii") as f:
        writer = csv.writer(f)
        writer.writerow(["type", "rows", "codes", "reverse", "negative", "assist_probes", "assist_matches"])
        for name in names:
            row, = probe("verify", name)
            check(len(row) == 7 and row[0] == name and seen.setdefault("verified", row[1:]) == row[1:],
                  "layout verification")
            writer.writerow(row)
            path = table if name == "tsv" else tmp / (name + ".bin")
            metrics[name + "_bytes"] = path.stat().st_size
    rng = random.Random(2601)
    with (output / "timings.csv").open("w", newline="", encoding="ascii") as t, \
            (output / "memory.csv").open("w", newline="", encoding="ascii") as m:
        timings, memory = csv.writer(t), csv.writer(m)
        timings.writerow(["trial", "type", "test", "queries", "checksum", "batch", "ns_per_query"])
        memory.writerow(["trial", "type", "scope", "first_ns", "private0", "private1",
                         "ws0", "ws1", "peak_ws", "mapped_resident", "guard"])
        for trial in range(metrics["rounds"]):
            rng.shuffle(names)
            for name in names:
                for scope in ("trad", "full"):
                    row, = probe(scope, name)
                    check(len(row) == 10 and row[:2] == [name, scope], "memory sample")
                    memory.writerow([trial, *row])
                rows = probe("speed", name)
                expected = {(test, i) for test in ("all", "trad", "mixed", "stroke", "reverse")
                            for i in range(9)}
                for label, test, count, digest, batch, ns in rows:
                    expected.remove((test, int(batch)))
                    check(label == name and float(ns) > 0 and
                          seen.setdefault(test, (count, digest)) == (count, digest), "timing mismatch")
                    timings.writerow([trial, label, test, count, digest, batch, ns])
                check(not expected, "missing timings")
    return {**metrics, "verified": 1}


def offline_control(tmp, output):
    table = control_table(tmp)
    image = tmp / "control.bin"
    compile_index(table, image)
    return verify_image(tmp, output, table, image)


def verify_native(tmp, output, table, image):
    oracle = tmp / "control.rows"
    modes = ("TRADITIONAL", "SIMPLIFIED", "TW_SIMPLIFIED", "JAPANESE")
    with oracle.open("w", encoding="ascii") as rows:
        for line in table.read_text(encoding="utf-8-sig").splitlines()[1:]:
            mode, key, text, weight, rank = line.split("\t")
            rows.write(f"{modes.index(mode)} {key} {ord(text)} {weight} {rank}\n")
    binary, checks = tmp / ("verify" + EXE), output / "control.csv"
    build(HERE / "benchmark.cpp", binary)
    run(binary, image, oracle, checks)
    with checks.open(encoding="ascii") as f:
        return {"control_" + k: int(v) for k, v in next(csv.DictReader(f)).items()}


def verify_image(tmp, output, table, image, *, replay_windows=False):
    metrics = verify_native(tmp, output, table, image)
    kotlin = events(tmp, table, image)
    metrics.update({"kotlin_" + k: v for k, v in kotlin.items()})
    if replay_windows and os.name == "nt":
        binary, replay = tmp / "events.exe", tmp / "windows.json"
        build(HERE / "events.cpp", binary, "-I", ROOT / "windows/native")
        run(binary, table, image, replay, "--all")
        windows = json.loads(replay.read_bytes())
        check(windows["codes"] == metrics["control_keys"], "incomplete Windows key replay")
        check(windows["events"] == metrics["kotlin_typed"], "different replay lengths")
        metrics.update({"windows_" + k: v for k, v in windows.items()})
    return {**metrics, "control_bytes": image.stat().st_size}


def product_windows_profile(tmp, output, table, image, expected):
    old = baseline(tmp, "windows/native/*.hpp")
    prior = baseline(tmp, "windows/native/*.hpp", "shared/decoder/index.hpp", commit=A2_CONTROL)
    source = HERE / "windows_engine.cpp"
    flags = subprocess.check_output(["pwsh", "-NoProfile", "-NonInteractive", "-File",
                                     ROOT / "windows/native/windows-release-flags.ps1"], text=True).splitlines()
    for name, root, asset in (("tsv", old, table), ("prior", prior, image), ("index", ROOT, image)):
        runtime = tmp / name
        runtime.mkdir()
        shutil.copyfile(asset, runtime / ("dictionary" + asset.suffix))
        profile_flags = [] if name == "tsv" else ["-DLIUKAI_PROFILE_INDEX", "-I", root / "shared/decoder"]
        run(os.environ.get("CXX", "g++"), *flags, *profile_flags, "-I", root / "windows/native",
            source, "-lpsapi", "-o", tmp / (name + ".exe"))
    script = tmp / "script.txt"
    with table.open(encoding="utf-8-sig") as data:
        modes = ("TRADITIONAL", "SIMPLIFIED", "TW_SIMPLIFIED", "JAPANESE")
        keys = dict.fromkeys((modes.index(r["section"]), r["code"])
                             for r in csv.DictReader(data, delimiter="\t", quoting=csv.QUOTE_NONE))
    check(len(keys) == expected["control_keys"], "incomplete Windows script")
    script.write_text("".join(f"{mode} {key}\n" for mode, key in keys), encoding="ascii")
    fields = "load_us,first_us,private_delta,working_set_delta,events,p50_ns,p95_ns,p99_ns"
    samples = ["trial,format," + fields + ",prefixes,digest,mask_ns\n"]
    reference = None
    # Balance order effects by testing every permutation once.
    from itertools import permutations
    formats = ("tsv", "prior", "index")
    for trial, sequence in enumerate(permutations(formats)):
        for name in sequence:
            trace = tmp / "trace.txt"
            row = subprocess.check_output([tmp / (name + ".exe"), tmp / name, script, trace], text=True)
            digest = hashlib.sha256(trace.read_bytes()).digest()
            if reference is None:
                reference = digest
            check(digest == reference, "Windows engine output changed")
            samples.append(f"{trial},{name}," + row)
    (output / "windows-engine.csv").write_text("".join(samples), encoding="ascii")
    profile = {"baseline_commit": BASE_COMMIT, "prior_commit": A2_CONTROL, "keys": len(keys)}
    masks = set()
    for name in formats:
        rows = [r for r in csv.DictReader(samples) if r["format"] == name]
        check(len(rows) == 6 and all(int(r["events"]) == expected["windows_events"] for r in rows),
              "incomplete Windows engine replay")
        for key in fields.split(","):
            profile[name + "_" + key] = statistics.median(float(r[key]) for r in rows)
        if name != "tsv":
            masks.update((int(r["prefixes"]), int(r["digest"])) for r in rows)
            profile[name + "_mask_ns"] = statistics.median(float(r["mask_ns"]) for r in rows)
    check(len(masks) == 1 and next(iter(masks))[0] == sum(min(len(k), 3) for _, k in keys),
          "changed prefix trace")
    profile["prefix_queries"] = next(iter(masks))[0]
    write(output / "windows-profile.json", profile)

    def old_host_matches(label):
        legacy = tmp / label / "upgrade-fixture"
        shutil.copytree(tmp / "tsv", legacy)
        registered = tmp / label / "registered"
        shutil.copytree(tmp / "index", registered)
        run(tmp / "tsv.exe", legacy, script, trace, registered)
        return hashlib.sha256(trace.read_bytes()).digest() == reference

    check(not old_host_matches("control-host"), "upgrade control did not exercise lazy loading")
    run(tmp / "events.exe", "--upgrade-view", tmp / "index")
    check((tmp / "index/dictionary.tsv").read_bytes() == table.read_bytes(), "wrong compatibility view")
    check(old_host_matches("with-view"), "old process lost candidates on upgrade")
    write(output / "windows-upgrade.json", {"pre_a2_control_reproduced": 1, "events": expected["windows_events"]})


def product_index(tmp, output):
    base = Path(os.environ.pop("LIUKAI_A2_BASE"))
    check(base.suffix == ".a2", "use the rebuilt A2 image")
    image = tmp / "dictionary.a2"
    compiler = [*PYTHON, DECODER / "compile_index.py", "product"]
    run(*compiler, base, image, "--overflow", base.with_name("overflow.a2"))
    table = control_table(tmp)
    clean_build = tmp / "bootstrap.a2"
    rejected = subprocess.run([*compiler, table, clean_build], capture_output=True)
    check(rejected.returncode and not clean_build.exists(), "product silently accepted the reference TSV")
    compile_index(table, clean_build)
    check(image.read_bytes() == clean_build.read_bytes(), "bootstrap differs from rebuilt A2")
    metrics = verify_image(tmp, output, table, image, replay_windows=True)
    check(hashlib.sha256(image.read_bytes()).hexdigest() == PRODUCT_SHA256, "unexpected product A2")
    if os.name == "nt":
        product_windows_profile(tmp, output, table, image, metrics)
    write(output / "a2-sha256.json", {"dictionary.a2": PRODUCT_SHA256,
                                      "overflow.a2": hashlib.sha256((tmp / "overflow.a2").read_bytes()).hexdigest()})
    return {**metrics, "product_identical": 1, "reference_rejected": 1}


def han_pairs(path, han):
    with path.open(encoding="utf-8") as f:
        return {(r["section"], r["text"], r["code"])
                for r in csv.DictReader(f, delimiter="\t", quoting=csv.QUOTE_NONE) if han.fullmatch(r["text"])}


def han_coverage(targets, derived, shipped):
    # Intersect on mode, character AND code before taking the union of characters.
    matches = derived & shipped
    result = {}
    for mode in [None, *sorted({s for s, _ in targets})]:
        def characters(rows):
            return {ch for s, ch, *_ in rows if mode is None or s == mode}

        attempted, generated = characters(targets), characters(derived)
        present, matched = characters(shipped), characters(matches)
        result[mode or "all"] = {
            "in_scope": len(attempted), "generated": len(generated), "shipped": len(present),
            "matched": len(matched), "exception_only": len(present - matched),
            "shipped_outside_scope": len(present - attempted),
        }
    return result


def compatibility(tmp, output, rebuild=False):
    freeze = runpy.run_path(str(HERE / "rules.py"))["freeze"]
    sources, *_ = freeze(tmp, output, HERE, DECODER, build, write, PYTHON, stages=not rebuild)
    compiler = [*PYTHON, DECODER / "compile_index.py"]
    patch = tmp / "audit"
    final_stage = next(reversed(sources))
    if rebuild:
        check("LIUKAI_REFERENCE_TSV" not in os.environ, "reference leaked into rebuild")
        source = Path(os.environ.pop("LIUKAI_A2_PATCH"))
        patch.mkdir()
        for name in ("unresolved.a2", "ranks.bin"):
            shutil.copyfile(source / name, patch / name)
    else:
        table = control_table(tmp)
        han = runpy.run_path(str(HERE / "han.py"))["HAN"]
        with (tmp / "b4/first/scope.tsv").open(encoding="utf-8") as f:
            targets = {(s, ch) for s, ch, *_ in csv.reader(f, delimiter="\t", quoting=csv.QUOTE_NONE)
                       if han.fullmatch(ch)}
        shipped = han_pairs(table, han)
        measurements = {}
        previous = None
        for name, path in sources.items():
            destination = patch if name == final_stage else tmp / (name + "-patch")
            report = json.loads(subprocess.check_output([*compiler, "split", path, table, destination, "--audit"]))
            if previous:
                check(all(row["exceptions"] <= previous[m]["exceptions"] for m, row in report.items()),
                      "lost a structural reading")
                label = "b3" if name == "derived" else name
                measurements[label + "_added"] = sum(row["formula"] - previous[m]["formula"]
                                                     for m, row in report.items())
            previous = report
            write(output / ("sources.json" if name == "structural" else name + "-sources.json"), report)
            derived = han_pairs(path, han)
            coverage = han_coverage(targets, derived, shipped)
            write(output / ("han-coverage.json" if name == "primary" else name + "-coverage.json"), coverage)
            prefix = "" if name == "primary" else name + "_"
            measurements[prefix + "unresolved_bytes"] = (destination / "unresolved.a2").stat().st_size
            measurements[prefix + "rank_bytes"] = (destination / "ranks.bin").stat().st_size
            for field in ("formula", "exceptions", "excluded"):
                measurements[prefix + field] = sum(section[field] for section in report.values())
            if name == "primary":
                primary = derived
                measurements.update({"han_" + k: v for k, v in coverage["all"].items()})
                measurements.update({"tw_han_" + k: v for k, v in coverage["TRADITIONAL"].items()})
            else:
                measurements[prefix + "han_matched"] = coverage["all"]["matched"]
                measurements[prefix + "tw_matched"] = coverage["TRADITIONAL"]["matched"]
            if name == "four_key":
                earlier = derived
        fidelity = runpy.run_path(str(HERE / "gap_audit.py"))["han_fidelity"]
        canonical = han_pairs(tmp / "canonical/first/dictionary.tsv", han)
        for prefix, single, all_codes in (("", primary, earlier), ("canonical_", canonical, derived)):
            report = fidelity(single, all_codes, shipped)
            write(output / (prefix + "han-fidelity.json"), report)
            for label, mode in (("mode", "by_mode"), ("tw", "TRADITIONAL")):
                measurements.update({prefix + label + "_han_" + k: v for k, v in report[mode].items()})
    # Link with no path to the reference or user data.
    image = tmp / "lookup.a2"
    run(*compiler, "link", sources[final_stage], patch, image, "--audit")
    check(hashlib.sha256(image.read_bytes()).hexdigest() == PRODUCT_SHA256, "wrong A2 version")
    if rebuild:
        metrics = {"reference_free": 1, "control_bytes": image.stat().st_size}
    else:
        direct = tmp / "direct.a2"
        compile_index(table, direct)
        check(image.read_bytes() == direct.read_bytes(), "different A2 bytes")
        metrics = verify_image(tmp, output, table, image, replay_windows=True)
        metrics.update(measurements)
    metrics["exceptions_bytes"] = (patch / "unresolved.a2").stat().st_size
    metrics["ranks_bytes"] = (patch / "ranks.bin").stat().st_size
    metrics["byte_identical"] = 1
    files = [patch / "unresolved.a2", patch / "ranks.bin", image]
    sums = {f.relative_to(tmp).as_posix(): hashlib.sha256(f.read_bytes()).hexdigest() for f in files}
    write(output / "a2-sha256.json", sums)
    if os.environ.get("LIUKAI_A2_EXPORT") == "1":
        # Never include real tables in the TestPilot report or in version control.
        dest = ROOT / "build/decoder" / ("rebuild" if rebuild else "compat")
        # Different recipes may reproduce the same index with different patches.
        dest /= sums["audit/ranks.bin"][:16]
        dest.mkdir(parents=True, exist_ok=True)
        for name, expected in sums.items():
            if rebuild and name != "lookup.a2":
                continue
            target = dest / name
            target.parent.mkdir(exist_ok=True)
            if not target.exists():
                with target.open("xb") as stream:
                    stream.write((tmp / name).read_bytes())
            check(hashlib.sha256(target.read_bytes()).hexdigest() == expected, "conflicting local export")
    return metrics


ANDROID_ABIS = {"armeabi-v7a": 40, "arm64-v8a": 183, "x86": 3, "x86_64": 62}


def check_abi(abi, library):
    data = library.read_bytes()
    kind = 2 if abi.endswith("64") or abi == "arm64-v8a" else 1
    check(data[:6] == b"\x7fELF" + bytes([kind, 1]) and
          int.from_bytes(data[18:20], "little") == ANDROID_ABIS[abi], "ABI mismatch")
    reader = ndk_tool("llvm-readelf")
    lines = subprocess.check_output([reader, "-W", "-l", "--dyn-syms", library], text=True).splitlines()
    exports = {row[-1] for line in lines if len(row := line.split()) == 8
               and row[4] in ("GLOBAL", "WEAK") and row[6] != "UND"}
    methods = "symbols metadata frequency matches open layered release lookup next reverse".split()
    check(exports == {"Java_com_hamanpaul_liukai_decoder_NativeIndex_" + name for name in methods},
          f"unexpected JNI exports for {abi}")
    if kind == 2:
        alignments = [int(line.split()[-1], 16) for line in lines if line.strip().startswith("LOAD ")]
        check(alignments and min(alignments) >= 16384, f"unaligned ELF segments for {abi}")
    return len(data)


def apk_footprint(path):
    # Count the bytes actually shipped. ZIP headers, signature, alignment and
    # central directory are outside the compressed entry sizes.
    sizes = dict(dictionary=0, native=0, dex=0, other=0)
    with zipfile.ZipFile(path) as apk:
        for info in apk.infolist():
            name = info.filename
            if name in ("assets/bundled.liutable", "assets/dictionary.a2", "assets/overflow.a2"):
                group = "dictionary"
            elif name.startswith("lib/") and name.endswith(".so"):
                group = "native"
            elif re.fullmatch(r"classes\d*\.dex", name):
                group = "dex"
            else:
                group = "other"
            sizes[group] += info.compress_size
        dex_method = apk.getinfo("classes.dex").compress_type
    total = path.stat().st_size
    sizes["overhead"] = total - sum(sizes.values())
    check(sizes["overhead"] >= 0, "invalid APK footprint")
    return {"bytes": sizes, "classes_dex_method": dex_method, "total": total}


def android_package(tmp, output, release=False):
    metrics = {}
    if release:
        apk = Path(os.environ["LIUKAI_RELEASE_APK"])
        run(*PYTHON, ROOT / "scripts/android-release.py", "verify", apk)
        old = Path(os.environ["LIUKAI_REFERENCE_APK"])
        check(hashlib.sha256(old.read_bytes()).hexdigest() ==
              "34f18c1cdf626bd3478ccb53b27bef52c7122ddb02d4ccd66166147b6f9812c4", "expected Android 0.1.5")
        with zipfile.ZipFile(old) as archive:
            legacy = archive.getinfo("assets/bundled.liutable")
            metrics.update(baseline_apk_bytes=old.stat().st_size, baseline_dictionary_bytes=legacy.file_size,
                           baseline_dictionary_packed=legacy.compress_size)
    else:
        gradle(":app:testDebugUnitTest", ":app:assembleDebug", ":app:assembleDebugAndroidTest")
        apk = ROOT / "app/build/outputs/apk/debug/app-debug.apk"
    sdk = Path(os.environ["ANDROID_HOME"])
    run(sdk / "build-tools/35.0.0" / ("zipalign" + EXE), "-c", "-P", "16", "4", apk)
    sizes = {}
    with zipfile.ZipFile(apk) as archive:
        check("assets/bundled.liutable" not in archive.namelist(), "duplicate bundled data")
        image = archive.read("assets/dictionary.a2")
        metrics["dictionary_packed"] = archive.getinfo("assets/dictionary.a2").compress_size
        check(hashlib.sha256(image).hexdigest() == PRODUCT_SHA256, "wrong APK dictionary")
        overflow = archive.read("assets/overflow.a2")
        extra_sha = runpy.run_path(str(DECODER / "compile_index.py"))["OVERFLOW_SHA256"]
        check(hashlib.sha256(overflow).hexdigest() == extra_sha, "wrong APK overflow index")
        report = archive.read("assets/dictionary-report.txt").decode()
        check(PRODUCT_SHA256[:16] in report and extra_sha[:16] in report, "wrong report")
        for abi in ANDROID_ABIS:
            native = archive.getinfo(f"lib/{abi}/libliukai_decoder.so")
            check(native.compress_type == zipfile.ZIP_STORED, f"compressed native library for {abi}")
            library = tmp / f"{abi}.so"
            library.write_bytes(archive.read(native))
            sizes[abi] = check_abi(abi, library)
    write(output / "payload.json", {"dictionary_sha256": PRODUCT_SHA256, "native_bytes": sizes,
                                   "apk_bytes": apk.stat().st_size, "apk_sha256": hashlib.sha256(apk.read_bytes()).hexdigest()})
    if release:
        before, after = apk_footprint(old), apk_footprint(apk)
        delta = {k: n - before["bytes"][k] for k, n in after["bytes"].items()}
        check(sum(delta.values()) == after["total"] - before["total"], "unbalanced APK size comparison")
        write(output / "apk-size.json", {"baseline": before, "candidate": after, "delta_bytes": delta})
    return {**metrics, "apk_bytes": apk.stat().st_size, "image_verified": 1,
            "abis": len(sizes), "dictionary_bytes": len(image)}


def ndk_tool(name):
    prebuilt = Path(os.environ["ANDROID_HOME"]) / "ndk/27.0.12077973/toolchains/llvm/prebuilt"
    tool, = prebuilt.glob("*/bin/" + name + EXE)
    return tool


def ndk(tmp, target=None, output=None):
    sdk = Path(os.environ["ANDROID_HOME"])
    toolchain = sdk / "ndk/27.0.12077973/build/cmake/android.toolchain.cmake"
    tools = sdk / "cmake/3.22.1/bin"
    cmake = tools / ("cmake" + EXE)
    metrics = {}
    abis = [target] if target else ANDROID_ABIS
    for abi in abis:
        dest = tmp / abi
        run(cmake, "-S", DECODER / "jni", "-B", dest, "-G", "Ninja",
            "-DCMAKE_MAKE_PROGRAM=" + (tools / ("ninja" + EXE)).as_posix(),
            "-DCMAKE_TOOLCHAIN_FILE=" + toolchain.as_posix(), "-DANDROID_ABI=" + abi,
            "-DANDROID_PLATFORM=android-30", "-DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON",
            "-DCMAKE_BUILD_TYPE=Release")
        run(cmake, "--build", dest, "--parallel", "2")
        library = dest / "libliukai_decoder.so"
        if output:
            obj = dest / "CMakeFiles/liukai_decoder.dir/decoder.cpp.o"
            symbols = subprocess.check_output([ndk_tool("llvm-nm"), "-uC", obj], text=True)
            (output / (abi + "-imports.txt")).write_text(symbols, encoding="utf-8")
        stripped = dest / "stripped.so"
        run(ndk_tool("llvm-strip"), "--strip-unneeded", "-o", stripped, library)
        metrics[abi + "_bytes"] = check_abi(abi, library)
        metrics[abi + "_stripped_bytes"] = check_abi(abi, stripped)
    return {"abis": len(abis), **metrics,
            "stripped_bytes": sum(metrics[abi + "_stripped_bytes"] for abi in abis)}


def emulator():
    sdk = Path(os.environ["ANDROID_HOME"])
    serial = os.environ["LIUKAI_EMULATOR"]
    check(re.fullmatch(r"emulator-\d+", serial), "emulator only")
    adb = [os.environ.get("ADB_EXE", sdk / "platform-tools" / ("adb" + EXE)), "-s", serial]

    def prop(name):
        return subprocess.check_output([*adb, "shell", "getprop", name], timeout=15).decode().strip()

    check(prop("ro.kernel.qemu") == "1" and prop("sys.boot_completed") == "1", "emulator not ready")
    abi = prop("ro.product.cpu.abi")
    check(abi in ANDROID_ABIS, "unsupported ABI")
    return adb, abi, int(prop("ro.build.version.sdk"))


def android_storage(output):
    adb, _, _ = emulator()
    package = "com.hamanpaul.liukai"
    runner = f"{package}.test/{package}.ime.TouchDiagnosticsFrameworkTest"
    log = subprocess.check_output([*adb, "shell", "am", "instrument", "-w", "-r", "-e", "mode",
                                   "decoder-a2", runner], text=True, timeout=120)
    if "INSTRUMENTATION_CODE: -1" not in log or "A2 migration, custom phrases, import and reset verified." not in log:
        raise RuntimeError("Android A2 storage failed: " + log[-1100:])
    coverage = subprocess.check_output([*adb, "exec-out", "run-as", package, "cat", "files/coverage.ec"])
    check(coverage.startswith(b"\x01\xc0\xc0"), "missing JaCoCo data")
    (output / "decoder-a2.ec").write_bytes(coverage)
    return {"migration": 1, "coverage_exported": 1}


def probe_dex(tmp, *classes):
    sdk, java = Path(os.environ["ANDROID_HOME"]), Path(os.environ["JAVA_HOME"])
    run(java / "bin" / ("java" + EXE), "-cp", sdk / "build-tools/35.0.0/lib/d8.jar",
        "com.android.tools.r8.D8", "--min-api", "30", "--lib", sdk / "platforms/android-35/android.jar",
        "--output", tmp, *classes, event_jar())


def android_profile(tmp, output):
    adb, abi, api = emulator()
    probe_dex(tmp)
    # android_package verified these APKs and extracted this ABI's signed library.
    library = tmp / "libliukai_decoder.so"
    (tmp / (abi + ".so")).rename(library)
    shutil.copyfile(os.environ["LIUKAI_REFERENCE_APK"], tmp / "baseline.apk")
    shutil.copyfile(os.environ["LIUKAI_RELEASE_APK"], tmp / "candidate.apk")
    payload = ("classes.dex", library.name, "baseline.apk", "candidate.apk")
    remote = "/data/local/tmp/" + tmp.name
    fields = "mode load_ns first_ns rss_delta_kib cache_bytes keys events p50_ns p95_ns p99_ns sha256".split()
    samples = []
    rounds = 3
    run(*adb, "shell", "mkdir", "-m", "700", remote)
    try:
        run(*adb, "push", *(tmp / name for name in payload), remote + "/")
        run(*adb, "shell", "chmod", "444", remote + "/classes.dex")
        for trial in range(rounds):
            run(*adb, "shell", "rm", "-f", remote + "/table.image", remote + "/table.liutb")
            order = ("cached", "a2") if trial % 2 == 0 else ("a2", "cached")
            for mode in ("initial", *order):
                run(*adb, "shell", "dalvikvm", "-Xmx256m", "-Djava.library.path=" + remote,
                    "-cp", remote + "/classes.dex", "AndroidProfile", remote, mode)
                raw = subprocess.check_output([*adb, "exec-out", "cat", remote + "/sample.csv"])
                row = dict(zip(fields, raw.decode("ascii").strip().split(","), strict=True))
                check(row["mode"] == mode and re.fullmatch("[a-f0-9]{64}", row["sha256"]), "invalid ART sample")
                samples.append({"trial": trial, **{k: v if k in ("mode", "sha256") else int(v) for k, v in row.items()}})
                write(output / "android-samples.json", samples)
    finally:
        names = (*payload, "table.image", "table.image.tmp", "table.liutb", "sample.csv")
        run(*adb, "shell", "rm", "-f", *(remote + "/" + f for f in names))
        run(*adb, "shell", "rmdir", remote)
    check(len({(s["keys"], s["events"], s["sha256"]) for s in samples}) == 1, "ART replay differs")
    result = {"rounds": rounds, "abi": abi, "android_api": api, "outputs_equal": 1,
              "keys": samples[0]["keys"], "events": samples[0]["events"]}
    for mode in ("initial", "cached", "a2"):
        for field in ("load_ns", "first_ns", "rss_delta_kib", "cache_bytes", "p50_ns", "p95_ns", "p99_ns"):
            result[mode + "_" + field] = statistics.median(s[field] for s in samples if s["mode"] == mode)
    return result


def android(tmp, output):
    adb, abi, api = emulator()
    image, times = java_probe(tmp), output / "jni-batches-ns.json"
    probe_dex(tmp, tmp / "DecoderSmoke.class")
    ndk(tmp, abi)
    # Only stage synthetic input on the explicitly selected emulator. No APK or IME changes.
    remote = "/data/local/tmp/" + tmp.name
    run(*adb, "shell", "mkdir", remote)
    try:
        run(*adb, "push", SYNTHETIC, image, tmp / abi / "libliukai_decoder.so", tmp / "classes.dex", remote + "/")
        run(*adb, "shell", "chmod", "444", remote + "/classes.dex")
        run(*adb, "shell", "dalvikvm", "-Djava.library.path=" + remote, "-cp", remote + "/classes.dex",
            "DecoderSmoke", remote + "/synthetic.bin", remote + "/samples.json")
        run(*adb, "pull", remote + "/samples.json", times)
        run(*adb, "shell", "dalvikvm", "-Djava.library.path=" + remote, "-cp", remote + "/classes.dex",
            "DecoderEventsKt", remote + "/entries.tsv", remote + "/synthetic.bin", remote + "/events.json")
        run(*adb, "pull", remote + "/events.json", tmp / "events.json")
    finally:
        run(*adb, "shell", "rm", "-f", *(remote + "/" + f for f in
            ("classes.dex", "libliukai_decoder.so", "synthetic.bin", "samples.json", "entries.tsv", "events.json")))
        run(*adb, "shell", "rmdir", remote)
    return {**jni_metrics(times), **json.loads((tmp / "events.json").read_bytes()),
            "android_api": api, "abi": abi}


def main(action, output):
    rules = ("rules", "rules-audit", "rules-compare")
    folder = output if action in ENGINE_INPUTS else ROOT / "build"
    folder.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=folder, prefix="decoder-") as scratch:
        tmp = Path(scratch)
        if action in ENGINE_INPUTS:
            # Never let gen or order inherit the reference through the process environment.
            reference = os.environ.pop(REFERENCE, None)
            kwargs = {"reference": Path(reference)} if action in ENGINE_COMPARE else {}
            workload = HERE / (action.replace("-", "_") + ".py")
            metrics = runpy.run_path(str(workload))["run"](tmp, output, **kwargs)
        elif action in ("android-layers", "windows-layers"):
            root = Path(os.environ["LIUKAI_LAYER_INPUTS"])
            profile = runpy.run_path(str(HERE / "layer_profile.py"))
            if action == "android-layers":
                metrics = profile["profile"](root, output / "android-profile.json", emulator()[0])
            else:
                old = baseline(tmp, "windows/native/*.hpp", "shared/decoder/index.hpp",
                               commit="a95dbe1b5b7406577d85de8c86877e86cb8f4688")
                metrics = profile["windows"](root, output / "windows-profile.json", tmp, old)
        elif action == "contract":
            metrics = contract(tmp)
        elif action == "a2-contract":
            run(*PYTHON, HERE / "compat_contract.py", tmp, DECODER / "compile_index.py")
            metrics = {"verified": 1}
        elif action == "a2-product":
            metrics = product_index(tmp, output)
        elif action in ("han-scope", "han-extensions"):
            inputs = Path(os.environ.pop("LIUKAI_BENCH_DATA")) / "inputs"
            measure = runpy.run_path(str(HERE / "han.py"))["measure"]
            metrics = measure(tmp, output, HERE, DECODER, inputs, PYTHON, build,
                              extensions=action == "han-extensions")
            if action == "han-extensions":
                table, image = tmp / "first/extension.tsv", tmp / "extension.a2"
                compile_index(table, image)
                metrics.update(verify_native(tmp, output, table, image))
                metrics["extension_bytes"] = image.stat().st_size
                check(metrics["extension_added"] == metrics["control_pairs"] == metrics["control_reverse"],
                      "missing supplementary ideograph")
        elif action in ("android-package", "android-release", "android-upgrade", "android-profile"):
            metrics = android_package(tmp, output, release=action != "android-package")
            if action == "android-profile":
                metrics.update(android_profile(tmp, output))
            if action == "android-upgrade":
                upgrade = runpy.run_path(str(HERE / "android_upgrade.py"))["upgrade"]
                metrics.update(upgrade(emulator()[0], ROOT, output))
        elif action == "android-storage":
            metrics = android_storage(output)
        elif action == "gradle":
            gradle(":core:check", ":cli:check", ":app:testDebugUnitTest", "assembleDebug")
            metrics = {"verified": 1}
        elif action in ("reproduce", "compare", "benchmark", "windows", "control", "ranking",
                        "bundle", "layouts", "demand", "b4", "b4-compare", "a2-compat", "a2-rebuild", "shortcuts",
                        *rules):
            metrics = reproduce(tmp, output)
            if action in ("b4", "b4-compare", "a2-compat", "a2-rebuild", "shortcuts", *rules):
                metrics.update(component_rules(tmp, output))
                if action in (*rules, "a2-compat", "a2-rebuild"):
                    stage_strokes(tmp)
                if action in rules:
                    measure = runpy.run_path(str(HERE / "rules.py"))["audit" if action == "rules-audit" else "measure"]
                    reader = None if action == "rules" else control_table
                    metrics.update(measure(tmp, output, HERE, DECODER, build, reader, write, PYTHON))
                    if action == "rules-compare":
                        metrics.update(benchmark(tmp, output, ("b4", "b5")))
                        for folder, start, profile in (("single", "basic", "sectioned"), ("reserve", "basic", "supplement"),
                                                       ("conversion", "b5", "b6"), ("vacant", "b5", "vacant"),
                                                       ("subtree", "literal", "folded"),
                                                       ("nested", "folded", "recursive"),
                                                       ("regional", "basic", "inside"),
                                                       ("filled", "vacant", "filled"),
                                                       ("transfer", "filled", "transferred"),
                                                       ("paths", "filled", "paths"),
                                                       ("converted", "paths", "converted"),
                                                       ("spelling", "converted", "spelling"),
                                                       ("contextual", "spelling", "contextual"),
                                                       ("localized", "contextual", "localized"),
                                                       ("components", "localized", "components"),
                                                       ("propagation", "components", "propagation"),
                                                       ("evidence", "propagation", "evidence"),
                                                       ("glyphs", "propagation", "glyphs"),
                                                       ("largest", "glyphs", "largest"),
                                                       ("radical_paths", "largest", "radical_paths"),
                                                       ("visible", "raw_four", "visible"),
                                                       ("kept_four", "raw_four", "kept_four"),
                                                       ("menus", "propagation", "menus"),
                                                       ("substitution", "sectioned", "substitution"),
                                                       ("primary", "initial", "angled"),
                                                       ("canonical", "initial", "canonical"),
                                                       ("unified", "canonical", "unified"),
                                                       ("proven", "canonical", "proven"),
                                                       ("qualified", "canonical", "qualified")):
                            (output / folder).mkdir()
                            timings = benchmark(tmp, output / folder, (start, profile))
                            metrics.update({folder + "_" + key: value for key, value in timings.items()})
                        check(metrics["reserve_next_queries"] == metrics["basic_prefixes"] - metrics["changed_prefixes"],
                              "prefix comparison disagrees with A2")
                        check(metrics["reserve_exact_queries"] == metrics["reserve_basic_keys"], "lost an exact lookup")
                        check(metrics["reserve_reverse_queries"] == metrics["reserve_basic_reverse"], "lost a reverse lookup")
                elif action in ("a2-compat", "a2-rebuild"):
                    metrics.update(compatibility(tmp, output, rebuild=action == "a2-rebuild"))
                elif action == "shortcuts":
                    measure = runpy.run_path(str(HERE / "shortcuts.py"))["measure"]
                    han = runpy.run_path(str(HERE / "han.py"))["HAN"]
                    metrics.update(measure(tmp, output, HERE, DECODER, build, control_table, write, PYTHON, han))
                elif action == "b4":
                    metrics.update(benchmark(tmp, output, ("b3", "b4")))
                else:
                    metrics.update(compare(tmp, output, "b4"))
            if action == "compare":
                metrics.update(compare(tmp, output))
            if action == "ranking":
                metrics.update(benchmark(tmp, output, ("plain", "layered")))
                metrics.update(compare(tmp, output, "ranking"))
            if action == "benchmark":
                metrics.update(benchmark(tmp, output))
            if action == "demand":
                metrics.update(benchmark(tmp, output, ("b2", "extension")))
            if action == "windows":
                metrics.update(windows(tmp, output))
            if action == "control":
                metrics.update(offline_control(tmp, output))
            if action == "bundle":
                metrics.update(bundle(tmp))
            if action == "layouts":
                metrics.update(layouts(tmp, output))
        elif action == "jni":
            metrics = jni(tmp, output)
        elif action == "events":
            metrics = events(tmp)
        elif action == "windows-events":
            metrics = windows_events(tmp)
        elif action == "windows-package":
            metrics = windows_package(tmp, output)
        elif action == "windows-portable":
            metrics = windows_portable(tmp, output)
        elif action == "windows-portable-input":
            metrics = windows_portable_input(tmp, output)
        elif action in ("windows-sandbox", "windows-upgrade"):
            metrics = windows_sandbox(tmp, output, upgrade=action == "windows-upgrade")
        elif action == "windows-delta":
            metrics = windows_gradle_delta(tmp, output)
        elif action == "ndk":
            metrics = ndk(tmp, output=output)
        elif action == "android":
            metrics = android(tmp, output)
        else:
            raise ValueError("unsupported workload")
        write(output / "metrics.json", metrics)


if __name__ == "__main__":
    main(sys.argv[1], Path(sys.argv[2]))
