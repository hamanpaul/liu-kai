"""Main generator regressions. Exercise the in-memory API without the tools line."""
import os
from pathlib import Path
import shutil
import subprocess

import pytest


ENGINE = Path(__file__).resolve().parents[2] / "shared/decoder/engine"


@pytest.fixture(scope="module")
def generator(tmp_path_factory):
    compiler = os.environ.get("CXX", "g++")
    if not shutil.which(compiler):
        pytest.skip("C++17 compiler unavailable")
    folder = tmp_path_factory.mktemp("main-gen")
    binary = folder / ("gen.exe" if os.name == "nt" else "gen")
    flags = [compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-pedantic"]
    subprocess.run([*flags, "-c", ENGINE / "gen.cpp", "-o", folder / "gen.o"], check=True)
    subprocess.run([*flags, ENGINE / "tests/baseline.cpp", "-o", binary], check=True)
    return binary


@pytest.fixture
def inputs(tmp_path):
    (tmp_path / "ids.txt").write_bytes("U+4E00\t一\t一\nU+6797\t林\t⿰木木\nU+20000\t𠀀\t⿰木口[J]\t⿰木木[T]\n".encode())
    shutil.copyfile(ENGINE / "data/roots.tsv", tmp_path / "roots.tsv")
    return tmp_path


def invoke(generator, folder, *args):
    env = {k: v for k, v in os.environ.items() if not k.startswith("LIUKAI_")}
    return subprocess.run([generator, *args], cwd=folder, env=env, capture_output=True)


def exception(folder, name, body):
    (folder / f"{name}.tsv").write_bytes(("section\tcode\ttext\treason\n" + body).encode())


def test_pipeline_baseline(generator, inputs):
    result = invoke(generator, inputs, "result")
    assert result.returncode == 0, result.stderr
    assert (inputs / "result/rows.tsv").read_bytes() == (
        "section\tcode\ttext\nTRADITIONAL\te\t一\nTRADITIONAL\tttn\t林\nJAPANESE\ttoo\t𠀀\n").encode()
    assert b"\tprimary\tnative\t" in (inputs / "result/sources.tsv").read_bytes()


def test_source_union_and_scalar_validation(generator, inputs):
    result = invoke(generator, inputs)
    assert result.returncode == 0, result.stderr
    assert (inputs / "dedup/rows.tsv").read_bytes().count(b"\n") == 3
    assert (inputs / "dedup/sources.tsv").read_bytes().count(b"\n") == 4


def test_exclusion_and_literal(generator, inputs):
    exception(inputs, "exclude", "TRADITIONAL\tttn\t林\tunsupported\n")
    exception(inputs, "literal", "TRADITIONAL\t,a\t！\tsymbol\n")
    result = invoke(generator, inputs, "result")
    assert result.returncode == 0, result.stderr
    assert (inputs / "result/rows.tsv").read_bytes() == (
        "section\tcode\ttext\nTRADITIONAL\t,a\t！\nTRADITIONAL\te\t一\nJAPANESE\ttoo\t𠀀\n").encode()
    assert b"\tliteral\tnative\tliteral.symbol\n" in (inputs / "result/sources.tsv").read_bytes()


@pytest.mark.parametrize("excluded,literal,error", [
    ("ab\t林\tr", "", b"stale exclusion"),
    ("ttn\t林\tr", "ttn\t林\ts", b"conflicting"),
    ("", "ttn\t林\tr", b"redundant"),
    ("", "x\t林\tr\nTRADITIONAL\tx\t林\ts", b"duplicate"),
    ("", "x\t森\tr", b"outside scope"),
    ("", "extra\t林\tr", b"invalid exception"),
    ("", "x\t林\t", b"invalid exception"),
    ("", "x\t林林\tr", b"invalid text"),
])
def test_reject_invalid_lists(generator, inputs, excluded, literal, error):
    for name, entry in (("exclude", excluded), ("literal", literal)):
        if entry:
            exception(inputs, name, "TRADITIONAL\t" + entry + "\n")
    result = invoke(generator, inputs, "result")
    assert result.returncode != 0 and error in result.stderr
    assert not (inputs / "result").exists()
