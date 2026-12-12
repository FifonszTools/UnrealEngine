# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

"""Keeps the Legacy compiler copy level with the mainline compiler. See LegacyMaintenance.md.

    python LegacySync.py report               what each Legacy file is behind by
    python LegacySync.py integrate [-c CL]    integrate what is behind and resolve
    python LegacySync.py fix-conflicts        resolve the conflict blocks `p4 resolve -af` left in Legacy files

Run from anywhere inside the workspace. Compares against the revisions the workspace has, not head.
"""

import argparse
import collections
import os
import re
import subprocess
import sys

HOST_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LEGACY_DIR = os.path.join(HOST_DIR, 'Private', 'Compiler', 'Legacy')

# Where the copied files come from. A Legacy file is matched to the one mainline file of the same name.
ENGINE_SOURCE_DIR = os.path.dirname(os.path.dirname(HOST_DIR))
MAINLINE_SPECS = [
    os.path.join(ENGINE_SOURCE_DIR, 'Runtime', 'VerseCompiler', '...'),
    os.path.join(ENGINE_SOURCE_DIR, '...', 'VerseProgramHostServices', '...'),
]

# Files of the copy that have no mainline file.
NOT_COPIES = {'verselegacyprelude.h'}

# How many revisions back to look for the one a file was copied from, when Perforce has no record.
MAX_REVISIONS_BACK = 12


def p4(*args):
    result = subprocess.run(('p4',) + args, capture_output=True, text=True, errors='replace', cwd=HOST_DIR)
    return result.stdout + result.stderr


def mainline_name(legacy_file_name):
    """LegacyFoo.cpp is the copy of Foo.cpp. Headers keep their names."""
    if legacy_file_name.startswith('Legacy') and legacy_file_name.endswith('.cpp'):
        return legacy_file_name[len('Legacy'):]
    return legacy_file_name


def find_mainline_files():
    """Lower-case file name -> [(depot path, revision the workspace has)]."""
    files = collections.defaultdict(list)
    for spec in MAINLINE_SPECS:
        for match in re.finditer(r'^(//\S+?)#(\d+) - ', p4('have', spec), re.M):
            files[match.group(1).rsplit('/', 1)[1].lower()].append((match.group(1), int(match.group(2))))
    return files


def find_integrated_revisions():
    """Legacy depot path (lower case) -> the last mainline revision integrated into it, submitted or pending."""
    revisions = {}
    spec = os.path.join(LEGACY_DIR, '...')
    for command in ('integrated', 'resolved'):
        for line in p4(command, spec).splitlines():
            # "ignored" has no "from": the mainline change is one the copy already had
            match = re.match(r'^(\S+?)(?:#\d+)? - \S+(?: from)? \S+?#(?:\d+,#)?(\d+)$', line.strip())
            if match:
                key = os.path.normcase(os.path.basename(match.group(1).replace('\\', '/')))
                revisions[key] = max(revisions.get(key, 0), int(match.group(2)))
    return revisions


def fingerprint(text):
    """The lines of a file with what the copy changes taken out, as a multiset."""
    lines = collections.Counter()
    for line in text.split('\n'):
        line = line.strip()
        if not line or line.startswith(('#include', '//', 'namespace')):
            continue
        for removed in ('VerseLegacy::', 'uLang::', 'VERSECOMPILER_API ', 'VERSEPROGRAMHOSTSERVICES_API ', 'UE_API '):
            line = line.replace(removed, '')
        lines[re.sub(r'\s+', '', line)] += 1
    return lines


def distance(a, b):
    return sum(((a - b) + (b - a)).values())


def match_revision(legacy_path, depot_path, revisions):
    """The mainline revision whose text is closest to the Legacy file. For files Perforce has no record for."""
    with open(legacy_path, encoding='utf-8', errors='replace') as legacy_file:
        mine = fingerprint(legacy_file.read())
    best = None
    for revision in revisions:
        difference = distance(mine, fingerprint(p4('print', '-q', '%s#%d' % (depot_path, revision))))
        if best is None or difference < best[0]:
            best = (difference, revision)
        if difference == 0:
            break
    return best[1], best[0]


class FBehind:
    def __init__(self, legacy_path, depot_path, copied_revision, have_revision, changes, how):
        self.legacy_path = legacy_path
        self.depot_path = depot_path
        self.copied_revision = copied_revision
        self.have_revision = have_revision
        self.changes = changes  # [(revision, changelist, user, description)] newest first
        self.how = how


def find_behind():
    mainline_files = find_mainline_files()
    integrated = find_integrated_revisions()
    behind = []
    unmatched = []
    for directory, _, file_names in os.walk(LEGACY_DIR):
        for file_name in sorted(file_names):
            if file_name.lower() in NOT_COPIES:
                continue
            legacy_path = os.path.join(directory, file_name)
            candidates = mainline_files.get(mainline_name(file_name).lower(), [])
            if len(candidates) != 1:
                unmatched.append((legacy_path, len(candidates)))
                continue
            depot_path, have_revision = candidates[0]

            log = p4('filelog', '-s', '-m%d' % MAX_REVISIONS_BACK, '%s#%d' % (depot_path, have_revision))
            history = [(int(revision), int(change), user, description) for revision, change, user, description in
                       re.findall(r"^\.\.\. #(\d+) change (\d+) \S+ on \S+ by (\S+?)@\S+ \(\S+\) '(.*)'", log, re.M)]

            copied_revision = integrated.get(os.path.normcase(file_name))
            how = 'integration record'
            if copied_revision is None:
                copied_revision, difference = match_revision(legacy_path, depot_path, [entry[0] for entry in history])
                how = 'closest text, %d lines differ' % difference
            if copied_revision < have_revision:
                changes = [entry for entry in history if entry[0] > copied_revision]
                behind.append(FBehind(legacy_path, depot_path, copied_revision, have_revision, changes, how))
    return behind, unmatched


def report(behind, unmatched):
    for entry in behind:
        print('%s: at #%d (%s), mainline is #%d' % (
            os.path.relpath(entry.legacy_path, LEGACY_DIR), entry.copied_revision, entry.how, entry.have_revision))
        for revision, change, user, description in entry.changes:
            print('    #%d  CL %d  %s  %s' % (revision, change, user, description[:70]))
    print('%d file(s) behind mainline.' % len(behind))
    for legacy_path, count in unmatched:
        print('No single mainline file for %s (%d found).' % (os.path.relpath(legacy_path, LEGACY_DIR), count))


def as_copy(line):
    """A mainline line with the copy's edits applied: no export macro, includes and Vst names of the copy."""
    line = re.sub(r'\b[A-Z]+_API\b ?', '', line)
    match = re.match(r'(\s*#include ")uLang/(.+)(".*)', line, re.S)
    if match and os.path.exists(os.path.join(LEGACY_DIR, match.group(2))):
        line = '%sCompiler/Legacy/%s%s' % match.groups()
    return re.sub(r'(?<![\w:])Verse::', 'VerseLegacy::Verse::', line)


def fix_conflicts(legacy_path):
    """Replaces each conflict block that `p4 resolve -af` wrote with mainline's side, as the copy would have it.

    A conflict is where mainline changed lines that the copy had edited. Prints each block so it can be checked.
    """
    with open(legacy_path, 'r', encoding='latin-1', newline='') as legacy_file:
        lines = legacy_file.read().split('\n')
    output = []
    section = None
    theirs = []
    yours = []
    for line in lines:
        if line.startswith('>>>> ORIGINAL '):
            section, theirs, yours = 'original', [], []
        elif section and line.startswith('==== THEIRS '):
            section = 'theirs'
        elif section and line.startswith('==== YOURS '):
            section = 'yours'
        elif section and line.startswith('<<<<'):
            replacement = [as_copy(their_line) for their_line in theirs]
            print('  conflict in %s:' % os.path.relpath(legacy_path, LEGACY_DIR))
            for old_line in yours:
                print('    - ' + old_line.rstrip())
            for new_line in replacement:
                print('    + ' + new_line.rstrip())
            output.extend(replacement)
            section = None
        elif section == 'theirs':
            theirs.append(line)
        elif section == 'yours':
            yours.append(line)
        elif section is None:
            output.append(line)
    with open(legacy_path, 'w', encoding='latin-1', newline='') as legacy_file:
        legacy_file.write('\n'.join(output))


def has_conflict_markers(legacy_path):
    with open(legacy_path, 'r', encoding='latin-1') as legacy_file:
        return any(line.startswith('>>>> ORIGINAL ') for line in legacy_file)


def fix_all_conflicts():
    for directory, _, file_names in os.walk(LEGACY_DIR):
        for file_name in sorted(file_names):
            legacy_path = os.path.join(directory, file_name)
            if has_conflict_markers(legacy_path):
                fix_conflicts(legacy_path)


def check_copy():
    """Lists mainline text that a merge brought in unchanged and that the copy must not have."""
    found = 0
    for directory, _, file_names in os.walk(LEGACY_DIR):
        for file_name in sorted(file_names):
            legacy_path = os.path.join(directory, file_name)
            with open(legacy_path, 'r', encoding='latin-1') as legacy_file:
                for number, line in enumerate(legacy_file, 1):
                    if as_copy(line) != line and not re.search(r'(?<![\w:])Verse::', line):
                        print('  %s(%d): %s' % (os.path.relpath(legacy_path, LEGACY_DIR), number, line.strip()))
                        found += 1
    if found:
        print('%d line(s) above still name the mainline module: an export macro, or an include of a copied file.' % found)


def integrate(behind, changelist):
    change_arguments = ('-c', changelist) if changelist else ()
    conflicts = []
    for entry in behind:
        revision_range = '%s#%d,#%d' % (entry.depot_path, entry.copied_revision + 1, entry.have_revision)
        output = p4('integ', *change_arguments, revision_range, entry.legacy_path)
        if ' - integrate from ' not in output:
            print('Not integrated: %s\n    %s' % (entry.legacy_path, output.strip()))
            continue
        output = p4('resolve', '-am', entry.legacy_path)
        chunks = re.search(r'Diff chunks: .*', output)
        skipped = 'resolve skipped' in output
        print('%s %s  %s' % ('CONFLICT' if skipped else 'merged  ', os.path.relpath(entry.legacy_path, LEGACY_DIR),
                             chunks.group(0) if chunks else output.strip()))
        if skipped:
            conflicts.append(entry.legacy_path)
    print('%d file(s) integrated, %d with conflicts.' % (len(behind), len(conflicts)))
    for legacy_path in conflicts:
        p4('resolve', '-af', legacy_path)
        p4('edit', *change_arguments, legacy_path)
        fix_conflicts(legacy_path)
    if conflicts:
        print('Each conflict above took mainline\'s lines with the copy\'s edits applied. Check them, then build.')
    check_copy()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('command', choices=['report', 'integrate', 'fix-conflicts'])
    parser.add_argument('-c', dest='changelist', help='pending changelist to open the integrations in')
    arguments = parser.parse_args()

    if arguments.command == 'fix-conflicts':
        fix_all_conflicts()
        return 0

    behind, unmatched = find_behind()
    if arguments.command == 'report':
        report(behind, unmatched)
    else:
        integrate(behind, arguments.changelist)
    return 0


if __name__ == '__main__':
    sys.exit(main())
