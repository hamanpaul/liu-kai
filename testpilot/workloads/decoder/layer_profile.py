"""Compare two release APKs with identical LayerProfile.kt probes compiled against each revision.

Each apk-{before,after} checkout needs :app:assembleRelease and :core:decoderProbeJar.
Run D8 on core/build/libs/decoder-probe.jar into build/layer-profile (min API 30).
"""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import re
import runpy
import shutil
from statistics import median
import subprocess
import uuid
from zipfile import ZipFile


ROOT = Path(__file__).resolve().parents[3]
LIB = "libliukai_decoder.so"
FILES = ("classes.dex", LIB, "product.apk", "roots.txt")
FIELDS = "load_ns initial_private_kib private_kib codes events p50_ns p95_ns".split()


def windows(root, output, tmp, old, rounds=12):
    compiler = runpy.run_path(str(ROOT / "shared/decoder/compile_index.py"))
    flags = subprocess.check_output(["pwsh", "-NoProfile", "-File",
        ROOT / "windows/native/windows-release-flags.ps1"], text=True).splitlines()
    data = {}
    for label, source, package in (("before", old, "baseline"), ("after", ROOT, "final")):
        runtime, = (root / package / "source/bundle/package/versions").glob("*/x64")
        data[label] = runtime
        base = (runtime / "dictionary.a2").read_bytes()
        if sha256(base).hexdigest() != compiler["BASE_SHA256"]:
            raise ValueError("unexpected Windows base index")
        extra = runtime / "overflow.a2"
        if extra.exists() != (label == "after") or (
                extra.exists() and sha256(extra.read_bytes()).hexdigest() != compiler["OVERFLOW_SHA256"]):
            raise ValueError("unexpected Windows overflow index")
        subprocess.run([os.environ.get("CXX", "g++"), *flags, "-O2", "-DLIUKAI_PROFILE_LAYERS",
            "-I", source / "windows/native", Path(__file__).with_name("windows_engine.cpp"),
            "-lpsapi", "-o", tmp / (label + ".exe")], check=True)
    script = tmp / "roots.txt"
    script.write_text(replay(base, compiler, " "), encoding="ascii", newline="\n")
    samples = []
    for trial in range(-1, rounds):
        for label in (reversed(data) if trial % 2 else data):
            raw = subprocess.check_output([tmp / (label + ".exe"), data[label], script, tmp / (label + ".tsv")],
                                          text=True).strip().split(",")
            if len(raw) != 17 or int(raw[4]) != 252132 or int(raw[13]) != 195512:
                raise ValueError("invalid Windows replay")
            if trial >= 0:
                samples.append(dict(version=label, trial=trial, load_us=float(raw[0]),
                    initial_private_bytes=int(raw[11]), private_bytes=int(raw[12]), events=int(raw[13]),
                    p50_ns=float(raw[14]), p95_ns=float(raw[15])))
    fields = ("load_us", "initial_private_bytes", "private_bytes", "events", "p50_ns", "p95_ns")
    # Commit, composition, page, selection, hint and all existing candidates
    # must survive a full replay. Only trailing candidates may be added.
    extended = event = 0
    with (tmp / "before.tsv").open("rb") as before, (tmp / "after.tsv").open("rb") as after:
        for event, (a, b) in enumerate(zip(before, after, strict=True), 1):
            if a != b:
                if not b.startswith(a.rstrip(b"\r\n") + b"\t"):
                    raise ValueError(f"Windows trace changed at event {event}")
                extended += 1
    if event != 252132 or not extended:
        raise ValueError("incomplete Windows layer comparison")
    return summarize(output, samples, fields, {"rounds": rounds, "trace_events": event, "extended": extended})


def prepare(root):
    compiler = runpy.run_path(str(ROOT / "shared/decoder/compile_index.py"))
    prepared = {}
    for label in ("before", "after"):
        tree = root / ("apk-" + label)
        folder = tree / "build/layer-profile"
        apk = tree / "app/build/outputs/apk/release/app-release-unsigned.apk"
        if not (folder / "classes.dex").is_file():
            raise ValueError(f"missing D8 probe for {label}")
        with ZipFile(apk) as archive:
            base = archive.read("assets/dictionary.a2")
            if sha256(base).hexdigest() != compiler["BASE_SHA256"]:
                raise ValueError("unexpected base image")
            if ("assets/overflow.a2" in archive.namelist()) != (label == "after"):
                raise ValueError("unexpected layer count")
            if label == "after" and sha256(archive.read("assets/overflow.a2")).hexdigest() != compiler["OVERFLOW_SHA256"]:
                raise ValueError("unexpected second layer")
            (folder / LIB).write_bytes(archive.read("lib/x86_64/" + LIB))
        shutil.copyfile(apk, folder / "product.apk")
        prepared[label] = folder

    for folder in prepared.values():
        (folder / "roots.txt").write_text(replay(base, compiler, ""), encoding="ascii", newline="\n")
    return prepared


def replay(base, compiler, separator):
    alphabet = compiler["ALPHABET"]
    keys = []
    for mode, rows in enumerate(compiler["source_rows"](base).values()):
        for packed, length in dict.fromkeys((r[0], r[4]) for r in rows):
            code = "".join(alphabet[(packed >> (15 - i * 5) & 31) - 1] for i in range(length))
            keys.append(str(mode) + separator + code + "\n")
    payload = "".join(keys)
    if len(keys) != 56620 or len(payload) - (2 + len(separator)) * len(keys) != 195512:
        raise ValueError("unexpected replay size")
    return payload


def profile(root, output, adb, rounds=3):
    if rounds < 1 or adb[-2] != "-s" or not re.fullmatch(r"emulator-\d+", adb[-1]):
        raise ValueError("select an emulator and at least one round")

    def command(*args):
        return subprocess.check_output([*adb, *args], timeout=180, text=True, encoding="utf-8")

    def prop(name):
        return command("shell", "getprop", name).strip()

    if (prop("ro.kernel.qemu"), prop("sys.boot_completed"), prop("ro.product.cpu.abi")) != ("1", "1", "x86_64"):
        raise ValueError("a ready x86_64 emulator is required")
    prepared = prepare(root)
    samples = []
    remote = {}
    try:
        for label, folder in prepared.items():
            path = "/data/local/tmp/layer-" + uuid.uuid4().hex
            command("shell", "mkdir", "-m", "700", path)
            remote[label] = path
            command("push", *(folder / name for name in FILES), path + "/")
            command("shell", "chmod", "444", path + "/classes.dex")
        for trial in range(rounds):
            for label in (reversed(remote) if trial % 2 else remote):
                path = remote[label]
                raw = command("shell", "dalvikvm", "-Xmx256m", "-Djava.library.path=" + path,
                              "-cp", path + "/classes.dex", "LayerProfile", path)
                rows = [line.split()[1] for line in raw.splitlines() if line.startswith("LayerProfile ")]
                if len(rows) != 1:
                    raise ValueError("missing ART sample: " + raw[-500:])
                row = dict(zip(FIELDS, map(int, rows[0].split(",")), strict=True))
                if row["codes"] != 56620 or row["events"] != 195512 or min(row.values()) <= 0:
                    raise ValueError("invalid ART sample")
                samples.append({"version": label, "trial": trial, **row})
    finally:
        for path in remote.values():
            command("shell", "rm", "-f", *(path + "/" + name for name in FILES))
            command("shell", "rmdir", path)
    metrics = {"rounds": rounds, "android_api": int(prop("ro.build.version.sdk")), "abi": "x86_64"}
    return summarize(output, samples, FIELDS, metrics)


def summarize(output, samples, fields, metrics):
    for label in ("before", "after"):
        for field in fields:
            values = [s[field] for s in samples if s["version"] == label]
            metrics[label + "_" + field] = values[0] if field in ("events", "codes") else median(values)
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(json.dumps({"medians": metrics, "samples": samples}, indent=2) + "\n", encoding="utf-8")
    return metrics


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path, help="directory containing apk-before and apk-after")
    parser.add_argument("--output", type=Path)
    parser.add_argument("--prepare-only", action="store_true")
    args = parser.parse_args()
    if args.prepare_only:
        prepare(args.root)
    else:
        if not args.output:
            parser.error("--output is required for device measurements")
        binary = "adb.exe" if os.name == "nt" else "adb"
        exe = os.environ.get("ADB_EXE") or str(Path(os.environ["ANDROID_HOME"]) / "platform-tools" / binary)
        print(json.dumps(profile(args.root, args.output, [exe, "-s", os.environ["LIUKAI_EMULATOR"]])))
