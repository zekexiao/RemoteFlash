#!/usr/bin/env python3
"""Format the repository's C++ sources with clang-format.

    python tools/format.py           # rewrite files in place
    python tools/format.py --check   # list unformatted files, exit 1 if any
    python tools/format.py FILE...   # limit to the given files

The style lives in .clang-format. Different clang-format major versions lay
out some constructs differently, so the version is pinned; install it with
`pip install clang-format==21.1.6` or point CLANG_FORMAT at a matching binary.
"""
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

REQUIRED_MAJOR = 21
ROOT = Path(__file__).resolve().parent.parent
PATTERNS = ('*.cpp', '*.h')


def find_clang_format():
    exe = os.environ.get('CLANG_FORMAT') or shutil.which('clang-format')
    if not exe:
        sys.exit('clang-format not found: pip install clang-format==21.1.6, or set CLANG_FORMAT')
    out = subprocess.run([exe, '--version'], capture_output=True, text=True).stdout
    match = re.search(r'version (\d+)\.', out)
    if not match or int(match.group(1)) != REQUIRED_MAJOR:
        sys.exit(f'{exe} reports "{out.strip()}"; clang-format {REQUIRED_MAJOR}.x is required '
                 '(pip install clang-format==21.1.6, or set CLANG_FORMAT)')
    return exe


def tracked_sources():
    out = subprocess.run(['git', 'ls-files', '--', *PATTERNS], cwd=ROOT, capture_output=True, text=True,
                         check=True).stdout
    return [line for line in out.splitlines() if line]


def main(argv):
    check = '--check' in argv
    files = [a for a in argv if not a.startswith('--')] or tracked_sources()
    exe = find_clang_format()
    unformatted = []
    for name in files:
        path = ROOT / name if not os.path.isabs(name) else Path(name)
        original = path.read_bytes()
        formatted = subprocess.run([exe, '--style=file', f'--assume-filename={path}'], input=original,
                                   capture_output=True, cwd=ROOT, check=True).stdout
        if formatted == original:
            continue
        unformatted.append(name)
        if not check:
            path.write_bytes(formatted)
    verb = 'need formatting' if check else 'formatted'
    for name in unformatted:
        print(f'{verb}: {name}')
    print(f'{len(unformatted)} of {len(files)} files {verb}')
    return 1 if check and unformatted else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
