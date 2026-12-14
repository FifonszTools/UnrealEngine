---
name: meshpartition-base-setup
description: Set up a new MeshTerrain level - conventions, sizing, creating the Mesh Partition, project-owned Mesh Partition Definition, material, weight channels, transformer pipelines, Material Cache requirements, priority layers and the first density remesh.
---

# MeshTerrain base setup

Follow the steps in order. The shared rules are in the [Mesh Partition skill](../meshpartition/SKILL.md). The calls below are editor Python or editor tools such as `ObjectToolset` and `ActorToolset`; read the live schemas before use.

## 0. Talk to the right editor

```python
import unreal
proj = unreal.Paths.get_project_file_path()
world = unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem).get_editor_world()
print(proj, world.get_path_name())
assert proj.endswith('<Project>.uproject'), proj        # abort, do not "fix forward"
```

When several editors run, a remote connection reaches whichever one bound the port first. Two editors can report the same world path, so also check which process is listening before editing.

## 1. Conventions and elevation plan

- Use Z = 0 as sea level and fix one axis convention for the level. Write both down; every modifier uses them.
- Write an elevation table before placing any modifier, for example:

| Zone | Height (m above sea level) |
|---|---|
| base plane (untouched level) | +600 (plateau tops) |
| basin floor | +300 |
| water surface | +290 |
| gorge floor | +100 to +120 |

- A water surface must sit below the ground that the broad valley around it creates. Otherwise the water shows as a raised disc.

## 2. Size

Read the scale from anchors in the reference: an object of known size, then multiples of it. List what the cameras actually reveal. Detailed ground is needed only where the camera travels, cliff faces only at distance, and far mountains are backdrop meshes rather than part of this Mesh Partition.

| Decision | Rule | Example (4 km terrain) |
|---|---|---|
| Extent | revealed area plus about 1 km of margin, power of two | 409600 cm square |
| Base resolution | 4 m quads | 1024 x 1024 quads |
| Section size | a remeshed section must stay under `MaxSectionComplexity` (default 262,144 triangles) | 16 x 16 sections of 256 m |
| Hero density | Remesh modifier, 100 cm target edge | 1 km box at the centre |

Section check: a section of S m remeshed to an edge of e m holds about 2 * (S / e)^2 triangles. 256 m at 1 m gives about 131k, which fits. 512 m at 1 m gives about 524k, which is over the cap. As a rule, section size in metres should not exceed about 360 times the target edge in metres. Use a power-of-two mesh size so quads and sections divide evenly.

## 3. Create the Mesh Partition

Use `MeshPartitionEditorSubsystem.CreateRectangleMeshPartition`.

| Parameter | Example | Note |
|---|---|---|
| meshSize | 409600 x 409600 | cm |
| meshResolution | 1024 x 1024 | quads, so 4 m each |
| sectionsResolution | 16 x 16 | creates 256 child section actors |
| transform | centred on the hero point | then raise to the base-plane height |
| bSaveAndUnload | false | keeps everything loaded and undoable during setup |

Put the base plane at a deliberate height so most modifiers either carve down from it or raise from it. Moving the Mesh Partition actor moves all sections, preview sections and attached modifier actors with it. Attach modifier actors under the Mesh Partition actor, keeping world transform, so the outliner stays tidy.

The first save writes the level plus one external package per section. Confirm that the source-control workspace maps the project folder before saving, or the new packages cannot be added.

## 4. Project Mesh Partition Definition

```python
EAL = unreal.EditorAssetLibrary
ROOT = '/Game/<LevelFolder>/Asset/MeshTerrain'
EAL.make_directory(ROOT + '/MeshPartition')
mpd = EAL.duplicate_asset('/MeshPartition/DataAssets/MPD_Default', ROOT + '/MeshPartition/MPD_<Name>')
EAL.save_asset(mpd.get_path_name())
mp.modify()                                    # mp = the Mesh Partition actor
mp.set_editor_property('mega_mesh_definition', mpd)
```

Duplicate the plugin default instead of creating a blank MPD. A blank MPD has no material and no channels, and preview sections do not render. The default carries the material, four channels, priority layers, build variants, the channel texel size and the channel UV layout.

Suggested layout:

```
<LevelFolder>/Asset/MeshTerrain/
  MeshPartition/  MPD_<Name>, TP_<Name>_CommonGameplayData, TP_<Name>_HighEndPlatformRenderData,
                  TP_<Name>_LowEndPlatformRenderData, TP_<Name>_PreviewSection
  Material/       M_<Name>_Terrain, MI_<Name>_Terrain
  Curve/          falloff curves, if any
```

## 5. Material and weight channels

- Duplicate the material currently on the MPD (`mpd.get_editor_property('material')`), create a material instance from the copy and assign the instance to the MPD. Starting from the default keeps the Mesh Partition expression wiring.
- **Channels** are declared in `channel_map.channel_descs`. They are index-based, so renaming them to terrain layers (for example Rock, Bedrock, Gravel, Soil) is safe. The surface with no channel weight is the default layer, typically grass.
- **Write:** modifiers write channels through `weight_channels` entries: a channel name, a value and a blend (Set, Additive, Min or Max).
- **Read:** in the material, `MeshPartitionResource` (Channel Texture) feeds `MeshPartitionChannelSample`. Set `mesh_partition_definition` on each `MeshPartitionChannelSample` node to the level's MPD, not to the plugin default.
- Plan near and far separately: world-aligned projection, anti-tiling with a near/far tile blend, and macro colour variation. Reserve tessellation for close-up detail.
- If PCG grass is planned, declare its mask channel here and decide which modifier writes it. See the related skills in the [Mesh Partition skill](../meshpartition/SKILL.md).

## 6. Transformer pipelines

Duplicate the four default pipelines beside the MPD and assign the copies, so build stages can be tuned without touching plugin content.

| MPD slot | Project copy |
|---|---|
| `compiledSectionBuildVariants[n].transformerPipeline` (Common_GameplayData) | TP_<Name>_CommonGameplayData |
| same (HighEndPlatform_RenderData) | TP_<Name>_HighEndPlatformRenderData |
| same (LowEndPlatform_RenderData) | TP_<Name>_LowEndPlatformRenderData |
| `previewSectionBuildVariant.transformerPipeline` | TP_<Name>_PreviewSection |

Read the slots back after assignment. The platform runtime settings can stay as they are.

### Material Cache requirements

Material Cache on MeshTerrain (the terrain material written to a cache that other materials and PCG can sample) only works with the settings below. Skip this when the terrain does not use Material Cache. The feature is marked highly experimental.

1. **MPD UV method.** Set `channel_uv_layout_method` to `VOLUME_ENCODED` (shown as Volumetric (VEUV)) and `channel_volumetric.joint_optimized_lattice` to true (shown as Joint Optimized Lattice (JOULE)). No other UV method works with Material Cache. `MPD_Default` already uses the volumetric method but has the lattice off.
2. **Transformer pipelines.** Add the Joint Optimized Lattice transformer (`/Script/MeshPartitionEditor.JointOptimizedLatticeTransformer`) as the first entry of `transformers`, before the Static Mesh Transformer, in the preview pipeline and in each render-data pipeline. Without it the mesh build only takes a fast approximate solve. The gameplay-data (collision) pipeline was left without it in the reference setup.
3. **Project.** `r.MaterialCache.Support=1` under `[/Script/Engine.RendererSettings]`, then restart the editor. It is read-only at runtime and off by default; `r.MaterialCache.Enabled` alone is not enough. Virtual textures must be enabled.
4. **Material.** The terrain material writes through a Material Cache expression bound to a Material Cache tag asset. After changing the tag's attributes, open the tag and use Dependent Materials > Recompile & Save, or the cache renders a flat colour. The cache resolution is the MPD's `material_cache_texel_size`.

```python
vol = mpd.get_editor_property('channel_volumetric')
vol.set_editor_property('joint_optimized_lattice', True)
mpd.modify()
mpd.set_editor_property('channel_uv_layout_method', unreal.ChannelCollectionUVLayoutMethod.VOLUME_ENCODED)
mpd.set_editor_property('channel_volumetric', vol)

lattice = unreal.InstancedStruct()
lattice.import_text('/Script/MeshPartitionEditor.JointOptimizedLatticeTransformer()')
tp.modify()                                    # tp = a project transformer pipeline
tp.set_editor_property('transformers', [lattice] + list(tp.get_editor_property('transformers')))
```

Read both assets back, rebuild the terrain and check that a cache field was baked with the console command `r.MaterialCache.Field.Report`. A working reference is the map `/MeshPartitionExtras/Maps/Debug/Debug_MaterialCache`.

## 7. Priority layers

Set `mpd.modifier_type_priorities` to `Macro, Water, Meso, Micro, Road, Manual, PostProcess`. Start with the full list: Meso exists for shapes that must see the water beds, and PostProcess for passes that must see the final shape. A modifier's layer is its `type.name` and its sub-priority is `priority`.

## 8. Density remesh

- Add a box `RemeshModifier` to a `ModifierActor` (`/Script/MeshPartitionEditor.ModifierActor`). Spawn the actor with `EditorActorSubsystem.spawn_actor_from_class`, then add the component with the editor's add-component tool; Python `add_component_by_class` is not exposed on that class.
- Mode Remesh, target edge 100 cm, other settings at their defaults.
- **The box Z range must contain the whole terrain height range.** Only triangles fully inside the box are remeshed.
- Layer Macro, sub-priority 0: density is part of the base shaping.
- Bind it with `bp_set_affected_mega_mesh(mp)`.
- Confirm it applied from the face count in the output log. Wireframe understates the density because Nanite collapses flat areas.
- With a fine remesh enabled, rebuilds can take many minutes. Disable it while shaping.

## 9. Creating modifiers from Python

Prefer `EditorActorSubsystem.duplicate_actor` on a known-good modifier actor over building from scratch, because it carries every setting. Then, on every new or duplicated modifier:

```python
a.modify(); m.modify(); spline.modify()          # or nothing is saved
lt = m.get_editor_property('type'); lt.set_editor_property('name', 'Macro')
m.set_editor_property('type', lt)
m.set_editor_property('priority', 1.0)
m.set_editor_property('blend_mode', unreal.SplineModifierBlendMode.SET)
m.set_editor_property('falloff_distance', 3000.0)          # cm
m.set_editor_property('plateau_distance', 0.0)
m.set_editor_property('max_z_distance', 50000.0)           # the default silently culls
m.set_editor_property('mesh_closed_interior', True)        # closed sheet; False for open splines
m.set_editor_property('use_spline_scale_for_falloff', True)
m.bp_set_affected_mega_mesh(mp)                            # empty on anything spawned from Python
m.set_editor_property('is_disabled', True); m.set_editor_property('is_disabled', False)   # force a rebuild
```

Set spline points with `SplineComponent.set_spline_points` or `add_spline_point`, then `set_closed_loop`. Place the actor on the first point so bounds and pivot stay local. After renaming the spline component, call `bp_set_spline_component` again, because the modifier stores it by name.

Weight entry:

```python
e = unreal.SplineModifierWeightEntry(); cn = unreal.ChannelName(); cn.set_editor_property('name', 'Soil')
e.set_editor_property('weight_channel_name', cn); e.set_editor_property('value', 1.0)
e.set_editor_property('blend_mode', unreal.SplineWeightBlendMode.MAX)
m.set_editor_property('weight_channels', [e])
```

## 10. Save and verify

Save the assets, the level and the section actor packages, then confirm the save on disk using [verification](../meshpartition-verification/SKILL.md). Continue with the [modifier stack](../meshpartition-modifier-stack/SKILL.md).
