"""Generate both approved product indexes from pinned public inputs."""
import argparse
from hashlib import sha256
from http.client import HTTPException
from io import BytesIO
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
from urllib.request import urlopen
from zipfile import BadZipFile, ZipFile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from rule_report import build_report  # noqa: E402


ENGINE = Path(__file__).resolve().parent
PUBLIC_INPUTS = ENGINE / "public-inputs.json"
RULE_REPORT = ENGINE.parent / "rule-report.tsv"
UNIHAN_FILES = ("Unihan_OtherMappings.txt", "Unihan_Readings.txt", "Unihan_Variants.txt")
GEN_DATA = {"scope.tsv", "shortcuts.tsv", "exclude.tsv", "literal.tsv"}


def clean_environment():
    return {name: value for name, value in os.environ.items() if not name.upper().startswith("LIUKAI_")}


def build(source, build_dir, env):
    name = source.stem + (".exe" if os.name == "nt" else "")
    binary = build_dir / name
    subprocess.run([env.get("CXX", "g++"), "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror",
                    "-pedantic-errors", source, "-o", binary], cwd=build_dir, env=env, check=True)
    return [binary]


def stage_data(origin, destination):
    names = set()
    if not (origin / "scope.tsv").is_file():
        raise ValueError("缺少收字範圍")
    for path in origin.iterdir():
        if path.name in GEN_DATA or (path.suffix == ".tsv" and path.name.startswith(("roots", "components"))):
            if not path.is_file() or path.is_symlink():
                raise ValueError(f"生成資料不是一般檔案：{path.name}")
            shutil.copyfile(path, destination / path.name)
            names.add(path.name)
    return names


def stage_rules(origin, data):
    staged = stage_data(origin, data)
    for name in ("mappings.tsv", "order.tsv", "readings.tsv", "variant-links.tsv", "recoveries.tsv"):
        source = origin / name
        if name in {"readings.tsv", "variant-links.tsv", "recoveries.tsv"} and not source.is_symlink() and not source.exists():
            continue
        if not source.is_file() or source.is_symlink():
            raise ValueError(f"缺少一般資料檔 {name}")
        shutil.copyfile(source, data / name)
        staged.add(name)
    for name in ("scope.tsv", "order.tsv"):
        path = data / name
        path.write_bytes(path.read_bytes().replace(b"\r\n", b"\n"))
    return staged


def stage_input(inputs, name, payload):
    if name == "Unihan.zip":
        members = (*UNIHAN_FILES, "Unihan_IRGSources.txt")
        with ZipFile(BytesIO(payload)) as archive:
            for member in members:
                (inputs / member).write_bytes(archive.read(member))
        return set(members)
    path = inputs / name
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(payload)
    return {name}


def download(url):
    with urlopen(url, timeout=60) as response:
        return response.read()


def cached_input(cache, name, pin):
    path = cache / name
    try:
        payload = path.read_bytes()
    except FileNotFoundError:
        try:
            payload = download(pin["url"])
        except (OSError, HTTPException) as error:
            raise ValueError(f"download {name} failed: {error}") from error
        if sha256(payload).hexdigest() != pin["sha256"]:
            raise ValueError(f"download {name}: SHA-256 mismatch (expected {pin['sha256']})")
        path.parent.mkdir(parents=True, exist_ok=True)
        with TemporaryDirectory(prefix="download-", dir=path.parent) as temporary:
            partial = Path(temporary) / path.name
            partial.write_bytes(payload)
            partial.replace(path)
        return payload
    if sha256(payload).hexdigest() != pin["sha256"]:
        raise ValueError(f"cache {name}: SHA-256 mismatch (expected {pin['sha256']})")
    return payload


def check_report(out, update_report):
    """比對規則差異報告；過期時除非要求更新，否則失敗。"""
    report = build_report((out / "rows.tsv").read_bytes(), (out / "sources.tsv").read_bytes(),
                          (ENGINE / "data/exclude.tsv").read_bytes())
    current = RULE_REPORT.read_bytes() if RULE_REPORT.is_file() else None
    # 只有換行不同（例如 Windows 以 CRLF 取出）不算過期。
    if current is not None and current.replace(b"\r\n", b"\n") == report:
        return
    if not update_report:
        raise ValueError("規則差異報告已過期或不存在，未寫出 a2；"
                         "請加上 --update-report 重新產表，並提交更新後的 shared/decoder/rule-report.tsv")
    RULE_REPORT.write_bytes(report)


def build_product(cache, output, update_report=False):
    output = output.absolute()
    overflow = output.with_name("overflow.a2")
    if output == overflow:
        raise ValueError("base output must differ from overflow.a2")
    cache.mkdir(parents=True, exist_ok=True)
    output.parent.mkdir(parents=True, exist_ok=True)
    env = clean_environment()
    with TemporaryDirectory(prefix="product-index-", dir=output.parent) as temporary:
        work = Path(temporary)
        for folder in ("data", "inputs", "out"):
            (work / folder).mkdir()
        pins = json.loads(PUBLIC_INPUTS.read_text(encoding="utf-8"))
        for name, pin in pins.items():
            stage_input(work / "inputs", name, cached_input(cache, name, pin))
        stage_rules(ENGINE / "data", work / "data")
        gen = build(ENGINE / "gen.cpp", work, env)
        order = build(ENGINE / "order.cpp", work, env)
        subprocess.run([*gen, "--target", "product", "--data", "data", "--inputs", "inputs", "--out", "out"],
                       cwd=work, env=env, check=True)
        subprocess.run([*order, "--rows", "out/rows.tsv", "--rules", "data/order.tsv",
                        "--inputs", "inputs", "--out", "out/ordered.tsv",
                        "--overflow-rows", "out/overflow-rows.tsv", "--overflow-out", "out/overflow.tsv"],
                       cwd=work, env=env, check=True)
        compiler = [sys.executable, "-I", "-S", "-B", "-X", "utf8", ENGINE.parent / "compile_index.py"]
        subprocess.run([*compiler, "out/ordered.tsv", "out/generated.a2"], cwd=work, env=env, check=True)
        subprocess.run([*compiler, "overflow", "out/overflow.tsv", "out/generated-overflow.a2"],
                       cwd=work, env=env, check=True)
        # Verify both digests before replacing either published image.
        subprocess.run([*compiler, "product", "out/generated.a2", "out/approved.a2",
                        "--overflow", "out/generated-overflow.a2"], cwd=work, env=env, check=True)
        check_report(work / "out", update_report)
        (work / "out/overflow.a2").replace(overflow)
        (work / "out/approved.a2").replace(output)
    return sha256(output.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache", type=Path, required=True, help="directory for verified public inputs")
    parser.add_argument("--output", type=Path, required=True, help="base A2 path; also writes overflow.a2 beside it")
    parser.add_argument("--update-report", action="store_true", help="報告過期時改寫 repo 內的 rule-report.tsv")
    args = parser.parse_args()
    try:
        digest = build_product(args.cache, args.output, args.update_report)
    except (ValueError, OSError, BadZipFile, subprocess.CalledProcessError) as error:
        parser.exit(1, f"{parser.prog}: {error}\n")
    print(f"{digest}  {args.output}")
    overflow = args.output.with_name("overflow.a2")
    print(f"{sha256(overflow.read_bytes()).hexdigest()}  {overflow}")


if __name__ == "__main__":
    main()
