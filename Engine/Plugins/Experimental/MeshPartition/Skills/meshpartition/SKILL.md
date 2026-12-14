---
name: meshpartition
description: Guide MeshTerrain (Mesh Partition) terrain work - choosing MeshTerrain or Landscape, base setup and sizing, the Mesh Partition Definition, weight channels, modifier priority layers, how Spline, Remesh, Boolean and Water modifiers stack, verification of silent failures, and building a terrain from a reference.
---

# Mesh Partition (MeshTerrain)

MeshTerrain is the terrain built by the Mesh Partition plugin. A Mesh Partition is a mesh terrain split into sections. A stack of non-destructive modifiers is re-applied to a base mesh on every rebuild. The stock modifiers are Spline, Remesh, Boolean and the Water body modifiers.

It is a separate technology from the Landscape actor, with different data, tools and failure modes. Do not carry heightfield habits over: there is no vertex grid, no painted layers, no Z scale and no sculpt-first workflow. Choose it when the terrain needs vertical faces, overhangs, arches, mesh booleans or a fully procedural, non-destructive stack. If a request only says "terrain", confirm which technology is intended. These skills do not cover Landscape-actor terrain.

Identify the target level, Mesh Partition actor and Mesh Partition Definition (MPD), then select the relevant area.

- [Base setup](../meshpartition-base-setup/SKILL.md): conventions, sizing, creating the Mesh Partition, project-owned MPD, material, weight channels, transformer pipelines, priority layers and the first density remesh.
- [Modifier stack](../meshpartition-modifier-stack/SKILL.md): ordering, blend modes, closed and open spline patterns, Remesh, Boolean, Water bodies, custom Blueprint tools and derived data. Read this before planning or reviewing a stack.
- [Verification](../meshpartition-verification/SKILL.md): the verify loop, saving, the silent-failure table and rebuild cost. Read this when a modifier "does nothing" or before reporting a result.
- [Reference workflow](../meshpartition-reference-workflow/SKILL.md): building a terrain to match a concept or reference, with matched cameras and measured grading.

## Related skills in other plugins

Scattering on the terrain is covered by the PCG plugin, not here. These skills produce the terrain, its sections and its weight channels; the PCG recipes consume them and do not rebuild terrain, author channels or change materials and modifiers.

- Runtime grass on MeshTerrain: PCG skill `pcg-meshterrain-grass-setup`, [MeshTerrain grass setup](../../../../PCG/Skills/pcg-meshterrain-grass-setup/SKILL.md).
- Checking an existing grass setup: PCG skill `pcg-meshterrain-grass-validation`, [MeshTerrain grass validation](../../../../PCG/Skills/pcg-meshterrain-grass-validation/SKILL.md).

When grass is planned, decide the grass mask channel and its producer here first. A channel declared in the MPD but written by no enabled modifier samples as zero, and the grass recipe then reports an empty region. Do not change section size or split settings only to suit a PCG grid; the PCG recipe reads the terrain's settings and adapts to them.

## Working rules

1. **Reference before terrain.** When there is a reference, reconstruct it (matched cameras and a reference heightfield) before placing modifiers. Blockouts made by eye are usually redone.
2. **Measure, do not eyeball.** Grade each pass with a trace grid compared against target heights, and take before/after captures from the same fixed cameras.
3. **Size from the reference.** Derive scale from anchors of known size and measure features rather than guessing them.
4. **Build an environment, not one view.** Check from every side, not only the main camera.
5. **Coarse base, density where it counts.** Use a coarse base mesh and add density with Remesh modifiers only where the camera goes or only on the slopes that need it.
6. **Shape big to small through a layered stack.** Give each modifier one job.
7. **Know a modifier's semantics before tuning numbers.** Most wrong shapes come from misreading how a closed spline meshes its interior, not from bad values.
8. **Reuse one working tool.** A custom tool is a generic Blueprint that drives stock modifiers, with values set per instance and distances in cm.
9. **Derived data stays live.** Slope, flow, wetness and similar data go into MPD weight channels or world-space data that regenerates when the terrain changes. Avoid offline bakes and per-vertex writes that go stale when vertices move.
10. **Every exposed parameter must do something.** A material control fed by a channel that no modifier writes is dead.
11. **Iterate fast.** Disable slow modifiers while shaping, re-enable them for one full rebuild at the end, and say in the report that they were off.
12. **Trust the saved state, not the preview.** Most failures are silent.
13. **Stay within the requested scope.** Convert one actor before converting all, and do not regenerate actors the user edited by hand without asking.

## The stack in one table

Layers apply in the order of the MPD's priority list. Within a layer, the lower sub-priority applies first. The later layer, or the higher sub-priority, wins where modifiers overlap.

| Layer | What goes there | Typical blend |
|---|---|---|
| Macro | density remesh (sub-priority 0), basins, broad valleys round water, canyons, big rims | Set |
| Water | water body modifiers: precise beds and shorelines | (water body) |
| Meso | terraces, promontories, cliffs that must see the beds already carved | Max |
| Micro | Boolean meshes (arches, stones, rock formations), mid-scale detail | Union |
| Road | trails (open splines) plus a soil weight | Set |
| Manual | hand sculpt passes | |
| PostProcess | passes that must see the final shape: slope-masked fine remesh, weight analysis last | |

Build in that order, then material and data, then detail and look-dev.

## When a modifier "does nothing"

Check these in order before touching geometry. Details are in [verification](../meshpartition-verification/SKILL.md).

`affected_mega_mesh` empty (always the case for modifiers spawned from Python) -> `max_z_distance` too small -> `is_disabled` -> a later Set overwriting it -> the Remesh box does not contain the terrain -> traced before the preview rebuilt -> stale viewport capture -> wrong editor instance. After a restart: edits made without `modify()` were never saved.

## General practice

Prefer Python and the editor tools in the user's open editor, and read live tool schemas and reflected docstrings rather than guessing property names. Property names, defaults and limits quoted in these skills were observed on one engine version; read them back on the current build before relying on them.

Keep changes within the requested scope. A request to review a stack does not authorize persistent edits. Follow the project's source-control workflow: check out edited assets, add new assets and external actor packages to the task changelist, preserve unrelated pending changes and leave the result unsubmitted.
