"""Regression tests for the main line's generator CLI, using synthetic data only."""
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
    binary = tmp_path_factory.mktemp("main-gen") / ("gen.exe" if os.name == "nt" else "gen")
    subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", ENGINE / "gen.cpp", "-o", binary],
                   check=True)
    return binary


def invoke(generator, folder, *more):
    env = {k: v for k, v in os.environ.items() if not k.startswith("LIUKAI_")}
    return subprocess.run([generator, "--target", "pipeline", "--data", ".", "--inputs", ".", "--out", "result",
                           *more], cwd=folder, env=env, capture_output=True)


def test_pipeline_baseline(generator, tmp_path):
    (tmp_path / "scope.tsv").write_bytes("section\ttext\nTRADITIONAL\t一\n".encode())
    (tmp_path / "ids.txt").write_bytes("U+4E00\t一\t一\n".encode())
    if (ENGINE / "data/roots.tsv").is_file():
        shutil.copyfile(ENGINE / "data/roots.tsv", tmp_path / "roots.tsv")
    result = invoke(generator, tmp_path)
    assert result.returncode == 0, result.stderr
    assert (tmp_path / "result/rows.tsv").read_bytes() == "section\tcode\ttext\nTRADITIONAL\te\t一\n".encode()
    assert b"\tprimary\tnative\t" in (tmp_path / "result/sources.tsv").read_bytes()
