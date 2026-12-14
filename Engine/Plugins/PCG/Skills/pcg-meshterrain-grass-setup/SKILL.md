---
name: pcg-meshterrain-grass-setup
description: Set up PCG runtime grass on MeshTerrain.
---

# MeshTerrain grass setup

Build from the target level's terrain and chosen meshes. Follow [runtime generation setup](../pcg-runtime-generation-setup/SKILL.md) for target selection, asset placement, source control, component configuration before graph assignment, and restoring temporary editor settings. PCG runtime generation is not supported in UEFN.

## Inspect and prepare

Prefer Python in the open editor. Discover the current PCG editor tool schemas through `ToolsetRegistry.get_all_toolset_json_schemas()` and use reflected docstrings for settings. Schema defaults can differ from the values a new node is created with: set the settings this recipe depends on explicitly and read them back after creating each node. Check that PCGMeshPartitionInterop and its section-query and GPU sampler nodes are available. Preserve an existing partial graph and its instance overrides.

Identify the intended MeshPartition actors and definitions, channel names and producers, preview/runtime build variants, supplied grass meshes, target density and draw distance. Do not infer the surface from coexisting Landscape actors. Creating this grass graph does not include rebuilding terrain, authoring channels or changing materials/modifiers unless requested.

Create a PCG component without a graph; set and read back GenerateAtRuntime, partitioning, coverage and generation sources before graph assignment. Use brush bounds for a covering volume and include the intended surface's height range. Unknown section bounds are a verification gap, not a reason to infer empty terrain from zero actor bounds.

## Choose the execution grid from MeshTerrain

1. Resolve the MeshPartition definition's per-platform runtime settings, including the default, to each target's render variants. Distinguish these from preview and collision variants.
2. Read each render variant's `split_sections_to_match_world_partition_runtime_grid`. Follow its transformer pipeline's World Partition actor-properties transformer to the referenced runtime grid's cell size, origin and 2D/3D setting in the current world. Confirm against compiled section bounds; preview sections can differ.
3. For regular split sections, start the PCG query/sampling grid at matching width and alignment: 12800 cm suggests Grid128, multiplier 1. Verify effective PCG bounds, origin and dimensionality. Finer grids can process the same section repeatedly; preserve intentionally tuned choices and record their performance rationale.
4. If splitting is disabled, streaming cell size does not establish section size. For unsplit/irregular sections or differing target variants, inspect representative bounds and query overlaps per environment before choosing. Report unresolved alignment and provisional choices.

Use original section bounds for alignment: skirts expand render bounds and can overlap neighbouring cells without warranting a larger PCG grid. PCG grids control execution, not MT section size. Do not change MT settings or rebuild terrain merely to configure grass.

In the editor the query returns preview sections, built from the preview build variant, and they can be much larger than runtime sections: a whole partition can be a single preview section. On every execution the sampler unwraps the whole mesh of each overlapping section into a position texture at section resolution (section extent divided by surface texel size, rounded up to whole tiles), and only then clips points to the generation bounds. Per-cell bake time and memory therefore scale with section size, not cell size, and a finer grid repeats the full-section bake more often. Sections whose resolution exceeds the GPU texture limit are skipped with an error. Count the preview sections and read their bounds before choosing the grid, and report the bake cost and any difference from the runtime sections. Do not change preview build settings to reduce it without asking.

## Streaming readiness

Check `pcg.RuntimeGeneration.EnableWorldStreamingQueries` and that the scheduling policy waits for streaming on the query/sampling grid.

Inspect the selected runtime terrain's actual streaming-cell data layers (or its World Partition transformer settings); empty actor `data_layer_assets` alone is inconclusive. Compare them with the grass scheduling policy's `world_partition_target_data_layers`. During setup or an authorized fix, merge only missing required layers using `set_world_partition_target_data_layers`, preserve existing dependencies, read back and save. Terrain outside data layers needs no data-layer entry; an empty target-grid list does not include every data layer. Avoid unrelated platform layers.

For query semantics, see `PCGRuntimeGenScheduler.cpp` (`IsWorldStreamingComplete`) and `WorldPartitionRuntimeHashSet.cpp` (`ShouldAddCell`).

## Terrain and mask branch

Use Unbounded as the graph default with hierarchical generation enabled. Set a bounded scattering grid before the section query using its execution dependency pin:

```text
Set Grid Size.Execution Dependency -> Get Mesh Terrain Section.Execution Dependency
Get Mesh Terrain Section.Out -> Mesh Terrain Sampler.In
Mesh Terrain Sampler.Out -> Select Grass Mesh.In
Select Grass Mesh.Out -> Static Mesh Spawner.In
```

Set Grid Size is the input-less form of the Grid Size node (`PCGHiGenGridSizeSettings` with the hidden `bShowInputPin` false). It has no input pins; Execution Dependency and Grid Cell Volume are its outputs. Change Grid Size is the same class with a required In pin. Get Mesh Terrain Section has no data input, so a Change Grid Size with nothing on In is culled, the section query falls back to the graph default Unbounded grid, and the sampler covers the whole component. With large sections this aborts with "Attempted to allocate a GPU buffer ... larger than the safety threshold". `bShowInputPin` is not editor-accessible, and the inspected `AddNode` tool only creates Change Grid Size. Create the node from the Set Grid Size palette entry or the node's conversion action. From Python, copy the settings of an existing Set Grid Size node with `PCGGraph.add_node_copy`, then set `hi_gen_grid_size`. Verify that:

- the node has no input pins;
- the log names the compiled compute graphs for the grid (`<Graph>-12800-CG…`, not `<Graph>-UB-CG…`);
- `GetExecutionSources` lists cells of the chosen size, and their node data views hold the sampler output.

Here Select Grass Mesh is a Custom HLSL Point Processor. No separate Transform Points node is needed for the recipe's random rotation. Preserve an existing transform node when it performs additional intentional work, and avoid applying random rotation twice.

Get Mesh Terrain Section has two paths:

- **Editor world:** it enumerates each partition's preview sections and ignores selected_build_variants and exclude_selected_build_variants.
- **Game world (PIE, standalone, cooked):** it enumerates compiled section actors and filters them by build variant name.

With exclusion on and an empty list nothing is excluded. Every compiled variant is then emitted, which can include non-render variants, such as gameplay data, that describe the same surface as the render sections. For grass, list the render variants resolved above and turn exclusion off.

Runtime queries need built, loaded compiled sections for the selected variants. PIE can build missing sections asynchronously; verify [streaming readiness](#streaming-readiness) and check preview/runtime selection separately.

The live query's emit_multiple_sections=false selects only the section with the largest overlap volume. Use that deliberately only when one section covers the intended surface. For coverage spanning sections, configure multiple-section output and verify downstream processing of all data items, omissions and duplicates. Do not combine overlapping representations indiscriminately or move terrain to make a query fit one cell.

Set emit_multiple_sections and exclude_selected_build_variants explicitly and read the node back. In the inspected build the tool schema documented both as false, but new nodes were created with both true.

Enable GPU execution on Mesh Terrain Sampler. Select a suitable baked channel from the MeshPartition definition's channel map and its paint/modifier producer. Set channel_name and, preferably, an explicit output_attribute_name such as GrassWeight. An empty output name uses the channel name. Channels produce float weights; they do not filter points. Missing channels on a section produce zero, so check actual section resources rather than just the definition's declaration.

A definition often has no single grass channel. The terrain material may derive its grass layer from several channels, for example as what remains after soil, rock, gravel, scree and silt. Before falling back to unmasked generation, read how the material computes the visible grass, then choose with the user:

- **Combine in the graph:** sample each contributing channel (the sampler accepts several) and combine them into GrassWeight in the point processor, reproducing the material's rule. This changes only the graph.
- **Author a channel (on request):** add a dedicated grass channel, written from the existing channels by a weights-only modifier ordered after all their producers. This changes the definition and the modifier stack, so it needs the user's agreement. Material-only effects such as procedural noise cannot be reproduced in channels.
- **Unmasked:** generate without a mask only when no relevant channel exists or the user chooses it. Omit channel-dependent rejection, as in the Landscape recipe.

Compare the resulting weight with the material's grass areas on a representative readback before relying on it. Do not silently treat missing channel data as a valid empty grass region.

Set points_per_square_meter to the requested density; for new setups without a target use the same initial 10 candidates/m² as the Landscape recipe. Preserve existing density when adapting a graph. The sampler uses section channel-UV metrics and clips points to generation bounds; do not calculate a Custom HLSL Num Elements from cell area. Surviving density depends on filtering.

Initially inherit surface texel size from the definition. Override only for an identified surface-detail requirement: smaller texels cost GPU memory and changing resolution reshuffles point placement. Surface-bake resolution, channel texture resolution and scatter density are distinct. Keep full_precision_positions off unless measured accuracy requires it; positions are relative to the generation-bounds center and 32-bit positions double surface-texture memory. Request explicit normal or channel-UV attributes only if another consumer needs them; the sampler already supplies surface-aligned rotations.

## Mesh choices and primitive table

Use the same mesh-table pattern as Landscape. Expose the chosen assets as SoftObjectPath parameters Mesh1 through MeshN, in supplied order. Each getter feeds Attribute Rename, renaming its output attribute to MeshPath; Merge Attributes combines the rows. Read actual getter pin labels and confirm row order rather than assuming every version uses Out.

```text
Mesh parameter getters -> Attribute Rename (@Last to MeshPath)
Attribute Rename.Out -> Merge Attributes.In
Merge Attributes.Out -> Add Attribute (EndCullDistance).In
Add Attribute.Out -> Static Mesh Spawner.PrimitiveTable
```

Keep this independent table branch at Unbounded. Enable GPU spawning and select Primitive Data. Set meshAttribute=MeshPath and primitiveIndexAttribute=MeshIndex. Map table EndCullDistance to descriptor InstanceEndCullDistance through primitiveOverrideAttributes. Use the requested cull distance, or 12800 cm for a new unspecified setup, on all applicable rows. Retain intended material, WPO, scale and collision settings rather than copying an entire historical descriptor. Decide shadow casting deliberately rather than inheriting the descriptor default (on): shadows from dense grass are costly.

Edit nested reflected settings through detached copies and set_editor_property, or edit_property where available, so notifications rebuild pins and compiled settings. Verify graph parameters and effective component overrides. For optional generated prototype meshes, reuse the helper and procedure in [Landscape grass setup](../pcg-landscape-grass-setup/SKILL.md) only when the user chooses generated assets; the mesh helper is not terrain-specific. The generated clumps are prototype meshes without LODs or Nanite.

## Point processor

Configure typed point pins In and Out, Point Processor mode, automatic output initialization from In, inherited attributes and input-driven data/element counts. Preserve sampler positions, scales, rotations and removed-point state. Ensure MeshIndex is created as an integer attribute using the installed version's kernel attribute discovery/declaration mechanism; the inspected build infers it from Out_SetInt. Check compiled output rather than adding unrelated attributes.

Keep filtering, random rotation and mesh selection together in Custom HLSL for now. This example uses linear mask acceptance and two equally weighted mesh rows, matching the Landscape recipe's default policy for supplied meshes. Adapt attribute name, row count and probabilities. One row always writes zero. Retain an explicitly authored cutoff or distribution when adapting an existing graph.

```hlsl
uint Seed = ComputeSeed(In_GetSeed(In_DataIndex, ElementIndex), GetSeed());
float GrassWeight = saturate(In_GetFloat(In_DataIndex, ElementIndex, 'GrassWeight'));

if (FRand(Seed) >= GrassWeight)
{
    Out_RemovePoint(Out_DataIndex, ElementIndex);
    return;
}

float4 SurfaceRotation = In_GetRotation(In_DataIndex, ElementIndex);
float4 RandomYaw = Quat_FromAxisAngle(float3(0.0, 0.0, 1.0), FRand(Seed) * 6.2831853);
Out_SetRotation(Out_DataIndex, ElementIndex, Quat_Multiply(SurfaceRotation, RandomYaw));
Out_SetInt(Out_DataIndex, ElementIndex, 'MeshIndex', FRand(Seed) < 0.5 ? 0 : 1);
```

For unmasked generation remove the GrassWeight read and rejection block. For a mask combined from several channels, read each sampled attribute and compute GrassWeight before the rejection. The local-Z rotation composes onto the sampler rotation in the same order as relative Transform Points rotation; replacing it with world-Z rotation would discard slope alignment. Preserve the initialized position and scale instead of resampling height or forcing unit scale in this processor. Random distributions can match a separate transform node without producing identical per-point random angles.

Verify HLSL helper availability in the installed version and compile before activating a new graph. The current shader library uses Quat_FromAxisAngle and Quat_Multiply; the Landscape example's older spellings are deprecated aliases. Do not replace this kernel with an assumed future built-in selection node.

## Configure and verify

Use the shared runtime validation at [runtime generation validation](../pcg-runtime-generation-validation/SKILL.md) for radii and culling. Set the radius corresponding to the scattering-grid enum, including scaled grids. With the shared unspecified 128 m cull distance, start generation at 138 m; Grid128 uses radius12800=13800. Preserve custom distances and add lead time appropriate to movement and generation latency. Cleanup distance does not replace generation lead distance.

The shared defaults set coverage, not a performance budget. Dense non-Nanite meshes without LODs, such as the generated clumps, can add tens of milliseconds of GPU time at eye level with 10 candidates/m² and a 128 m cull; one editor test measured roughly 9 to 23 ms. Before scaling up, agree with the user on grass shadow casting, Nanite or LODs for the meshes, density and cull distance. Then measure: run ProfileGPU in a representative view with the grass shown and hidden, for example with ShowFlag.InstancedStaticMeshes (note any other instanced meshes it hides). Repeat it, because editor timings are noisy, and report the frame time and the passes that grow. A cull distance alone ends the grass in a hard line: add a distance fade that completes before the cull, or report that none is set.

Follow [MeshTerrain validation](../pcg-meshterrain-grass-validation/SKILL.md), treating actual query results and context as authoritative for section coverage, not a presumed fixed grid. In the editor, check representative runtime sources, channel weights, retained points, in-range mesh indices, surface height and orientation, culling and movement-driven generation. Return control for editor ticks and restore temporary foreground-throttling, camera or capture settings. CPU instance counts alone cannot validate GPU output.

Save task-owned assets through the project's source-control workflow. Distinguish successful graph construction and compilation from numeric/visual validation and cooked verification. Report untested contexts explicitly; a working preview does not establish runtime variant coverage on every platform.
