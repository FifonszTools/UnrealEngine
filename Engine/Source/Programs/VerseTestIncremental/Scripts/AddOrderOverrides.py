# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

"""Adds `order` entries to the override file of the test scripts, from the output of `testcompare -sema`.

`testcompare -sema` prints a line `order: <script>:<line>: <codes>` for each assert_semantic_error whose glitches through the
queries are those of the legacy compiler while the script lists their codes in another order than that of their places. For
each such line this writes the entry that restates the assert's line with the codes in that order, or gives the `order`
entry the line has already its new line.

    VerseTestIncremental.exe VerseTestScript -run="testcompare -sema <Tests>" > log.txt
    python AddOrderOverrides.py log.txt

The entries are kept in the order of their script and line. An entry of another reason is never changed: a line that has
one is reported and left alone.
"""

import argparse
import os
import re
import sys

HOST = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ORDER_LINE = re.compile(rb'^\s*order: (.+):(\d+): (\d+(?:, \d+)*)\s*$')
REASON = b'# order: the codes by place'


def split_lines(data):
    """The lines of a file with no line endings, as the host splits them. A byte order mark is not of the first line."""
    if data.startswith(b'\xef\xbb\xbf'):
        data = data[3:]
    lines = data.split(b'\n')
    if lines and lines[-1] == b'':
        lines.pop()
    return [line[:-1] if line.endswith(b'\r') else line for line in lines]


def read_overrides(path):
    """(the comment lines at the top of the file, [[the comment lines of an entry, script, line, old line, new line]])."""
    lines = split_lines(open(path, 'rb').read()) if os.path.exists(path) else []
    top = []
    index = 0
    while index < len(lines) and lines[index].startswith(b'#'):
        top.append(lines[index])
        index += 1
    if index < len(lines) and lines[index].startswith(b'@ '):
        # No empty line after the top: its last line is the reason of the first entry
        index -= 1
        top.pop()

    entries = []
    comments = []
    while index < len(lines):
        line = lines[index]
        if line.startswith(b'@ '):
            script, _, number = line[2:].rpartition(b':')
            if index + 2 >= len(lines) or not lines[index + 1].startswith(b'- ') or not lines[index + 2].startswith(b'+ ') or not number.isdigit():
                sys.exit('%s(%d): not an entry. Run `testcompare` for what is wrong with the file.' % (path, index + 1))
            entries.append([comments, script, int(number), lines[index + 1][2:], lines[index + 2][2:]])
            comments = []
            index += 3
        else:
            if line.startswith(b'#'):
                comments.append(line)
            index += 1
    return top, entries


def restate(old_line, codes):
    """The assert's line with the codes of its first parentheses replaced by codes, each where one was. None if they are not the same codes."""
    match = re.match(rb'^([^(]*\()([^)]*)(\).*)$', old_line)
    if not match:
        return None
    parts = match.group(2).split(b',')
    if sorted(part.strip() for part in parts) != sorted(codes):
        return None
    restated = [re.sub(rb'\S+', lambda _, code=code: code, part, count=1) for part, code in zip(parts, codes)]
    return match.group(1) + b','.join(restated) + match.group(3)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('log', help='the output of `testcompare -sema`')
    parser.add_argument('--tests', default=os.path.join(HOST, '..', 'VerseTestScriptCmd', 'Tests'), help='the directory the entries name scripts under')
    parser.add_argument('--overrides', default=os.path.join(HOST, 'TestProjects', 'VerseTestScript', 'AssertOverrides.txt'), help='the override file')
    arguments = parser.parse_args()

    top, entries = read_overrides(arguments.overrides)
    # The host matches an entry to its script ignoring case
    by_place = {(script.lower(), line): entry for entry in entries for script, line in [(entry[1], entry[2])]}

    added = changed = failed = 0
    for log_line in open(arguments.log, 'rb').read().splitlines():
        match = ORDER_LINE.match(log_line)
        if not match:
            continue
        script, line, codes = match.group(1), int(match.group(2)), match.group(3).split(b', ')
        place = '%s:%d' % (script.decode('utf-8', 'replace'), line)

        script_path = os.path.join(arguments.tests, script.decode('utf-8'))
        script_lines = split_lines(open(script_path, 'rb').read()) if os.path.exists(script_path) else []
        new_line = restate(script_lines[line - 1], codes) if line <= len(script_lines) else None
        if new_line is None or new_line == script_lines[line - 1]:
            print('%s: the line does not list the codes %s in another order' % (place, b', '.join(codes).decode()))
            failed += 1
            continue

        entry = by_place.get((script.lower(), line))
        if entry is None:
            entry = [[REASON], script, line, script_lines[line - 1], new_line]
            entries.append(entry)
            by_place[(script.lower(), line)] = entry
            added += 1
        elif entry[0] and entry[0][-1].startswith(b'# order:') and entry[3] == script_lines[line - 1]:
            changed += 0 if entry[4] == new_line else 1
            entry[4] = new_line
        else:
            print('%s: the line has an entry that is not an `order` entry of the line as it is. Revise it by hand.' % place)
            failed += 1

    entries.sort(key=lambda entry: (entry[1].lower(), entry[2]))
    text = [b'\r\n'.join(top) + b'\r\n'] if top else []
    for comments, script, line, old_line, new_line in entries:
        text.append(b'\r\n'.join(comments + [b'@ %s:%d' % (script, line), b'- ' + old_line, b'+ ' + new_line]) + b'\r\n')
    with open(arguments.overrides, 'wb') as overrides:
        overrides.write(b'\r\n'.join(text))

    print('%d entries added, %d changed, %d lines not handled. %s has %d entries, %d of them `order`.' % (
        added, changed, failed, arguments.overrides, len(entries), sum(1 for entry in entries if entry[0] and entry[0][-1].startswith(b'# order:'))))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
