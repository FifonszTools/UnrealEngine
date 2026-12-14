---
name: pcg-biome-core-refinement
description: "Structured debug checklist for diagnosing PCGBiomeCore silent failures — no assets spawning, zero points, or partial generation. Distilled from live debugging sessions against verified plugin internals."
---

# PCGBiomeCore Debug Skill

Use when: no assets spawn, fewer than expected, or a higher-priority sub-biome isn't suppressing the parent. Work top-down through the checklist. Fix the first failure, regenerate, then continue.

**To regenerate:** Select `BP_PCGBiomeCore` → Details → PCG component → **Generate**. This is the only reliable trigger. `ExecuteGraphInstance` does not work reliably on this actor type.

---

## ⚠️ BEFORE YOU DO ANYTHING

**These three steps are mandatory. Do not skip, do not infer, do not proceed without them.**

1. **ASK WHICH SETUP TO DEBUG.**
   - Confirm with the user which `BP_PCGBiomeCore` actor (and which level / world) you are diagnosing. If multiple exist, list them and ask.
   - Confirm the symptom in the user's own words (nothing spawns / partial spawns / sub-biome leak / etc.) before running checks — it determines whether to start at Phase 2, Phase 3, or Phase 5.

2. **ASK WHERE FIXES SHOULD BE SAVED.**
   - Do **not** assume a save location for any duplicated graph, generator, or data asset created during debugging (see Phase 2D Fix A).
   - Call `AssetTools.get_content_browser_path` and **confirm the target folder with the user before creating or duplicating any asset.**
   - Recommended convention if the user has no preference: `/Game/Developers/<User>/BiomeCore/Biomes/<BiomeName>/`

3. **NEVER EDIT ORIGINALS IN `/PCGBiomeCore/` OR `/PCGBiomeSample/`.**
   - If a fix requires modifying a graph, generator, data asset, or template that lives under `/PCGBiomeCore/` or `/PCGBiomeSample/`, **duplicate it first** into the user-confirmed folder and edit the duplicate. Then repoint references to the duplicate.
   - This applies in particular to: `TPL_BiomeCore_Generator_Advanced` (and the older `TPL_BiomeCore_Generator`), any `SG_Sampler_*` graphs, `BiomeGenerators/*`, and all sample data assets.
   - Editing originals corrupts the plugin for every other project that depends on it.

If any of the above is unclear, **stop and ask the user.** Inconsistent debug results across runs almost always trace back to skipping one of these steps.

---

## QUICK SCAN CHECKLIST

| Rank | Cause | Phase |
|---|---|---|
| 1 | `boxExtent` not set on BiomeCore or BiomeVolume | 1B, 1C |
| 2 | Local Preview ON on `BP_PCGBiomeCore` | 5A |
| 3 | `SampleOnLandscape=true` with no Landscape | 2D |
| 4 | `filterOptions.heightMin=100` filtering all points near Z=0 | 3B |
| 5 | No floor primitive in no-landscape setup | 2E |
| 6 | `SG_Sampler_*` graph used with no Landscape | 2C |
| 7 | Spatial noise suppressing points on flat surface | 3C |
| 8 | Assets duplicated from `Setup/` folder | 3D |
| 9 | BiomeAsset entry disabled or missing spawn type | 3A |
| 10 | Generate not clicked after last change | 4A |

---

## PHASE 1 — WORLD ACTOR VALIDATION

| Check | Tool | Fail → Fix |
|---|---|---|
| 1A. BiomeCore exists and overlaps all BiomeVolumes | `SceneTools.find_actors` (BP_PCGBiomeCore) | Place or reposition |
| 1B. BiomeCore `boxExtent` set | `get_properties(actor, "volume")` → `get_properties(box, "boxExtent")` | Must contain all volumes + 2000 UU padding. Single 256m: `{15000,15000,6000}` |
| 1C. BiomeVolume `boxExtent` set | `get_properties(actor, "biomeVolume")` → `get_properties(box, "boxExtent")` | Min `{12800,12800,5000}` for 256m coverage |
| 1D. BiomeVolume has definition + assets + enabled | `get_properties(actor, ["definition","assets","enabled"])` | None refs → wrong duplication source (see 3D). enabled=false → enable it |

---

## PHASE 2 — SURFACE SAMPLING VALIDATION

### 2A. Landscape check
`SceneTools.find_actors` with `/Script/Landscape.Landscape`. If none → `NO_LANDSCAPE=true` → checks 2C, 2D, 2E are mandatory.

### 2B. Generator graph (subgraph) is correct
`generatorGraph.refPath` must point to a **PCG subgraph asset** (`SG_` prefix). It is NOT a BiomeGenerator data asset.

- **Recommended template (Landscape or no-Landscape):** `/PCGBiomeCore/GraphTemplates/TPL_BiomeCore_Generator_Advanced` — the surface source is controlled by its `EnableWorldRayHitQuery` parameter (see 2D).
- Landscape-specific samplers (legacy / specialized): `BiomesGenerator_SG_Sampler_Trees`, `BiomesGenerator_SG_Sampler_Rocks` — require Landscape.
- Older basic template (you may encounter on legacy data assets): `/PCGBiomeCore/GraphTemplates/TPL_BiomeCore_Generator` — controlled by `SampleOnLandscape` (see 2D).

If `refPath` points to a BiomeGenerator data asset (e.g. `Shared_Trees`, `DefaultGenerator_Advanced`) — that's a category error; replace with the correct subgraph.

### 2C. (No Landscape) Generator subgraph supports non-Landscape sampling
- Fail: `generatorGraph.refPath` points to `BiomesGenerator_SG_Sampler_*` — these require Landscape data and return zero points silently without one.
- Fix (recommended): switch to `/PCGBiomeCore/GraphTemplates/TPL_BiomeCore_Generator_Advanced`. Then set `EnableWorldRayHitQuery=true` (see 2D).
- Alternative (legacy): switch to `/PCGBiomeCore/GraphTemplates/TPL_BiomeCore_Generator` and set `SampleOnLandscape=false` (see 2D).

### 2D. (No Landscape) Surface-sampling parameter is set correctly — CRITICAL

The surface source is controlled by a **graph parameter**, not a data asset property. Editing the BiomeGenerator data asset cannot fix this. Both templates default to the Landscape-only path.

| Template | Parameter | Required value (no Landscape) | Default |
|---|---|---|---|
| `TPL_BiomeCore_Generator_Advanced` (recommended) | `EnableWorldRayHitQuery` | **`true`** | `false` (Landscape-only) |
| `TPL_BiomeCore_Generator` (legacy) | `SampleOnLandscape` | **`false`** | `true` (uses GetLandscapeData → zero points) |

Determine which template the BiomeGenerator references (see 2B/2C), then apply Fix B or Fix A using the matching parameter name.

**Fix B — instance override (try this first, less invasive):**
1. Select `BP_PCGBiomeCore` → Details → PCG component → **Graph Instances**.
2. Find the parameter for the template in use (`EnableWorldRayHitQuery` or `SampleOnLandscape`) and tick its **Override** checkbox.
3. Set it to the value in the table above.
4. If the parameter is not visible at the BiomeCore PCG component, it may only be exposed on the per-generator PCG Graph Instance — open the BiomeGenerator data asset and override it on its `generatorGraph` reference.

**Fix A — duplicate the template (use when you want this to be project-permanent):**
1. Per the BEFORE YOU DO ANYTHING block, confirm save location with the user first. Suggested: `/Game/Developers/<User>/BiomeCore/Graphs/`.
2. Duplicate the template in use (e.g. `TPL_BiomeCore_Generator_Advanced` → `TPL_BiomeCore_Generator_Advanced_NoLandscape`) into that folder.
3. Open the duplicate. In the graph's Parameters panel, change the parameter default to the value in the table above. Save.
4. In **every** BiomeGenerator data asset for this project, repoint `generator.generatorGraph.refPath` from the plugin template to the duplicate.
5. ⚠️ Do NOT edit the plugin original — that breaks every other project using the toolset.

**Verify:** click **Generate** on `BP_PCGBiomeCore` (Phase 4A). Enable Debug-DisplayBiomes (Phase 4B) to confirm region detection. Points should appear within ~1–2s.

### 2E. (No Landscape) Floor primitive exists
`WorldRayHitQuery` fires rays downward — needs a solid surface to hit.
- Floor XY: match BiomeVolume XY. Floor Z: `biomeVolumeZ - boxExtent.Z`.
- Size: `{boxExtent.X*2, boxExtent.Y*2, 300}`. Label it `BiomeFloor`.

---

## PHASE 3 — DATA ASSET VALIDATION

### 3A. BiomeAsset entries valid
`get_properties(biomeAsset, "biomeAssets")` — for each entry:
- `enabled=true`, `weight>0`, exactly one of `mesh/assembly/actor` is non-None, `generator` is non-None.

### 3B. filterOptions permissive
- `heightMin` defaults to `100.0` — silently filters all points at or below Z=100.
- Fix: set `{densityMin:0, densityMax:1, heightMin:-100000, heightMax:100000}` on all entries. Tighten after confirming spawns.

### 3C. Spatial noise not suppressing all points
- If `generatorSpatialNoiseSettings` is set and surface is flat, Perlin noise (contrast=3) can trend to 0 and suppress all matches.
- Fix for testing: set `generatorSpatialNoiseSettings=null`. Re-enable after confirming spawns.

### 3D. Duplication source is correct
- Symptoms: `definition` or `assets` on BiomeVolume appear as None after being set.
- Cause: assets duplicated from `Setup/` folder — wrong Blueprint `_C` type, silently rejected.
- Fix: delete and re-duplicate from `/PCGBiomeSample/` concrete instances (see skill://PCGToolset/pcg-biome-core CANONICAL DUPLICATION SOURCES).

---

## PHASE 4 — GENERATION TRIGGER

### 4A. Generate was clicked after last change
BP_PCGBiomeCore does not auto-regenerate. Always instruct user to click **Generate** manually after every change.

### 4B. Debug-DisplayBiomes
Enable on BiomeCore PCG component → regenerate.
- Biome regions visible → sampling works → problem is Phase 3.
- No regions → BiomeVolume not detected → recheck Phase 1.

---

## PHASE 5 — PRIORITY & SUPPRESSION FAILURES

Use when assets spawn but a sub-biome isn't suppressing the parent biome inside its volume.

### 5A. Local Preview ON on BP_PCGBiomeCore — MOST COMMON CAUSE
- Local Preview causes BiomeCore to run an independent generation pass with no awareness of sub-volume priorities.
- `DifferenceByPriority` only resolves conflicts within a single orchestrated pass — it cannot suppress a separate Local Preview pass.
- Result: parent biome assets (trees, groundcover) appear inside higher-priority sub-volumes.
- Fix: **Disable Local Preview on BP_PCGBiomeCore.** Sub-volumes may keep it on.
- Note: adjusting `blendingRange`/`blendingDensity` does NOT fix this.

### 5B. Priority integers correct
`get_properties(biomeDefinition, "biomeDefinition")` — read `biomePriority`.
- Lower integer = higher priority. Sub-biome must have a LOWER integer than parent.
- Example: parent meadow=3, sub-biome outcrop=1 :white_check_mark:

### 5C. Both volumes inside BiomeCore bounds
`DifferenceByPriority` only operates on points collected within the same BiomeCore pass. Any volume outside BiomeCore `boxExtent` is ignored.

### 5D. blendingDensity=0.0 on sub-volume
Any value above 0.0 allows parent biome density to bleed through at boundaries.

### 5E. Attribute Remap gotcha
- Adding an Attribute Remap node to a custom generator graph causes `InputSource`/`OutputTarget` to serialize as `PCGBegin(None)PCGEnd` when set via tools — zeroing all density and blocking all spawns.
- Fix: remove the node. Clean topology: `Input → FilterByTag → SurfaceSampler → TransformPoints → Output`.

---

## TOOL REFERENCE

| Task | Call |
|---|---|
| Find BiomeCore | `SceneTools.find_actors` (BP_PCGBiomeCore) |
| BiomeCore boxExtent | `get_properties(actor,"volume")` → `get_properties(box,"boxExtent")` |
| BiomeVolume boxExtent | `get_properties(actor,"biomeVolume")` → `get_properties(box,"boxExtent")` |
| BiomeVolume assignments | `get_properties(actor,["definition","assets","enabled"])` |
| Generator data | `get_properties(generatorAsset,"generator")` |
| Asset entries | `get_properties(biomeAsset,"biomeAssets")` |
| Definition priority | `get_properties(biomeDefinition,"biomeDefinition")` |
| Landscape present | `SceneTools.find_actors` (`/Script/Landscape.Landscape`) |
| PCG graph structure | `PCGAgentToolset.GetGraphStructure` |
