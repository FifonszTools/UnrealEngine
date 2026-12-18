# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
"""Runs groups of the networked physics test suite and prints one summary.

The groups are in groups.json beside this script, whatever runs them: automation specs in an editor,
GoogleTest in HeadlessChaos, Catch2 in ChaosPhysicsTests.

    run_netphysics_tests.py --list
    run_netphysics_tests.py --project <path to .uproject> --tier smoke
    run_netphysics_tests.py --project <path to .uproject> --groups Flow.Resim,Flow.Tick --repeat 3
    run_netphysics_tests.py --groups Solver

Exit code: 0 when every selected group ran and passed with no warning and, with --repeat, every case logged
the same recorder hash in every run; 1 on a failure, a warning or a hash that differs; otherwise 2 when a
group did not run (its executable is not built, its project was not given, or its filter matched no test).
The pending tier never changes the exit code.
"""

import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ElementTree

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
ROOT_DIR = os.path.normpath(os.path.join(SCRIPT_DIR, "..", "..", "..", "..", ".."))
MANIFEST_PATH = os.path.join(SCRIPT_DIR, "groups.json")

RECORDER_HASH = re.compile(r"LogNetPhysicsTests: Display: RecorderHash Path=(.*) Hash=([0-9a-f]+) Rows=(\d+)")
PENDING_CASE = re.compile(r"LogNetPhysicsTests: Display: PendingCase Path=(.*?) Kind=(\w+) Side=([\w-]+) Reason=(.*)")


class GroupResult:
    def __init__(self, group):
        self.group = group
        self.passed = 0
        self.failed = 0
        self.warned = 0
        self.disabled = 0
        self.seconds = 0.0
        self.not_run = ""
        self.details = []

    @property
    def ran(self):
        return self.passed + self.failed


def load_manifest():
    with open(MANIFEST_PATH, encoding="utf-8") as handle:
        return json.load(handle)


def select_groups(manifest, args):
    names = [name.strip() for name in args.groups.split(",") if name.strip()] if args.groups else []
    drivers = [name.strip() for name in args.drivers.split(",") if name.strip()] if args.drivers else []
    hosts = [name.strip() for name in args.hosts.split(",") if name.strip()] if args.hosts else []
    selected = []
    for group in manifest["groups"]:
        tiers = group.get("tier", [])
        if args.tier:
            if args.tier not in tiers:
                continue
        elif "pending" in tiers and not any(group["group"] == name for name in names):
            # The pending tier runs only when asked for by tier or by its exact name.
            continue
        if names and "all" not in names and not any(group["group"] == name or group["group"].startswith(name + ".") for name in names):
            continue
        if drivers and group.get("drivers") and not set(drivers) & set(group["drivers"]):
            continue
        group_hosts = group.get("hosts", "Both")
        if hosts and group_hosts != "Both" and not set(hosts) & set(group_hosts):
            continue
        selected.append(group)
    return selected


def print_list(groups):
    print("%-26s %-11s %-18s %-14s %-8s %-8s %s" % ("group", "kind", "host", "tier", "drivers", "hosts", "filter"))
    for group in groups:
        hosts = group.get("hosts", "Both")
        print("%-26s %-11s %-18s %-14s %-8s %-8s %s" % (
            group["group"], group["kind"], group["host"], ",".join(group.get("tier", [])),
            ",".join(group.get("drivers", [])) or "-", hosts if isinstance(hosts, str) else ",".join(hosts), group["filter"]))
        for known in group.get("known_failing", []):
            print("    known failing: %s" % known["test"])
            print("        contradicts: %s" % known["contradicts"])


def find_editor_cmd(project):
    project_dir = os.path.dirname(project)
    name = os.path.splitext(os.path.basename(project))[0]
    return os.path.join(project_dir, "Binaries", "Win64", name + "Editor-Cmd.exe")


def path_matches(group, path, drivers, hosts):
    if not path.startswith(group["filter"]):
        return False
    segments = path.split(".")
    if drivers and group.get("drivers") and not set(drivers) & set(segments):
        return False
    if hosts and group.get("hosts", "Both") != "Both" and not set(hosts) & set(segments):
        return False
    return True


def run_editor_once(args, groups, run_dir):
    """Runs every automation group in one editor. Returns (tests by path, recorder hashes by path, pending notes by path)."""
    report_dir = os.path.join(run_dir, "report")
    log_path = os.path.join(run_dir, "run.log")
    filters = "+".join(group["filter"] for group in groups)
    command = [
        args.editor_cmd, args.project,
        "-ExecCmds=Automation RunTests %s; Quit" % filters,
        "-TestExit=Automation Test Queue Empty",
        "-ReportExportPath=%s" % report_dir,
        "-unattended", "-nopause", "-nullrhi", "-NoSound", "-nosplash", "-NoVerifyGC", "-log",
        "-abslog=%s" % log_path,
    ]
    with open(os.path.join(run_dir, "stdout.txt"), "w") as stdout:
        subprocess.call(command, stdout=stdout, stderr=subprocess.STDOUT)

    tests = {}
    index_path = os.path.join(report_dir, "index.json")
    if os.path.exists(index_path):
        with open(index_path, encoding="utf-8-sig") as handle:
            for test in json.load(handle).get("tests", []):
                tests[test["fullTestPath"]] = test
    hashes = {}
    pending = {}
    if os.path.exists(log_path):
        with open(log_path, encoding="utf-8", errors="replace") as handle:
            for line in handle:
                match = RECORDER_HASH.search(line)
                if match:
                    hashes[match.group(1)] = match.group(2)
                match = PENDING_CASE.search(line)
                if match:
                    pending[match.group(1)] = (match.group(2), match.group(3), match.group(4).strip())
    return tests, hashes, pending


def run_automation(args, groups, results, report_root, drivers, hosts):
    if not groups:
        return
    reason = ""
    if not args.project:
        reason = "no --project given"
    elif not os.path.exists(args.project):
        reason = "project not found: %s" % args.project
    elif not os.path.exists(args.editor_cmd):
        reason = "editor not built: %s" % args.editor_cmd
    if reason:
        for group in groups:
            results[group["group"]].not_run = reason
        return

    runs = []
    for run_index in range(max(1, args.repeat)):
        run_dir = os.path.join(report_root, "automation_run%d" % (run_index + 1))
        os.makedirs(run_dir, exist_ok=True)
        start = time.time()
        runs.append(run_editor_once(args, groups, run_dir))
        print("automation run %d of %d: %.0f s, %d tests" % (run_index + 1, max(1, args.repeat), time.time() - start, len(runs[-1][0])), flush=True)

    for group in groups:
        result = results[group["group"]]
        is_pending = "pending" in group.get("tier", [])
        for run_index, (tests, hashes, pending) in enumerate(runs):
            for path in sorted(tests):
                if not path_matches(group, path, drivers, hosts):
                    continue
                test = tests[path]
                result.seconds += test.get("duration", 0.0)
                ok = test.get("state") == "Success" and not test.get("errors")
                if ok and test.get("warnings"):
                    result.warned += 1
                    result.details.append("WARNING run %d: %s" % (run_index + 1, path))
                if ok:
                    result.passed += 1
                else:
                    result.failed += 1
                    result.details.append("FAILED run %d: %s" % (run_index + 1, path))
                if is_pending:
                    kind, side, why = pending.get(path, ("?", "?", "routed by a missing host capability"))
                    result.details.append("pending %s: %s [%s, %s] %s" % ("NOW PASSES" if ok else "still fails", path, kind, side, why))
        if result.ran == 0 and not is_pending:
            result.not_run = "no test matched %s" % group["filter"]
        if len(runs) > 1:
            first_hashes = runs[0][1]
            for path in sorted(first_hashes):
                if not path_matches(group, path, drivers, hosts):
                    continue
                values = [run[1].get(path, "missing") for run in runs]
                if len(set(values)) != 1:
                    result.failed += 1
                    result.details.append("HASH DIFFERS: %s: %s" % (path, " ".join(values)))


def run_gtest(args, group, program, result, report_root):
    executable = os.path.join(ROOT_DIR, program["executable"])
    if not os.path.exists(executable):
        result.not_run = "not built: %s (build: %s)" % (program["executable"], program["build"])
        return
    xml_path = os.path.join(report_root, "%s.xml" % group["group"])
    start = time.time()
    with open(os.path.join(report_root, "%s.txt" % group["group"]), "w") as stdout:
        subprocess.call([executable, "--gtest_filter=%s" % group["filter"], "--gtest_output=xml:%s" % xml_path],
                        stdout=stdout, stderr=subprocess.STDOUT, cwd=os.path.dirname(executable))
    result.seconds = time.time() - start
    if not os.path.exists(xml_path):
        result.failed += 1
        result.details.append("FAILED: %s wrote no result file (crashed?)" % program["executable"])
        return
    for case in ElementTree.parse(xml_path).getroot().iter("testcase"):
        name = "%s.%s" % (case.get("classname"), case.get("name"))
        if case.get("status") == "notrun" or case.find("skipped") is not None:
            result.disabled += 1
        elif case.find("failure") is not None:
            result.failed += 1
            result.details.append("FAILED: %s" % name)
        else:
            result.passed += 1
    if result.ran == 0:
        result.not_run = "no test matched %s" % group["filter"]


def run_catch2(args, group, program, result, report_root):
    executable = os.path.join(ROOT_DIR, program["executable"])
    if not os.path.exists(executable):
        result.not_run = "not built: %s (build: %s)" % (program["executable"], program["build"])
        return
    xml_path = os.path.join(report_root, "%s.xml" % group["group"])
    start = time.time()
    with open(os.path.join(report_root, "%s.txt" % group["group"]), "w") as stdout:
        subprocess.call([executable, group["filter"], "--reporter", "junit", "--out", xml_path],
                        stdout=stdout, stderr=subprocess.STDOUT, cwd=os.path.dirname(executable))
    result.seconds = time.time() - start
    if not os.path.exists(xml_path):
        result.failed += 1
        result.details.append("FAILED: %s wrote no result file (crashed?)" % program["executable"])
        return
    for case in ElementTree.parse(xml_path).getroot().iter("testcase"):
        if case.find("failure") is not None or case.find("error") is not None:
            result.failed += 1
            result.details.append("FAILED: %s" % case.get("name"))
        elif case.find("skipped") is not None:
            result.disabled += 1
        else:
            result.passed += 1
    if result.ran == 0:
        result.not_run = "no test matched %s" % group["filter"]


def print_summary(groups, results):
    print("")
    print("%-26s %-18s %-10s %7s %7s %8s %9s %8s  %s" % ("group", "host", "drivers", "passed", "failed", "warnings", "disabled", "seconds", "status"))
    any_failed = False
    any_not_run = False
    for group in groups:
        result = results[group["group"]]
        is_pending = "pending" in group.get("tier", [])
        if result.not_run:
            status = "NOT RUN: " + result.not_run
            any_not_run = any_not_run or not is_pending
        elif is_pending:
            status = "pending tier: reported only"
        elif result.failed or result.warned:
            status = "FAILED"
            any_failed = True
        else:
            status = "passed"
        print("%-26s %-18s %-10s %7d %7d %8d %9d %8.1f  %s" % (
            group["group"], group["host"], ",".join(group.get("drivers", [])) or "-",
            result.passed, result.failed, result.warned, result.disabled, result.seconds, status))
        for detail in result.details:
            print("    " + detail)
        for known in group.get("known_failing", []):
            print("    known failing (disabled): %s" % known["test"])
    exit_code = 1 if any_failed else (2 if any_not_run else 0)
    total_passed = sum(results[group["group"]].passed for group in groups)
    total_failed = sum(results[group["group"]].failed for group in groups)
    total_not_run = sum(1 for group in groups if results[group["group"]].not_run)
    print("")
    print("TOTAL passed=%d failed=%d groups_not_run=%d exit=%d" % (total_passed, total_failed, total_not_run, exit_code))
    return exit_code


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--list", action="store_true", help="list the selected groups and exit")
    parser.add_argument("--groups", default="", help="comma separated group names; a name selects its sub-groups (Flow selects Flow.*); 'all'")
    parser.add_argument("--tier", default="", choices=["", "smoke", "full", "nightly", "pending"])
    parser.add_argument("--drivers", default="", help="comma separated driver names, for example Stock")
    parser.add_argument("--hosts", default="", help="comma separated host names, for example Actor")
    parser.add_argument("--repeat", type=int, default=1, help="run the automation groups this many times and compare recorder hashes")
    parser.add_argument("--project", default=os.environ.get("NETPHYSICS_TEST_PROJECT", ""), help="the .uproject whose editor runs the automation groups (or set NETPHYSICS_TEST_PROJECT)")
    parser.add_argument("--editor-cmd", default="", help="the editor executable; default <project dir>/Binaries/Win64/<project>Editor-Cmd.exe")
    parser.add_argument("--report", default="", help="folder for logs and reports; default a new temporary folder")
    args = parser.parse_args()

    manifest = load_manifest()
    groups = select_groups(manifest, args)
    if args.list:
        print_list(groups)
        return 0
    if not groups:
        print("No group selected.")
        return 2
    if args.project and not args.editor_cmd:
        args.editor_cmd = find_editor_cmd(args.project)

    report_root = args.report or tempfile.mkdtemp(prefix="netphysics_tests_")
    os.makedirs(report_root, exist_ok=True)
    print("Reports: %s" % report_root, flush=True)

    drivers = [name.strip() for name in args.drivers.split(",") if name.strip()]
    hosts = [name.strip() for name in args.hosts.split(",") if name.strip()]
    results = {group["group"]: GroupResult(group) for group in groups}
    run_automation(args, [group for group in groups if group["kind"] == "automation"], results, report_root, drivers, hosts)
    for group in groups:
        program = manifest["programs"].get(group["host"])
        if group["kind"] == "gtest":
            run_gtest(args, group, program, results[group["group"]], report_root)
        elif group["kind"] == "catch2":
            run_catch2(args, group, program, results[group["group"]], report_root)
        elif group["kind"] != "automation":
            results[group["group"]].not_run = "no runner for kind %s" % group["kind"]
    return print_summary(groups, results)


if __name__ == "__main__":
    sys.exit(main())
