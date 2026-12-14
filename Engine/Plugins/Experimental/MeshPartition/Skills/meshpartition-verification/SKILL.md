---
name: meshpartition-verification
description: Verify MeshTerrain edits and diagnose silent failures - the verify loop, saving external actor packages, a symptom/cause/fix table for modifiers that do nothing, and rebuild cost.
---

# MeshTerrain verification and silent failures

Most MeshTerrain failures are silent. There is no error; the terrain does not change, or the preview changes but the save does not. Check these before trusting a result. The shared rules are in the [Mesh Partition skill](../meshpartition/SKILL.md).

## The verify loop

Run this after every edit.

1. **Wait for the preview rebuild**, typically 12 to 16 s after an edit. `IsModifierPreviewBuildPending` can return false while a build is running, so do not rely on it alone. Traces taken earlier hit the old collision. Return control to the editor between queries rather than sleeping on the editor thread.
2. **Trace instead of looking.** Trace a grid over the edited area, 4 m or 2 m in hero areas. Compare with the target heights and report the percentage of cells within tolerance and the median error.
   - Traces hit preview section actors, which `get_all_level_actors` does not return. Identify the terrain from the hit actor.
   - Ignore helpers in traces: reference meshes, cameras, Boolean props and water bodies.
   - Keep a pre-edit height grid when things will be re-placed, because later traces hit the new geometry.
3. **Look through the real viewport.** Set the level viewport camera and take a high-resolution screenshot. Tool-based viewport captures can show a stale Mesh Partition preview, which looks exactly like a failed modifier. Compare at equal field of view.
4. **Save, then confirm the save happened** (below).
5. **After an editor restart, re-trace a few known heights** before trusting the stack.

A selected Mesh Partition modifier pauses the static preview pipeline (`MegaMesh.Preview.PauseTransformerPipeline`). Deselect before measuring triangle counts or judging the final look.

## Saving

Levels using external actors store each modifier actor in its own package.

- Python setters such as `set_actor_location`, `set_spline_points` and many `set_editor_property` calls do not call `Modify()`. The preview rebuilds and traces agree, but the external actor package is never dirtied and the edit is lost at restart.
- Call `actor.modify()`, `component.modify()` and `spline.modify()` before editing.
- After the edit, `unreal.EditorLoadingAndSavingUtils.get_dirty_map_packages()` must list the touched actors.
- Save with `save_dirty_packages(True, True)` and confirm that the files under `Content/__ExternalActors__/<level path>/` changed.
- Components added from Python with `SubobjectDataSubsystem.add_new_subobject` can be missing after a restart. Confirm them in the saved package.
- Other people may have the same level open. Save only what you changed and report anything that was already dirty.

## Silent-failure table

| Symptom | Cause | Fix |
|---|---|---|
| A new modifier builds nothing | `affected_mega_mesh` is empty: it is instance-only, so it is never in a Blueprint template or a property copy | `bp_set_affected_mega_mesh(mp)`, then trace |
| A spline modifier does nothing over part or all of its area | `max_z_distance` is too small, so terrain further from the spline Z is skipped | set 50000 cm |
| A modifier's effect is gone | a later layer or a higher-priority Set overwrites it | compare layer and sub-priority with its neighbours |
| The Remesh box does not densify part of the terrain | triangles not fully inside the box are skipped | extend the box Z to the full height range |
| The masked remesh did the whole box | no enabled modifier declares the mask channel, so the threshold is skipped | keep the mask writer enabled |
| A Python transform or scale edit changed nothing | no rebuild was triggered | toggle `is_disabled` on and off |
| A Blueprint instance override reverted | the construction script re-ran over an un-notified edit | `set_editor_property(..., PropertyAccessChangeNotifyMode.ALWAYS)` after `modify()` |
| A reimported mesh is not used by a Boolean | the Boolean modifier holds its own mesh copy | `bp_set_static_mesh` on each Boolean |
| A renamed spline component disconnected the modifier | the modifier stores the spline by component name | call `bp_set_spline_component` again |
| Edits are fine until restart, then gone | `Modify()` was never called | see Saving |
| A capture shows the old terrain | stale tool capture | screenshot through the level viewport |
| Derived data is wrong after edits | per-vertex data keyed on old vertex positions, or an offline bake | regenerate from live, world-space data |
| A weight channel samples as zero downstream, for example in PCG grass | the channel is declared in the MPD but no enabled modifier writes it | enable or add the producer, then rebuild |
| Calls succeed but the wrong level changes | another editor instance received them | assert project and world before editing |

When a modifier does nothing, compare its properties against a working modifier first: `affected_mega_mesh`, `max_z_distance`, `is_disabled`, `type`, `priority` and `blend_mode`. Only then look at winding, point types, falloff or geometry.

## Rebuild cost and iteration

- With a fine remesh or a heavy detail pass enabled, the whole terrain can fall into one preview section, and each edit restarts a rebuild that can take many minutes.
- While shaping, set `is_disabled` on the slow modifiers. Record their previous state, re-enable them at the end and verify one full rebuild.
- When several agents work in parallel, one coordinator owns these toggles.
- Say in the report when slow modifiers were off, because faces look smoother without them.

## Grade the saved state

The final check is the saved state after a restart: reopen the level, re-trace and re-capture. A live preview that was never saved passes every in-session check. Report what was verified separately from what was not.
