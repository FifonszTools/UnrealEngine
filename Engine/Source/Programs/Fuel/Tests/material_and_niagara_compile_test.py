"""Checks that Fuel compiles materials and Niagara systems on demand from a cold boot (without prior EnsureRendering).

Run it with a normal Python 3, not the engine's; it boots the host with itself as the script and reports the checks:
    python material_and_niagara_compile_test.py                                   the monolithic Fuel.exe
    python material_and_niagara_compile_test.py --exe <Engine>/Binaries/Win64/UnrealEditor-Cmd.exe    the editor with -fuel
Exit code 0 = every check passed, 1 = a check failed or the host died, 2 = usage or setup error.

Runs two independent cold-boot sub-sessions (material, then niagara) so neither can rely on the other having
already brought rendering up.
"""

import json
import os
import sys
import traceback

try:
    import unreal
except ImportError:
    unreal = None


# --- In the host ------------------------------------------------------------------------------------------------

def run_checks(mode, out_path):
    results = {"mode": mode, "complete": False, "checks": []}

    def write():
        if out_path:
            temp_path = out_path + ".tmp"
            with open(temp_path, "w", encoding="utf-8") as f:
                json.dump(results, f, indent=1)
            os.replace(temp_path, out_path)

    def check(name, fn):
        entry = {"name": name}
        results["checks"].append(entry)
        try:
            entry["value"] = fn()
            entry["status"] = "pass"
        except Exception as e:
            entry["status"] = "fail"
            entry["value"] = f"{type(e).__name__}: {e}"
            unreal.log_warning(f"material_and_niagara_compile_test: {name} failed\n{traceback.format_exc()}")
        write()
        return entry["status"] == "pass"

    def require(condition, message):
        if not condition:
            raise AssertionError(message)

    state = {}

    if mode == "material":
        def create_material():
            tools = unreal.AssetToolsHelpers.get_asset_tools()
            mat = tools.create_asset("M_CompileTest", "/Game", unreal.Material, unreal.MaterialFactoryNew())
            require(mat is not None, "create_asset(Material) returned None")
            state["mat"] = mat
            return mat.get_path_name()

        def recompile_valid():
            mat = state["mat"]
            errors = list(unreal.MaterialEditingLibrary.recompile_material(mat))
            require(len(errors) == 0, f"expected clean compile, got errors: {errors}")
            return {"errors": len(errors)}

        def recompile_catches_hlsl_error():
            mat = state["mat"]
            custom = unreal.MaterialEditingLibrary.create_material_expression(
                mat, unreal.MaterialExpressionCustom, -300, 0
            )
            require(custom is not None, "create_material_expression(Custom) returned None")
            custom.set_editor_property("code", "this_is_not_valid_hlsl(;;;")
            connected = unreal.MaterialEditingLibrary.connect_material_property(
                custom, "", unreal.MaterialProperty.MP_BASE_COLOR
            )
            require(connected, "failed to connect Custom expression to MP_BASE_COLOR")
            errors = list(unreal.MaterialEditingLibrary.recompile_material(mat))
            require(len(errors) > 0, "expected HLSL compile error from invalid Custom node, got 0 errors")
            return {"errors": len(errors), "first": str(errors[0])[:160]}

        check("material.create", create_material) \
            and check("material.recompile_valid", recompile_valid) \
            and check("material.recompile_catches_hlsl_error", recompile_catches_hlsl_error)

    elif mode == "niagara":
        def create_and_compile_niagara():
            tools = unreal.AssetToolsHelpers.get_asset_tools()
            factory = unreal.NiagaraSystemFactoryNew()
            sys_asset = tools.create_asset("NS_CompileTest", "/Game", unreal.NiagaraSystem, factory)
            require(sys_asset is not None, "create_asset(NiagaraSystem) returned None")
            # Saving invokes UNiagaraSystem::PreSave -> WaitForCompilationComplete(), ensuring the compile finishes.
            saved = unreal.EditorAssetLibrary.save_loaded_asset(sys_asset, only_if_is_dirty=False)
            require(saved, "save_loaded_asset(NS_CompileTest) returned False")
            state["sys"] = sys_asset
            return sys_asset.get_path_name()

        check("niagara.create_and_compile", create_and_compile_niagara)

    else:
        raise ValueError(f"unknown mode: {mode}")

    results["complete"] = True
    write()
    failed = [c["name"] for c in results["checks"] if c["status"] != "pass"]
    unreal.log(f"material_and_niagara_compile_test ({mode}): {len(results['checks'])} checks, {len(failed)} failed: {failed}")


# --- Driver -----------------------------------------------------------------------------------------------------

def run_submode(mode, exe, out, timeout, extra):
    import shutil
    import subprocess

    def fwd(path):
        return os.path.abspath(path).replace("\\", "/")

    sub_out = os.path.abspath(os.path.join(out, mode))
    project = os.path.join(sub_out, "Project")
    results_path = os.path.join(sub_out, "results.json")
    log_path = os.path.join(sub_out, "run.log")
    uproject_path = os.path.join(project, "CompileTest.uproject")
    sentinel = "Fuel material_and_niagara_compile_test scratch project"

    if os.path.exists(project):
        is_ours = False
        if os.path.isfile(uproject_path):
            try:
                with open(uproject_path, encoding="utf-8") as f:
                    data = json.load(f)
                is_ours = isinstance(data, dict) and data.get("Description") == sentinel
            except (OSError, ValueError):
                is_ours = False
        if not is_ours:
            print(f"{project} exists and isn't this test's project; pick another --out")
            return 2

    os.makedirs(sub_out, exist_ok=True)
    shutil.rmtree(project, ignore_errors=True)
    os.makedirs(os.path.join(project, "Content"))
    with open(uproject_path, "w", encoding="utf-8") as f:
        json.dump({
            "FileVersion": 3,
            "EngineAssociation": "",
            "Category": "",
            "Description": sentinel,
            "Plugins": [{"Name": "Niagara", "Enabled": True}],
        }, f)
    if os.path.exists(results_path):
        os.remove(results_path)

    host_args = [f"-projectdir={fwd(project)}/"]
    if os.path.basename(exe).lower().startswith("unrealeditor"):
        host_args = [fwd(uproject_path), "-fuel"]
    command = [
        exe, *host_args,
        "-run=PythonScript", f"-Script={fwd(__file__)}",
        f"-abslog={fwd(log_path)}",
        "-unattended", "-nosplash", "-nopause", "-stdout",
        *extra,
    ]
    env = dict(os.environ, FUEL_COMPILE_MODE=mode, FUEL_COMPILE_OUT=results_path)
    try:
        exit_code = subprocess.run(
            command, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=timeout
        ).returncode
    except subprocess.TimeoutExpired:
        exit_code = "timeout"

    results = {"mode": mode, "complete": False, "checks": []}
    if os.path.exists(results_path):
        try:
            with open(results_path, encoding="utf-8") as f:
                results = json.load(f)
        except ValueError as e:
            print(f"unreadable results in {results_path}: {e}")

    log_text = ""
    if os.path.exists(log_path):
        with open(log_path, encoding="utf-8", errors="replace") as f:
            log_text = f.read()

    if mode == "niagara":
        cant_compile_msg = "Can't compile Niagara"
        hit_cant_compile = cant_compile_msg in log_text
        niagara_errors = [
            line.strip() for line in log_text.splitlines()
            if "LogNiagaraEditor: Error:" in line or "LogNiagaraCompiler: Error:" in line
        ]
        results["checks"].append({
            "name": "niagara.compile_errors_absent",
            "status": "fail" if (hit_cant_compile or niagara_errors) else "pass",
            "value": (
                f"found '{cant_compile_msg}' in log" if hit_cant_compile
                else f"found {len(niagara_errors)} Niagara compile errors: {niagara_errors[0][:160]}" if niagara_errors
                else "no Niagara compile errors in log"
            ),
        })
    elif mode == "material":
        cannot_compile_msg = "Cannot compile material"
        hit_cannot_compile = cannot_compile_msg in log_text
        results["checks"].append({
            "name": "material.no_renderer_error_absent",
            "status": "fail" if hit_cannot_compile else "pass",
            "value": f"found '{cannot_compile_msg}' in log" if hit_cannot_compile else "no missing-renderer error in log",
        })

    bringup_ok = "Rendering bring-up: done" in log_text
    results["checks"].append({
        "name": f"{mode}.on_demand_rendering_bringup",
        "status": "pass" if bringup_ok else "fail",
        "value": "on-demand rendering bring-up ran" if bringup_ok else "missing 'Rendering bring-up: done' in log",
    })

    hit_crash = "=== Critical error: ===" in log_text
    if hit_crash:
        results["checks"].append({
            "name": f"{mode}.no_crash",
            "status": "fail",
            "value": "found '=== Critical error: ===' in log",
        })

    print(f"[{mode}]")
    for entry in results["checks"]:
        print(f"  {entry['status']:5} {entry['name']}: {entry['value']}")
    print(f"  exit {exit_code}, {'complete' if results['complete'] else 'INCOMPLETE'}, log {log_path}")
    passed = results["complete"] and all(c["status"] == "pass" for c in results["checks"])
    return 0 if passed and exit_code == 0 else 1


def drive():
    import argparse
    import tempfile

    tests_dir = os.path.dirname(os.path.abspath(__file__))
    engine_dir = os.path.normpath(os.path.join(tests_dir, "..", "..", "..", ".."))
    parser = argparse.ArgumentParser(description="Check Fuel's on-demand Material and Niagara compilation.")
    parser.add_argument("--exe", default=os.path.join(engine_dir, "Binaries", "Win64", "Fuel.exe"))
    parser.add_argument("--mode", choices=["all", "material", "niagara"], default="all")
    parser.add_argument("--out", help="directory for the scratch projects, logs and results (default: a new temporary one)")
    parser.add_argument("--timeout", type=int, default=600, help="seconds per sub-run")
    parser.add_argument("--extra", nargs=argparse.REMAINDER, default=[], help="extra arguments for the host")
    args = parser.parse_args()
    if not os.path.exists(args.exe):
        print(f"no such executable: {args.exe}")
        return 2

    out = args.out or tempfile.mkdtemp(prefix="fuel_compile_")
    modes = ["material", "niagara"] if args.mode == "all" else [args.mode]
    rc = 0
    for mode in modes:
        sub_rc = run_submode(mode, args.exe, out, args.timeout, args.extra)
        if sub_rc == 2:
            rc = 2
        elif sub_rc != 0 and rc == 0:
            rc = sub_rc
    return rc


if unreal:
    run_checks(os.environ.get("FUEL_COMPILE_MODE", "material"), os.environ.get("FUEL_COMPILE_OUT", ""))
elif __name__ == "__main__":
    sys.exit(drive())
