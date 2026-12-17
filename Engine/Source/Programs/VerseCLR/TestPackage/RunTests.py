# Copyright Epic Games, Inc. All Rights Reserved.
# Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

# Checks how VerseCLR runs Verse functions from the command line, on a BPVM build of VerseCLR.
# Usage: python RunTests.py [--exe=<path to VerseCLR exe>]
# Prints one line per check and exits with 1 if any check failed.

import argparse
import pathlib
import subprocess
import sys

TEST_PACKAGE = pathlib.Path(__file__).parent.resolve()
BINARIES = TEST_PACKAGE.parents[3] / "Binaries" / "Win64"
VRC_PROJECT = TEST_PACKAGE / "VRCTest" / "VRCTest.vproject"
VRC_FILE = TEST_PACKAGE / "VRCTest" / "VRCTest.verse"
SUSPENDS_PROJECT = TEST_PACKAGE / "VRCTestSuspends" / "VRCTestSuspends.vproject"

# Lines VerseCLR prints around every run, which the checks ignore.
STATUS_PREFIXES = ("LogStreaming:", "A vproject has opened from:", "Compiled in ", "Running: ", "Ran function in ", "Peak resident set size:")

ARGUMENTS_NOT_SUPPORTED = "passing arguments is not supported on the BPVM yet"

# Each run takes well under a second, so a run this long is hung, for example a <suspends> function that never stops.
RUN_TIMEOUT_SECONDS = 120

# Lines VerseCLR prints when it crashes, so an expected error doesn't pass when VerseCLR crashed after printing it.
CRASH_MARKERS = ["Assertion failed", "appError called", "Unhandled Exception"]

Errors = 0


def find_default_exe():
    exes = sorted(f for f in BINARIES.glob("VerseCLR*.exe") if not f.name.startswith("VerseCLRVM"))
    return exes[0] if exes else None


def run(exe, open_path, args):
    command = [str(exe), "--nolog", f"--open={open_path}"] + args
    try:
        result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True, timeout=RUN_TIMEOUT_SECONDS)
    except subprocess.TimeoutExpired:
        return None, [f"VerseCLR did not exit within {RUN_TIMEOUT_SECONDS} seconds"]
    lines = [line.strip() for line in result.stdout.splitlines()]
    lines = [line for line in lines if line and not line.startswith(STATUS_PREFIXES)]
    return result.returncode, lines


def report(name, ok, detail):
    global Errors
    if ok:
        print(f"{name} : OK")
    else:
        Errors += 1
        print(f"{name} : FAILED: {detail}")


def expect_output(exe, name, args, expected, open_path=VRC_PROJECT):
    """Expects exit code 0 and exactly the expected output lines."""
    code, lines = run(exe, open_path, args)
    report(name, code == 0 and lines == expected, f"expected exit 0 and {expected}, got exit {code} and {lines}")


def expect_value(exe, name, args, expected, astype, open_path=VRC_PROJECT):
    """Expects exit code 0 and one result line whose first word, converted with astype, equals expected."""
    code, lines = run(exe, open_path, args)
    try:
        ok = code == 0 and len(lines) == 1 and astype(lines[0].split()[0]) == expected
    except ValueError:
        ok = False
    report(name, ok, f"expected exit 0 and {expected}, got exit {code} and {lines}")


def expect_error(exe, name, args, message, open_path=VRC_PROJECT, not_printed=()):
    """Expects a failing exit code, an output line containing message, and no crash or output line containing any of not_printed."""
    code, lines = run(exe, open_path, args)
    not_printed = list(not_printed) + CRASH_MARKERS
    ok = code != 0 and any(message in line for line in lines) and not any(text in line for text in not_printed for line in lines)
    report(name, ok, f"expected a failing exit code and '{message}' without {list(not_printed)}, got exit {code} and {lines}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", type=pathlib.Path, help="VerseCLR exe to test. Defaults to the first BPVM VerseCLR exe in Engine/Binaries/Win64.")
    exe = parser.parse_args().exe or find_default_exe()
    if exe is None or not exe.is_file():
        print(f"Make sure to build VerseCLR. Looked for: {exe or BINARIES / 'VerseCLR*.exe'}")
        return 1
    print(f"VerseCLR: {exe}")

    for open_path in (VRC_PROJECT, VRC_FILE, SUSPENDS_PROJECT):
        expect_output(exe, f"Build {open_path.name}", ["--buildonly"], [], open_path)
    if Errors:
        # Every check below needs these to build, so running them would only repeat the failure.
        print(f"Tests FAILED: {Errors} build check(s), so the other checks were not run")
        return 1

    # Functions without arguments.
    expect_output(exe, "Test0*", ["--target=Test0*"], ["42 (int)", "42.000000 (float)", "42 (string)", "true (logic)"])
    expect_error(exe, "Test0 (no such function)", ["--target=Test0"], "No verse function to launch has been found: Test0")
    expect_output(exe, "Test1VVoid", ["--target=Test1VVoid"], [])
    expect_value(exe, "TestReturningNegativeOne", ["--target=TestReturningNegativeOne"], -1, int)
    expect_value(exe, "TestReturningNegativeTwo", ["--target=TestReturningNegativeTwo"], -2, int)
    expect_value(exe, "TestReturningMaxInt", ["--target=TestReturningMaxInt"], 9223372036854775807, int)
    expect_value(exe, "TestReturningLargeFloat", ["--target=TestReturningLargeFloat"], 9223372036854775807.0, float)
    expect_output(exe, "TestReturnUknownPrint", ["--target=TestReturnUknownPrint"], ["Return argument type is not supported yet: test_class"])
    for open_path in (VRC_PROJECT, VRC_FILE):
        expect_value(exe, f"--do=Main() in {open_path.name}", ["--do=Main()"], 42, int, open_path)
        expect_value(exe, f"--do=Main in {open_path.name}", ["--do=Main"], 42, int, open_path)
        expect_value(exe, f"Main by default in {open_path.name}", [], 42, int, open_path)
    # Several calls in one --do run in order, each printing its own result.
    expect_output(exe, "--do=Main();Main()", ["--do=Main();Main()"], ["42 (int)", "42 (int)"])
    expect_output(exe, "--do=Test0RInt();Test0RString();Main()", ["--do=Test0RInt();Test0RString();Main()"], ["42 (int)", "42 (string)", "42 (int)"])

    # The BPVM can't pass arguments yet, so any function given arguments must stop with an error.
    for name, args in [
        ("Test1RInt", ["--target=Test1RInt", "--args=1"]),
        ("Test1RFloat", ["--target=Test1RFloat", "--args=2.0"]),
        ("Test1RString", ["--target=Test1RString", '--args="foo"']),
        ("Test1RLogic", ["--target=Test1RLogic", "--args=1"]),
        ("Test1IVoid", ["--target=Test1IVoid", "--args=1"]),
        ("Test1FVoid", ["--target=Test1FVoid", "--args=1.0"]),
        ("Test1SVoid", ["--target=Test1SVoid", '--args="foo"']),
        ("Test2IFInt", ["--target=Test2IFInt", "--args=1,5"]),
        ("Test2ISString", ["--target=Test2ISString", '--args=33,"bar"']),
        ("Test2VSVoid", ["--target=Test2VSVoid", '--args=3,"zz"']),
        ("Test3RString", ["--target=Test3RString", '--args=1,5.6,"bar"']),
        ("Test3RFloat", ["--target=Test3RFloat", '--args=1.6,"bar",33']),
        ("Test3RLogic", ["--target=Test3RLogic", '--args=2.5,3,"zz"']),
        ("Test3RVoid", ["--target=Test3RVoid", '--args=2.3,3.3,"zz"']),
        ("--do=Test2IFInt(1,5)", ["--do=Test2IFInt(1,5)"]),
        ("--do=Test2ISString(33,\"bar\")", ['--do=Test2ISString(33,"bar")']),
        ("--do=Test2VSVoid(3,\"zz\")", ['--do=Test2VSVoid(3,"zz")']),
    ]:
        expect_error(exe, f"{name} with arguments", args, ARGUMENTS_NOT_SUPPORTED)

    # <suspends> functions.
    expect_output(exe, "SuspendsRuns", ["--target=SuspendsRuns"], ["SuspendsRuns started", "SuspendsRuns finished"], SUSPENDS_PROJECT)
    # Each of these must stop before the line its function prints at the end.
    expect_error(exe, "SuspendsNeverCompletes", ["--target=SuspendsNeverCompletes"], "SuspendsNeverCompletes did not complete", SUSPENDS_PROJECT,
                 not_printed=["SuspendsNeverCompletes finished"])
    expect_error(exe, "SuspendsRuntimeError", ["--target=SuspendsRuntimeError"], "Runtime error occurred in SuspendsRuntimeError", SUSPENDS_PROJECT,
                 not_printed=["SuspendsRuntimeError finished"])
    expect_error(exe, "SuspendsWithArgument with arguments", ["--target=SuspendsWithArgument", "--args=3"], ARGUMENTS_NOT_SUPPORTED, SUSPENDS_PROJECT,
                 not_printed=["SuspendsWithArgument ran with"])

    print(f"Tests FAILED: {Errors} check(s)" if Errors else "Tests PASSED")
    return 1 if Errors else 0


if __name__ == "__main__":
    sys.exit(main())
