"""Run MinGW with its own runtime DLLs first and without Windows error dialogs.

Usage: python native/toolchain.py --architecture x86 -- -std=c++17 source.cpp -o out.exe
       python native/toolchain.py --architecture x64 --check
"""
import argparse
import ctypes
import os
from pathlib import Path
import subprocess
import sys

# PE machine, compiler target and default compiler of each architecture.
ARCHITECTURES = {
    'x64': (0x8664, 'x86_64-w64-mingw32', 'C:/msys64/mingw64/bin/g++.exe'),
    'x86': (0x14c, 'i686-w64-mingw32', 'C:/msys64/mingw32/bin/g++.exe'),
}


def pe_machine(path):
    data = path.read_bytes()
    if data[:2] != b'MZ' or len(data) < 64:
        raise ValueError(f'Not a PE executable: {path}')
    offset = int.from_bytes(data[60:64], 'little')
    if data[offset:offset+4] != b'PE\0\0':
        raise ValueError(f'Invalid PE signature: {path}')
    return int.from_bytes(data[offset+4:offset+6], 'little')


def run_checked(*command):
    result = subprocess.run([str(x) for x in command], capture_output=True, timeout=30)
    text = (result.stdout + result.stderr).decode('utf-8', errors='replace').strip()
    if result.returncode:
        raise RuntimeError(f'{command[0]} failed: 0x{result.returncode & 0xffffffff:08x} {text}')
    return text


def preflight(architecture, compiler):
    machine, expected_target, _ = ARCHITECTURES[architecture]
    if pe_machine(compiler) != machine:
        raise ValueError(f'Compiler PE architecture does not match {architecture}')
    target = run_checked(compiler, '-dumpmachine')
    if target != expected_target:
        raise ValueError(f'Compiler target mismatch: {target}')
    child = (compiler.parent / run_checked(compiler, '-print-prog-name=cc1plus')).resolve(strict=True)
    if pe_machine(child) != machine:
        raise ValueError(f'cc1plus PE architecture does not match {architecture}')
    # Executing the actual child verifies its runtime dependencies, rather
    # than assuming a successful g++ --version also proves cc1plus can start.
    run_checked(child, '--version')
    version = run_checked(compiler, '--version')
    if not version:
        raise RuntimeError('g++ returned no version information')
    return f'{architecture}: {target}; {version.splitlines()[0]}; {child}'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--architecture', choices=ARCHITECTURES, required=True)
    parser.add_argument('--compiler', type=Path)
    parser.add_argument('--check', action='store_true')
    parser.add_argument('arguments', nargs=argparse.REMAINDER)
    options = parser.parse_args()
    compiler = (options.compiler or Path(ARCHITECTURES[options.architecture][2])).resolve(strict=True)
    # Only this process and its children see the changed PATH.
    os.environ['PATH'] = f"{compiler.parent}{os.pathsep}{os.environ.get('PATH', '')}"
    # Children inherit the process error mode. Missing DLLs and loader faults
    # must return exit codes, never leave modal dialogs on the user's desktop.
    ctypes.WinDLL('kernel32').SetErrorMode(0x0001 | 0x0002 | 0x8000)
    details = preflight(options.architecture, compiler)
    if options.check:
        print(details)
        return 0
    arguments = options.arguments
    if arguments[:1] == ['--']:
        arguments = arguments[1:]
    if not arguments:
        parser.error('supply compiler arguments after --, or use --check')
    code = subprocess.run([str(compiler), *arguments]).returncode
    if code:
        print(f'Compiler exited 0x{code & 0xffffffff:08x}', file=sys.stderr)
    return code if 0 <= code <= 255 else 1


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (OSError, ValueError, RuntimeError, subprocess.TimeoutExpired) as error:
        print(f'Toolchain preflight failed: {error}', file=sys.stderr)
        sys.exit(1)
