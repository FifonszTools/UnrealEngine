---
name: meshpartition-modifier-stack
description: Plan or review a MeshTerrain modifier stack - layer ordering, blend modes, closed and open spline patterns, Remesh, Boolean, Water bodies, custom Blueprint tools and derived weight data.
---

# MeshTerrain modifier stack

The shared rules and the layer table are in the [Mesh Partition skill](../meshpartition/SKILL.md). Check results with [verification](../meshpartition-verification/SKILL.md).

## Ordering

- Layers apply in the order of the MPD's `modifier_type_priorities`. Within a layer, the lower `priority` (sub-priority) applies first. Later wins on overlap.
- Use the ordering deliberately. A Max terrace on Meso sees the beds the Water layer has already carved. A promontory at a higher priority than a broad lake valley overrides it, so its ramp runs cleanly to the shore.
- A Set modifier at a higher priority overwrites everything under it inside its footprint plus falloff. When a shape has vanished, look for a later Set first.
- Order PostProcess as: whatever writes a mask channel, then the masked remesh, then any geometric detail pass, then weight analysis last, since it must see the final heights and the final spline-written weights. Negative sub-priorities for the early passes and 0 for the analysis keep this readable.

## Blend modes (Spline modifier)

| Blend | Does | Use for |
|---|---|---|
| Set | pulls the terrain to the spline height | basins, valley floors, river beds, trails, hillside sheets |
| Max | raises only | plateaus, terraces, cliffs, outcrops set into an existing slope |
| Min | lowers only | cuts that must never raise |
| Additive | adds | rarely needed |

Outcrops and cliffs go into a slope with Max. A Max disc on flat ground reads as a puck; if it does not read inside the slope, the macro slope is missing.

## Closed-spline semantics

The interior of a closed spline with `mesh_closed_interior` is one triangulated sheet spanning its points. Point Z is the height the enclosed surface reaches, and the falloff ramps from the outline into the existing terrain. Interior meshing uses the outline points only, so extra interior detail needs another modifier.

**Terrace or plateau (Max)**
- Outline at the foot of the step, where its slope ends.
- Z on every point at the top of the terrace just inside that point, not the ground height at the outline, which makes a dish.
- Short falloff, about 10 m. The step happens at the outline. Use per-point falloff scale only where a gentler ramp is wanted.
- Two stacked tiers are two splines, each with its own outline and top.

**Depression (Set), such as a lake basin**
- Outline at the toe of the bank, Z at the bank height just outside, falloff equal to the width of the rise to the surrounding ground.

**Cliff plus hillside: two splines**
1. A Max plateau. Its outline follows the hillside's uphill edge plus a back edge far onto the plateau, with the plateau Z on all points and a short falloff of about 30 m. Taper Z down over the last points of an open end, or the loop ends in a radial wall.
2. One Set sheet between two contours. The uphill points sit on the cliff-foot contour and the downhill points on the floor contour. Pair the points and set each Z from the target height. Its uphill falloff carves the cliff face out of the plateau, and its downhill falloff hands over to the floor.
- Do not stack flat terraces to fake a hillside. Overlapping sheets crumple under Max.

**Valley floor**
- Use a small Set ring round the valley centre at floor height, with per-point falloff scale equal to the distance to the outer rim, so one continuous slope runs from the centre to the cliff foot. Shape the slope with point heights and scales, not with curve assets.

**Open splines (rivers and trails)**
- River valley: measure cross-sections at stations first. Plateau is half the flat-floor width, falloff is the distance to the bank top, Set Z is the floor height, and per-point scale follows the narrowing.
- Trail: Set, Road layer, plateau about 1.2 m, falloff about 1.5 m, Z at the traced ground minus about 0.2 m, soil weight 1 with Max. Trace the ground before the trail exists, or re-runs sink it further. Trails hold absolute heights, so re-snap them after the terrain under them changes.

**Point and falloff details**
- With `use_spline_scale_for_falloff`, the falloff is multiplied by each point's Scale.Y. This gives per-segment control, such as sheer on one side and a long ramp on the other. Verify which side is which with trace profiles.
- Keep outlines convex. At a concave notch the nearest-point distance jumps and radial creases fan out across the falloff. A smooth, shallow sag on a curved edge is fine.
- Space curve points at uniform arc length. Two close points beside a long edge make the curve wiggle or loop.
- Use the built-in smooth falloff. Multi-key curve assets band visibly on slopes.
- Set `max_z_distance` to 50000 cm on every spline modifier. The observed class default is 2000 cm, and the modifier silently skips terrain more than that distance from the spline Z.

## Remesh

- **Density:** a box `RemeshModifier` on Macro at sub-priority 0, so every later shape resolves on the dense mesh. The box Z range must contain the terrain.
- **Slope-masked fine remesh** refines only where faces are steep, at a fraction of the triangle count of a full fine remesh.
  - Enable `use_density_weight_channel` and `use_weight_threshold`. A triangle is remeshed if any of its three vertices has weight above `min_weight_threshold`, which gives one triangle of dilation.
  - Keep `RelativeDensity` at 0 for a pure on/off mask. Otherwise the edge length scales with the weight.
  - A missing channel causes a silent full-box remesh: if no enabled modifier declares the channel, the threshold is skipped. Keep the mask writer enabled while the masked remesh is.
  - Only the box `RemeshModifier` honours the threshold; `SplineRemeshModifier` in Remesh mode ignores it.
  - The seam leaves sliver fans in the first row of coarse cells but no cracks.

## Boolean

- Use Boolean modifiers for arches, standing stones and rock formations: Union, Micro layer, static mesh source.
- Size the meshes from the reference rather than by guess.
- Model a buried root of about 20 to 30 percent of the height below the ground line so the base never floats. Rocks that will be rotated for variation need to be closed with coherent detail all round.
- Boolean meshes can inject weight data. Use it to keep later detail passes off the props and to give them a rock layer.
- Known pitfalls:
  - after reimporting a mesh, call `bp_set_static_mesh` on each Boolean modifier, because the modifier keeps its own copy;
  - actor scale does not reach a component added through `SubobjectDataSubsystem`, so use `set_world_scale3d`;
  - Python transform edits do not trigger a rebuild, so toggle `is_disabled`;
  - trace the ground before destroying or replacing a Boolean, because its mesh is still in the collision.

## Water bodies

- Shape water in two levels. A broad Set valley or depression round each body on Macro gives gentle banks. The water body's own Mesh Partition modifier on the Water layer, with Affects Landscape on, cuts the precise bed and shoreline. The water body makes the surface.
- Enable the MeshPartitionWater plugin in the project file and confirm it was written there.
- Place each water body actor on its spline, at the first point with local points. An actor far from its points stretches the water-info bounds and the water renders in the wrong place.
- A lake spline set from Python must wind counter-clockwise, or no surface renders and nothing is logged.
- Set the water zone extent to the terrain size; the spawned default is much smaller. Lake channel depth must be greater than 0.
- Bed falloff in Angle mode cones out to MaxZ / tan(angle), which can cut into neighbouring features. Width mode is predictable.
- If surfaces vanish after a rebuild, toggle `r.Water.WaterMesh.Enabled`, the zone and the bodies.

## Custom tools as Blueprints

- A custom tool is an actor Blueprint that drives stock modifiers. For example, a noisy-spline Blueprint keeps a few-point control spline for shape and generates the dense spline that a stock Spline modifier reads. Make generated splines visibly distinct so they are not edited by mistake.
- Use one generic Blueprint with settings per instance, not a child class per setting. Keep distances in cm, like the stock modifiers. Every exposed parameter must have a visible effect.
- Per-instance component edits from Python survive construction re-runs only when set with `set_editor_property(name, value, unreal.PropertyAccessChangeNotifyMode.ALWAYS)` after `modify()`.
- If moving the actor does not re-run the construction script, setting a property to its own value with ALWAYS does.

## Derived data

- Write slope, wetness, scree and similar data into MPD weight channels, or into world-space data the material samples, not into hand-made textures.
- It must regenerate when the terrain changes. Per-vertex writes keyed on vertex position go stale silently when an upstream modifier moves vertices.
- Modifiers that write weights should combine with incoming weights, usually with Max, and should not overwrite channels written by splines such as trail soil.
- If a PCG graph generates the data, PCG reacts to Mesh Partition edits only with `pcg.MegaMesh.EnableInteropEvents 1`, which is session-only by default, and needs one Generate after each editor restart.
- Channels authored here are what the PCG grass recipes sample. See the related skills in the [Mesh Partition skill](../meshpartition/SKILL.md).
