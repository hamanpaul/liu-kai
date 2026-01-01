#!/usr/bin/env python3
"""Build or verify the Android distribution APK on the controlled Linux/WSL host."""
import argparse
from hashlib import sha256
import os
from pathlib import Path
import re
import shutil
import subprocess
import zipfile


ROOT = Path(__file__).resolve().parents[1]
VERSION = (ROOT / "app/VERSION").read_text().strip()
VERSION_CODE = int((ROOT / "app/VERSION_CODE").read_text().strip())
# #46: Both platforms must ship the unchanged compatibility index.
OVERFLOW_SHA256 = "9eec8c7aa0c8893fb3328768456f61d1e3d28950074ac5703a2a54ca2917f7f8"
TABLE_SHA256 = "3f1de18e3e25524d14e71602272f21d95a039af905664f571647283415b07e6a"
SIGNER_SHA256 = "a61ee662f83fd693890e1272e4d150d9797915d00f2655a2b4a32ff5c5eee222"


def require(condition, message):
    if not condition:
        raise SystemExit(message)


def output(*command):
    return subprocess.check_output(command, text=True)


def build_tools():
    sdk = os.environ.get("ANDROID_HOME") or os.environ.get("ANDROID_SDK_ROOT")
    require(sdk, "Set ANDROID_HOME or ANDROID_SDK_ROOT to the Android SDK directory")
    root = Path(sdk) / "build-tools"
    usable = [directory for directory in root.glob("*") if re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", directory.name)
              and all((directory / tool).is_file() and os.access(directory / tool, os.X_OK)
                      for tool in ("apksigner", "aapt"))]
    require(usable, f"No stable Android build-tools with apksigner and aapt under {root}")
    return max(usable, key=lambda path: (path.name == "35.0.0", [*map(int, path.name.split("."))]))


def check_signer(certs):
    lines = [line.strip() for line in certs.splitlines() if line.lstrip().lower().startswith("signer")]
    require(all(line.startswith("Signer #1 ") for line in lines), "Unexpected APK signer in apksigner output")
    digests = [line.removeprefix("Signer #1 certificate SHA-256 digest: ").lower()
               for line in lines if line.startswith("Signer #1 certificate SHA-256")]
    require(digests in ([SIGNER_SHA256], [bytes.fromhex(SIGNER_SHA256).hex(":")]),
            "APK signer differs from the installed application")


def check_rule_report(archive, source=ROOT / "shared/decoder/rule-report.tsv"):
    name = "assets/rule-report.tsv"
    require(archive.namelist().count(name) == 1, "Expected exactly one rule report in the distribution APK")
    require(archive.read(name) == source.read_bytes(), "Packaged rule report differs from shared/decoder/rule-report.tsv")


def verify(apk):
    with zipfile.ZipFile(apk) as archive:
        table = "assets/dictionary.a2"
        require("assets/bundled.liutable" not in archive.namelist(), "Unexpected legacy dictionary")
        for abi in ("arm64-v8a", "armeabi-v7a", "x86_64", "x86"):
            require(archive.namelist().count(f"lib/{abi}/libliukai_decoder.so") == 1, f"Missing decoder for {abi}")
        require(archive.namelist().count(table) == 1, "Expected exactly one bundled dictionary in the distribution APK")
        require(sha256(archive.read(table)).hexdigest() == TABLE_SHA256,
                "Packaged dictionary differs from the approved release dictionary")
        require(archive.namelist().count("assets/THIRD_PARTY_NOTICES.md") == 1, "Missing license notices")
        check_rule_report(archive)
        extra = "assets/overflow.a2"
        require(archive.namelist().count(extra) == 1 and sha256(archive.read(extra)).hexdigest() == OVERFLOW_SHA256,
                "Missing or unapproved overflow index")
    tools = build_tools()
    check_signer(output(tools / "apksigner", "verify", "--print-certs", apk))
    manifest = output(tools / "aapt", "dump", "xmltree", apk, "AndroidManifest.xml")
    require(not re.search(r"A: android:debuggable\([^)]*\)=\(type 0x12\)0x(?:f+|1)\b", manifest),
            "Refusing a debuggable APK for distribution")
    require('A: package="com.hamanpaul.liukai"' in manifest
            and re.search(rf'A: android:versionName\([^)]*\)="{re.escape(VERSION)}"', manifest)
            and re.search(rf"A: android:versionCode\([^)]*\)=\(type 0x10\)0x{VERSION_CODE:x}\s", manifest),
            "APK package or install version differs from the release configuration")
    return sha256(apk.read_bytes()).hexdigest()


def build(output_dir):
    require(not output("git", "-C", ROOT, "status", "--porcelain").strip(),
            "Build the distribution APK from a clean source checkout")
    require((Path.home() / ".android/debug.keystore").is_file(),
            "Existing Android distribution signing identity is missing")
    subprocess.run([ROOT / "gradlew", "--no-daemon", ":app:assembleRelease", "-Pliukai.signForDistribution=true"],
                   cwd=ROOT, check=True)
    apk = ROOT / "app/build/outputs/apk/release/app-release.apk"
    digest = verify(apk)
    output_dir.mkdir(parents=True, exist_ok=True)
    deliverable = output_dir / f"liu-kai-android-{VERSION}.apk"
    shutil.copyfile(apk, deliverable)
    (output_dir / "SHA256SUMS.txt").write_text(f"{digest}  {deliverable.name}\n", encoding="utf-8")
    commit = output("git", "-C", ROOT, "rev-parse", "HEAD").strip()
    (output_dir / "SOURCE.txt").write_text(
        f"source_commit={commit}\ntag=android-v{VERSION}\npackage_version={VERSION}\n"
        f"version_code={VERSION_CODE}\nsigner_sha256={SIGNER_SHA256}\ndictionary_sha256={TABLE_SHA256}\n",
        encoding="utf-8",
    )
    print(deliverable)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("build", help="build, sign and validate the distributable APK"
                        ).add_argument("output_dir", type=Path)
    commands.add_parser("verify", help="validate a newly built or downloaded APK").add_argument("apk", type=Path)
    args = parser.parse_args()
    if args.command == "build":
        build(args.output_dir)
    else:
        print(f"{verify(args.apk)}  {args.apk.name}")


if __name__ == "__main__":
    main()
