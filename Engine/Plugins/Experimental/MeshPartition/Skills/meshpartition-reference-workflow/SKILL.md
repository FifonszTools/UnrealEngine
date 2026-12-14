---
name: meshpartition-reference-workflow
description: Build a MeshTerrain to match a concept image, video or other reference - reconstruct the reference first, use matched cameras, grade each pass by measurement, and work with a reviewer's annotations and hand edits.
---

# MeshTerrain reference-driven workflow

Use this when the terrain must match a reference such as a concept still or an orbit video. The shared rules are in the [Mesh Partition skill](../meshpartition/SKILL.md).

## Build order

1. **Reference intake.** Gather the still, any video and frames. Several views of the same place are needed for reconstruction; agree on them with the user before terrain work starts.
2. **Reconstruct the reference** (below) and spawn the reconstruction actors in the level.
3. **Size and [base setup](../meshpartition-base-setup/SKILL.md)**, with scale anchors measured on the reconstruction.
4. **Macro blockout against the reference:** basin, broad valleys, canyon and rims, using Spline modifiers only.
5. **Water:** broad Set valleys, then the water bodies with their bed modifiers.
6. **Meso:** terraces, promontories and cliffs, traced from reference contours.
7. **Micro:** Boolean meshes, sized from the reference.
8. **Road:** trails.
9. **Material, weight channels and derived data.**
10. **Fine remesh, detail passes, lighting and look-dev**, measured from the matched cameras.
11. **Final grading on the saved state after a restart.**

Start rough at each stage, measure, then refine. Do not detail one area before the macro layout matches. Patterns for each stage are in the [modifier stack](../meshpartition-modifier-stack/SKILL.md).

## Reconstruct first

- A multi-view reconstruction of the reference frames gives the camera path, per-frame cameras and a reference heightfield. A feed-forward method is fast; a structure-from-motion solve on more frames gives a better mesh.
- Keep the pipeline generic: one folder and one configuration per reference, with alignment anchors in the configuration and no scene-specific logic.
- Useful outputs to spawn in the level: the still camera, one camera per frame, a vertex-coloured reference surface, a difference surface showing where the reference is higher or lower than the terrain, outlines of elements such as water, and confidence.
- Derive the reference camera from the solve, not by eye. A few degrees of pitch error tints every comparison.
- The difference surface is for the blocking stage. Block Macro splines where it shows a solid offset, rebuild, re-trace and re-compare, and stop when it is neutral. Then move to contours and outlines for detail. Use it only where the reconstruction is reliable.
- Take water shapes from the reconstruction and from the user's traces, not from guesses painted on screenshots.
- A reference heightfield stamped directly onto the terrain is a useful upper bound for how closely modifiers can fit.

## Grading

| Signal | How | Used for |
|---|---|---|
| Shape fit | trace grid minus reference heightfield, inside the reliable region; percentage within 5, 10 and 15 m, and the median | every terrain pass |
| Colour | Lab mean and delta E per region, from the matched cameras | water, lighting, texture sets |
| Look | before/after captures from the same cameras | every look-dev pass |
| Near ground | low captures, where edges, silt, scree and rocks read | material near and far |
| All-round | every camera and every side | an environment rather than a single view |

Fit numbers separate a blockout from fitted work. Record them per pass so regressions are visible. Measurement is described in [verification](../meshpartition-verification/SKILL.md).

## Working with a reviewer

- **Annotated screenshots.** Take a capture from a known camera that frames the same area, register the annotated screenshot to it with the strokes masked out, and project the strokes into world space through that camera.
- **Hand edits as examples.** When the reviewer edits one example in the editor, read its properties and points, measure it against the reference, write down the rule, and apply it by duplicating their actor so every setting is preserved.
- **Scope.** Do what was asked: convert one actor first, ask before converting all, and keep stated exclusions. For large or ambiguous plans, make a read-only proposal first.
- **Do not overwrite the reviewer's work.** Do not regenerate hand-edited splines from the reference without asking. Leave their unsaved edits alone and report them. Record a modifier's properties and points before deleting or replacing it.
- **Open points** go to the reviewer as explicit questions with a recommendation.

## Step notes

Keep one note per step: the request, what changed and why, the calls used, the evidence, and the state left behind, including what is saved and what is disabled. They make restarts, regressions and the final summary tractable.
