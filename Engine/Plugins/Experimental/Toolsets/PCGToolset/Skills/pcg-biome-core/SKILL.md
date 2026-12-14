---
name: pcg-biome-core
description: "Skill for creating and configuring PCG BiomeCore biome systems, including BiomeDefinition, BiomeAsset, BiomeGenerator, BiomeFilter assets, and world actor placement, using the PCGBiomeCore plugin conventions."
---

# PCGBiomeCore Skill

Guides creation and placement of PCGBiomeCore assets. All knowledge sourced from `/PCGBiomeCore/` and `/PCGBiomeSample/`.

---

## ⚠️ BEFORE YOU DO ANYTHING

**These two steps are mandatory. Do not skip, do not infer, do not proceed without them.**

1. **ASK WHERE TO WORK.**
   - Do **not** assume a save location. Call `AssetTools.get_content_browser_path` and **confirm the target folder with the user before creating or duplicating any asset.**
   - Recommended convention if the user has no preference: `/Game/Developers/<User>/BiomeCore/Biomes/<BiomeName>/`
   - Also confirm which level / world the `BP_PCGBiomeCore` and `BP_PCGBiomeVolume` actors will be placed into.

2. **DUPLICATE ASSETS FROM `/PCGBiomeCore/` AND `/PCGBiomeSample/` — DO NOT EDIT THE ORIGINALS.**
   - Every `BiomeDefinition`, `BiomeAsset`, and `BiomeGenerator` you work with must be a **duplicate** placed in the user-confirmed folder above.
   - Always duplicate from the **concrete sample instances** listed in *Canonical Duplication Sources* — never from `Setup/` folders (those are abstract base classes; assignments silently fail).
   - Editing the originals in `/PCGBiomeCore/` or `/PCGBiomeSample/` is **forbidden** — it corrupts the plugin for every other project.

If either step is unclear, **stop and ask the user.** Inconsistent results across runs almost always trace back to skipping one of these two steps.

---

## CRITICAL RULES

| Rule | Detail |
|---|---|
| **Actor Scale** | NEVER set actor scale on `BP_PCGBiomeCore` or `BP_PCGBiomeVolume`. Always `{1,1,1}`. Only `boxExtent` controls PCG coverage. |
| **Local Preview** | Local Preview must be OFF on `BP_PCGBiomeCore`. If ON, it runs an independent pass ignoring sub-volume priorities, causing parent biome assets to spawn inside higher-priority sub-volumes. Sub-volumes may keep Local Preview ON. |
| **Asset Duplication** | Always duplicate from `/PCGBiomeSample/` concrete instances. Never from `Setup/` folders — those are abstract base classes; assignments silently fail. |
| **Save Location** | If no folder specified, call `AssetTools.get_content_browser_path` and confirm with user before creating anything. Recommended convention: `/Game/Developers/<User>/BiomeCore/Biomes/<BiomeName>/` |
| **filterOptions defaults** | `heightMin` defaults to `100.0` — silently filters all points near Z=0. Always set `{densityMin:0, densityMax:1, heightMin:-100000, heightMax:100000}` first. Tighten after confirming spawns. |

---

## CANONICAL DUPLICATION SOURCES

| Asset Type | Duplicate FROM |
|---|---|
| BiomeDefinition | `/PCGBiomeSample/BiomeDefinitions/BroadleafForest` |
| BiomeAsset | `/PCGBiomeSample/BiomeAssets/BroadleafForest` |
| BiomeGenerator | `/PCGBiomeCore/BiomeGenerators/DefaultGenerator_Advanced` |

---

## SYSTEM OVERVIEW

```
BiomeDefinition   → what a biome IS (name, color, priority)
BiomeAsset        → what SPAWNS (meshes, assemblies, actors)
BiomeGenerator    → WHERE assets are placed (PCG graph + noise)
BiomeFilter       → environmental CONSTRAINTS

BP_PCGBiomeCore          → master orchestrator; runs BiomeCore graph
BP_PCGBiomeVolume        → local box biome region (tag: PCG_BiomeActor)
BP_PCGBiomeExclusionVolume → suppresses ALL generation (use with care)
```

---

## PRIORITY & SUPPRESSION

- Priority is resolved by `BiomeCore_DifferenceByPriority` using the `BIOMEPRIO` attribute stamped from each volume's `biomePriority`.
- **Lower integer = higher priority** (wins).
- `blendingRange` / `blendingDensity` only affect edge transition width — they do NOT suppress interior generation.
- For correct suppression: Local Preview OFF on BiomeCore + correct priority integers + both volumes inside BiomeCore bounds.

---

## DATA ASSET SCHEMAS

### BiomeDefinition — `biomeDefinition` struct
```json
{ "biomeName": "string", "biomeColor": {"r":0,"g":1,"b":0,"a":0}, "biomePriority": 3 }
```

### BiomeGenerator — `generator` struct
```json
{
  "generatorType": "string",
  "generatorPriority": 0,
  "generatorAllowOverlap": false,
  "generatorGraph": { "refPath": "/path/to/PCGGraph" },
  "generatorSpatialNoiseSettings": { "refPath": "None" }
}
```
- Landscape present → use `BiomesGenerator_SG_Sampler_Trees` / `_Rocks`
- No Landscape → use `/PCGBiomeCore/GraphTemplates/TPL_BiomeCore_Generator` (see Debug Skill Phase 2D)
- `generatorAllowOverlap: true` bypasses priority-based difference

### BiomeAsset — `biomeAssets` array entries

Key fields only (see sample asset for full schema):

| Field | Notes |
|---|---|
| `enabled` | Must be true |
| `weight` | Must be > 0 |
| `mesh` / `actor` / `assembly` | Set exactly one |
| `generator` | Ref to BiomeGeneratorTemplate |
| `childAssets` | Ref to another BiomeAsset for recursive spawning |
| `assetOptions.scale` + `forceAssetScale:true` | Primary scale control per entry |
| `assetOptions.orientUpward` | 0=surface normal, 1=world up. Trees: 0.6 |
| `assetOptions.selfPrune` | true for large boulders |
| `filterOptions` | See CRITICAL RULES — set permissive values first |

### BP_PCGBiomeVolume properties
```json
{
  "definition": { "refPath": "..." },
  "assets": [ { "refPath": "..." } ],
  "blendingRange": 1000.0,
  "blendingNoise": 0.3,
  "blendingDensity": 0.0
}
```

---

## STANDARD WORKFLOW

### Step 0 — Pre-flight
- Check for Landscape: `SceneTools.find_actors` with `/Script/Landscape.Landscape`. If none → `NO_LANDSCAPE=true`.
- Confirm save location with user.

### Step 1 — BiomeDefinition
Duplicate from `/PCGBiomeSample/BiomeDefinitions/BroadleafForest`. Set `biomeName`, `biomeColor`, `biomePriority`.

### Step 2 — BiomeGenerator(s)
Duplicate from `Shared_Trees` or `Shared_Rocks`. Set `generatorGraph`, `generatorPriority`, optionally `generatorSpatialNoiseSettings`.
- No Landscape: see Debug Skill Phase 2C–2D.

### Step 3 — BiomeAsset(s)
Duplicate from `/PCGBiomeSample/BiomeAssets/BroadleafForest`. Set `biomeAssets` array. Always set permissive `filterOptions` first.

### Step 4 — Place BP_PCGBiomeVolume
1. Place from `/PCGBiomeCore/Blueprints/BP_PCGBiomeVolume`. No actor scale.
2. Set `definition`, `assets`, `blendingRange`, `blendingNoise`, `blendingDensity`.
3. Set `boxExtent` on the `biomeVolume` BoxComponent — min `{12800,12800,5000}` for 256×256m.
4. No Landscape: place a `BiomeFloor` cube at `(biomeVolumeXY, biomeVolumeZ - boxExtent.Z)`, size `(boxExtent.X*2, boxExtent.Y*2, 300)`.

### Step 5 — Place BP_PCGBiomeCore
1. Check if one exists. If not, place from `/PCGBiomeCore/Blueprints/BP_PCGBiomeCore`. No actor scale.
2. Set `boxExtent` on `volume` BoxComponent — must contain all BiomeVolumes + 2000 UU padding. Single 256m biome: `{15000,15000,6000}`.
3. **Verify Local Preview is OFF.**

### Step 6 — Generate
Instruct user to select `BP_PCGBiomeCore` → Details panel → PCG component → click **Generate**.
If no assets are spawning → consult `skill://PCGToolset/pcg-biome-core-refinement`.

---

## SUB-BIOME PATTERN

For a zone inside a larger biome that spawns different assets with higher priority (e.g. rock outcrop inside meadow):

1. Create a separate `BiomeDefinition` with lower `biomePriority` integer than the parent.
2. Create dedicated `BiomeAsset` + `BiomeGenerator` for the sub-zone content.
3. Place a `BP_PCGBiomeVolume` sized to the sub-zone. Set `blendingDensity: 0.0`.
4. Ensure both volumes are inside `BP_PCGBiomeCore` bounds.
5. **Local Preview must be OFF on BP_PCGBiomeCore** — mandatory for DifferenceByPriority to work.

⚠️ Do NOT use `BP_PCGBiomeExclusionVolume` for sub-biomes — it suppresses ALL generation including sub-biome assets.

---

## SAMPLE REFERENCE

| Biome | Priority | Color |
|---|---|---|
| Landslide | 0 (highest) | Orange (1,0.5,0) |
| BroadleafForest | 3 | Green (0,1,0) |
| Desert | 4 (lowest) | Red (1,0,0) |

- Generator priority: Rocks=0, Trees=1
- Asset weights: main tree=1.0, secondary=0.4, sapling=0.2
- `orientUpward` trees: 0.6 | boulders: `selfPrune=true`

---

## EXCLUSION ZONES
`BP_PCGBiomeExclusionVolume` / `BP_PCGBiomeExclusionSpline` suppress ALL biome generation. Not suitable for selective suppression — use the Sub-Biome Pattern instead.

---

## RUNTIME GROUND SCATTER
Enable `OutputDataForRuntimeGeneration=true` on `BP_PCGBiomeCore` PCG component to expose runtime output pins. Runtime assets at `/PCGBiomeSample/BiomeAssets/Runtime/GroundScatter/`.
