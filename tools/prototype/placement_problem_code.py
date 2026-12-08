"""Decode the problem code announced when words could not be placed on screen.

The announcement ends with three numbers: the publication stage, the source
line of the failed check (0 when the failure was not a check) and a three-digit
FNV-1a code of the failure's fixed message. This lists every fixed message in
the sources with that code, or only the ones matching a reported code.

    python -B tools/prototype/placement_problem_code.py [code] [line]
"""
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[2]
FOLDERS = ('src', 'include', 'tools/prototype/minimal_reading')
# A failure message is a sentence: it starts with a capital, has a space and
# ends with a full stop. Checks often put it on the line after the condition.
LITERAL = re.compile(r'"([A-Z](?:[^"\\\n]|\\.)* (?:[^"\\\n]|\\.)*\.)"')


def code(text):
    value = 2166136261
    for byte in text.encode('utf-8'):
        value = ((value ^ byte) * 16777619) & 0xffffffff
    return value % 1000


def messages():
    for folder in FOLDERS:
        for path in sorted((ROOT / folder).rglob('*')):
            if path.suffix not in ('.cpp', '.hpp', '.h'):
                continue
            for number, line in enumerate(path.read_text(encoding='utf-8', errors='replace').splitlines(), 1):
                for text in LITERAL.findall(line):
                    yield code(text), number, path.relative_to(ROOT).as_posix(), text
    for text in ('unknown', 'bad allocation'):
        yield code(text), 0, '(not a check)', text


def main():
    wanted = int(sys.argv[1]) if len(sys.argv) > 1 else None
    line = int(sys.argv[2]) if len(sys.argv) > 2 else None
    for value, number, path, text in sorted(set(messages())):
        if wanted is not None and value != wanted:
            continue
        mark = '  <- same line' if line is not None and line == number else ''
        print(f'{value:03d}  {path}:{number}  {text}{mark}')


if __name__ == '__main__':
    main()
