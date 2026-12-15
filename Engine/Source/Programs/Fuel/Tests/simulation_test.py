"""Checks Fuel's composable fixed-dt play-world simulation primitives (CreatePlayWorld / TickWorld / DestroyPlayWorld).

Run it with a normal Python 3, not the engine's; it boots the host with itself as the script and reports the checks:
    python simulation_test.py                                   the monolithic Fuel.exe
    python simulation_test.py --exe <Engine>/Binaries/Win64/UnrealEditor-Cmd.exe    the editor with -fuel
Exit code 0 = every check passed, 1 = a check failed or the host died, 2 = usage or setup error.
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

def run_checks(out_path):
    results = {"complete": False, "checks": []}
    state = {}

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
            unreal.log_warning(f"simulation_test: {name} failed\n{traceback.format_exc()}")
        write()
        return entry["status"] == "pass"

    def require(condition, message):
        if not condition:
            raise AssertionError(message)

    toolset = unreal.FuelHostToolset
    editor_sub = unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem)
    actors = unreal.get_editor_subsystem(unreal.EditorActorSubsystem)

    def ensure_rendering():
        result = toolset.ensure_rendering()
        require(result.rendering_available, f"ensure_rendering failed: {result.error}")
        return {"ms": round(result.duration_ms, 1)}

    def setup_editor_world():
        require(unreal.get_editor_subsystem(unreal.LevelEditorSubsystem).load_level("/Engine/Maps/Entry"), "load_level failed")
        editor_world = editor_sub.get_editor_world()
        require(editor_world is not None, "no editor world")
        error = toolset.prepare_world_for_rendering(editor_world)
        require(not error, f"prepare_world_for_rendering failed: {error}")

        niagara_asset = unreal.load_asset("/Niagara/DefaultAssets/Templates/Systems/DirectionalBurst.DirectionalBurst")
        require(niagara_asset is not None, "failed to load DirectionalBurst Niagara system")

        niagara_actor = actors.spawn_actor_from_class(unreal.NiagaraActor, unreal.Vector(0, 0, 100), unreal.Rotator(0, 0, 0))
        require(niagara_actor is not None, "failed to spawn NiagaraActor")
        niagara_comp = niagara_actor.niagara_component
        niagara_comp.set_asset(niagara_asset)
        niagara_comp.set_editor_property("auto_activate", True)

        light = actors.spawn_actor_from_class(unreal.PointLight, unreal.Vector(-100, 0, 200))
        light.point_light_component.set_intensity(50000.0)

        camera = actors.spawn_actor_from_class(unreal.SceneCapture2D, unreal.Vector(-300, 0, 100), unreal.Rotator(0, 0, 0))
        require(camera is not None, "failed to spawn SceneCapture2D")
        comp = camera.capture_component2d
        comp.set_editor_property("capture_source", unreal.SceneCaptureSource.SCS_FINAL_COLOR_LDR)
        comp.set_editor_property("capture_every_frame", True)
        comp.set_editor_property("capture_on_movement", False)

        state["editor_world"] = editor_world
        state["editor_camera"] = camera
        return True

    def create_play_world():
        editor_world = state["editor_world"]
        res = toolset.create_play_world()
        require(not res.error, f"create_play_world failed: {res.error}")
        play_world = res.play_world
        require(play_world is not None, "create_play_world returned None")
        require(play_world != editor_world, "play_world must be distinct from editor_world")

        game_world = editor_sub.get_game_world()
        require(game_world == play_world, f"get_game_world() returned {game_world}, expected {play_world}")

        play_captures = unreal.GameplayStatics.get_all_actors_of_class(play_world, unreal.SceneCapture2D)
        require(len(play_captures) >= 1, "duplicated SceneCapture2D not found in play_world")
        play_camera = play_captures[0]

        target = unreal.RenderingLibrary.create_render_target2d(
            play_world, 128, 128, unreal.TextureRenderTargetFormat.RTF_RGBA8, unreal.LinearColor(1, 0, 1, 1)
        )
        require(target is not None, "create_render_target2d returned None")
        play_camera.capture_component2d.set_editor_property("texture_target", target)

        state["play_world"] = play_world
        state["target"] = target
        return play_world.get_name()

    def tick_and_verify_motion():
        play_world = state["play_world"]
        target = state["target"]
        dt = 1.0 / 30.0

        error = toolset.tick_world(play_world, dt, 2)
        require(not error, f"tick_world (early) failed: {error}")
        early_pixels = unreal.RenderingLibrary.read_render_target(play_world, target)
        require(len(early_pixels) == 128 * 128, f"read back {len(early_pixels)} pixels")
        magenta = sum(1 for p in early_pixels if p.r > 250 and p.g < 5 and p.b > 250)
        require(magenta == 0, f"{magenta} of {len(early_pixels)} pixels still have clear magenta")

        error = toolset.tick_world(play_world, dt, 15)
        require(not error, f"tick_world (later) failed: {error}")
        later_pixels = unreal.RenderingLibrary.read_render_target(play_world, target)
        changed = sum(
            1 for a, b in zip(early_pixels, later_pixels)
            if abs(a.r - b.r) + abs(a.g - b.g) + abs(a.b - b.b) > 6
        )
        unreal.log(f"simulation_test: {changed} of {len(early_pixels)} pixels changed between frame 2 and frame 17")
        require(changed > 20, f"expected Niagara particle motion across frames, but only {changed} pixels changed")
        return {"changed_pixels": changed}

    def destroy_play_world():
        play_world = state["play_world"]
        editor_world = state["editor_world"]

        error = toolset.destroy_play_world(play_world)
        require(not error, f"destroy_play_world failed: {error}")
        require(editor_sub.get_game_world() is None, "get_game_world() should be None after destroy_play_world")
        require(editor_sub.get_editor_world() == editor_world, "editor_world changed after destroy_play_world")

        second_error = toolset.destroy_play_world(play_world)
        require(bool(second_error), "expected error when destroying an already-destroyed play world")
        return True

    def reject_editor_world_tick():
        editor_world = state["editor_world"]
        error = toolset.tick_world(editor_world, 1.0 / 30.0, 1)
        require(bool(error), "expected tick_world(editor_world) to return an error")
        return True

    def tiled_orthographic_capture():
        # A 2x2 tiled orthographic capture renders one tile per frame (TileID 0, 1, 2, 3) into the 4 quadrants
        # of the RT without clearing between frames. If TickWorld double-advances TileID (0 -> 2 -> 0 -> 2),
        # odd tiles (1 and 3) are never written and their quadrants remain clear magenta even after 4 frames.
        tiled_cam = actors.spawn_actor_from_class(unreal.SceneCapture2D, unreal.Vector(-300, 0, 100), unreal.Rotator(0, 0, 0))
        require(tiled_cam is not None, "failed to spawn tiled SceneCapture2D")
        try:
            comp = tiled_cam.capture_component2d
            comp.set_editor_property("projection_type", unreal.CameraProjectionMode.ORTHOGRAPHIC)
            comp.set_editor_property("ortho_width", 600.0)
            comp.set_editor_property("capture_source", unreal.SceneCaptureSource.SCS_BASE_COLOR)
            comp.set_editor_property("enable_orthographic_tiling", True)
            comp.set_editor_property("num_x_tiles", 2)
            comp.set_editor_property("num_y_tiles", 2)
            comp.set_editor_property("capture_every_frame", True)
            comp.set_editor_property("capture_on_movement", False)

            res = toolset.create_play_world()
            require(not res.error and res.play_world is not None, f"create_play_world (tiled) failed: {res.error}")
            play_world = res.play_world
            require(editor_sub.get_game_world() == play_world, "get_game_world() should find recycled PIEInstance 0 play world")
            try:
                play_captures = unreal.GameplayStatics.get_all_actors_of_class(play_world, unreal.SceneCapture2D)
                tiled_play_cams = [c for c in play_captures if c.capture_component2d.get_editor_property("enable_orthographic_tiling")]
                require(len(tiled_play_cams) == 1, f"expected 1 tiled SceneCapture2D in play_world, found {len(tiled_play_cams)}")

                target = unreal.RenderingLibrary.create_render_target2d(
                    play_world, 64, 64, unreal.TextureRenderTargetFormat.RTF_RGBA8, unreal.LinearColor(1, 0, 1, 1)
                )
                require(target is not None, "create_render_target2d returned None")
                tiled_play_cams[0].capture_component2d.set_editor_property("texture_target", target)

                def is_magenta(px):
                    return px.r > 250 and px.g < 5 and px.b > 250

                # Sample the center of each of the 4 quadrants: SceneCaptureRendering divides CaptureSize
                # by (NumXTiles, NumYTiles) before resizing the RHI resource, so the 64x64 RT's RHI surface
                # is 32x32 here (four 16x16 quadrants).
                quadrants = [(8, 8), (24, 8), (8, 24), (24, 24)]

                err = toolset.tick_world(play_world, 1.0 / 30.0, 1)
                require(not err, f"tick_world (tiled frame 1) failed: {err}")
                written_after_1 = sum(
                    0 if is_magenta(unreal.RenderingLibrary.read_render_target_pixel(play_world, target, x, y)) else 1
                    for x, y in quadrants
                )
                require(written_after_1 == 1, f"expected 1 quadrant written after 1 frame, got {written_after_1}")

                err = toolset.tick_world(play_world, 1.0 / 30.0, 3)
                require(not err, f"tick_world (tiled frames 2-4) failed: {err}")
                written_after_4 = sum(
                    0 if is_magenta(unreal.RenderingLibrary.read_render_target_pixel(play_world, target, x, y)) else 1
                    for x, y in quadrants
                )
                require(written_after_4 == 4, f"expected all 4 quadrants written after 4 frames, got {written_after_4} (TileID skipped tiles)")
                return {"after_1": written_after_1, "after_4": written_after_4}
            finally:
                destroy_err = toolset.destroy_play_world(play_world)
                require(not destroy_err, f"destroy_play_world (tiled) failed: {destroy_err}")
        finally:
            actors.destroy_actor(tiled_cam)

    def simultaneous_play_worlds_and_shutdown():
        actors.destroy_actor(state["editor_camera"])

        res_a = toolset.create_play_world()
        require(not res_a.error and res_a.play_world is not None, f"play_world A failed: {res_a.error}")
        res_b = toolset.create_play_world()
        require(not res_b.error and res_b.play_world is not None, f"play_world B failed: {res_b.error}")
        require(res_a.play_world != res_b.play_world, "simultaneous play worlds must be distinct")

        error_a = toolset.tick_world(res_a.play_world, 1.0 / 30.0, 3)
        require(not error_a, f"tick_world(A) failed: {error_a}")
        error_b = toolset.tick_world(res_b.play_world, 1.0 / 30.0, 3)
        require(not error_b, f"tick_world(B) failed: {error_b}")

        destroy_a = toolset.destroy_play_world(res_a.play_world)
        require(not destroy_a, f"destroy_play_world(A) failed: {destroy_a}")
        # Leave play_world B alive so UFuelMinimalEngine::PreExit -> PlayWorlds.Shutdown() cleans it up at exit.
        # Record its path so the driver can verify the shutdown log line.
        results["shutdown_world"] = res_b.play_world.get_path_name()
        return results["shutdown_world"]

    check("sim.ensure_rendering", ensure_rendering) \
        and check("sim.setup_editor_world", setup_editor_world) \
        and check("sim.reject_editor_world_tick", reject_editor_world_tick) \
        and check("sim.create_play_world", create_play_world) \
        and check("sim.tick_and_verify_motion", tick_and_verify_motion) \
        and check("sim.destroy_play_world", destroy_play_world) \
        and check("sim.tiled_orthographic_capture", tiled_orthographic_capture) \
        and check("sim.simultaneous_play_worlds_and_shutdown", simultaneous_play_worlds_and_shutdown)

    results["complete"] = True
    write()
    failed = [c["name"] for c in results["checks"] if c["status"] != "pass"]
    unreal.log(f"simulation_test: {len(results['checks'])} checks, {len(failed)} failed: {failed}")


# --- Driver -----------------------------------------------------------------------------------------------------

def drive():
    import argparse
    import shutil
    import subprocess
    import tempfile

    tests_dir = os.path.dirname(os.path.abspath(__file__))
    engine_dir = os.path.normpath(os.path.join(tests_dir, "..", "..", "..", ".."))
    parser = argparse.ArgumentParser(description="Check Fuel's composable fixed-dt play-world simulation.")
    parser.add_argument("--exe", default=os.path.join(engine_dir, "Binaries", "Win64", "Fuel.exe"))
    parser.add_argument("--out", help="directory for the project, log and results (default: a new temporary one)")
    parser.add_argument("--timeout", type=int, default=900, help="seconds")
    parser.add_argument("--extra", nargs=argparse.REMAINDER, default=[], help="extra arguments for the host")
    args = parser.parse_args()
    if not os.path.exists(args.exe):
        print(f"no such executable: {args.exe}")
        return 2

    def fwd(path):
        return os.path.abspath(path).replace("\\", "/")

    out = args.out or tempfile.mkdtemp(prefix="fuel_sim_")
    project = os.path.join(out, "Project")
    results_path = os.path.join(out, "results.json")
    log_path = os.path.join(out, "run.log")
    uproject_path = os.path.join(project, "SimTest.uproject")
    sentinel_description = "Fuel simulation_test scratch project"
    if os.path.exists(project):
        is_our_project = False
        if os.path.isfile(uproject_path):
            try:
                with open(uproject_path, encoding="utf-8") as f:
                    data = json.load(f)
                is_our_project = isinstance(data, dict) and data.get("Description") == sentinel_description
            except (OSError, ValueError):
                is_our_project = False
        if not is_our_project:
            print(f"{project} exists and isn't this test's project; pick another --out")
            return 2
    try:
        shutil.rmtree(project, ignore_errors=True)
        os.makedirs(os.path.join(project, "Content"))
        with open(uproject_path, "w", encoding="utf-8") as f:
            json.dump({
                "FileVersion": 3,
                "EngineAssociation": "",
                "Category": "",
                "Description": sentinel_description,
                "Plugins": [{"Name": "Niagara", "Enabled": True}],
            }, f)
        if os.path.exists(results_path):
            os.remove(results_path)
    except OSError as e:
        print(f"can't set up {out}: {e}")
        return 2

    host_args = [f"-projectdir={fwd(project)}/"]
    if os.path.basename(args.exe).lower().startswith("unrealeditor"):
        host_args = [fwd(os.path.join(project, "SimTest.uproject")), "-fuel"]
    command = [args.exe] + host_args + ["-run=PythonScript", f"-Script={fwd(__file__)}", f"-abslog={fwd(log_path)}",
               "-unattended", "-nosplash", "-nopause", "-stdout"] + args.extra
    env = dict(os.environ, FUEL_SIM_OUT=results_path)
    try:
        exit_code = subprocess.run(command, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=args.timeout).returncode
    except subprocess.TimeoutExpired:
        exit_code = "timeout"

    results = {"complete": False, "checks": []}
    if os.path.exists(results_path):
        try:
            with open(results_path, encoding="utf-8") as f:
                results = json.load(f)
        except ValueError as e:
            print(f"unreadable results in {results_path}: {e}")
    shutdown_world = results.get("shutdown_world")
    if shutdown_world:
        expected_line = f"Destroyed play world {shutdown_world}"
        found_shutdown = False
        if os.path.exists(log_path):
            with open(log_path, encoding="utf-8", errors="replace") as f:
                found_shutdown = expected_line in f.read()
        results["checks"].append({
            "name": "sim.pre_exit_shutdown_log",
            "status": "pass" if found_shutdown else "fail",
            "value": expected_line if found_shutdown else f"missing log line: {expected_line}",
        })
    for entry in results["checks"]:
        print(f"  {entry['status']:5} {entry['name']}: {entry['value']}")
    print(f"exit {exit_code}, {'complete' if results['complete'] else 'INCOMPLETE'}, log {log_path}")
    passed = results["complete"] and all(c["status"] == "pass" for c in results["checks"])
    return 0 if passed and exit_code == 0 else 1


if unreal:
    run_checks(os.environ.get("FUEL_SIM_OUT", ""))
elif __name__ == "__main__":
    sys.exit(drive())
