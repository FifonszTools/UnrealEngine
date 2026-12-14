---
name: pcg-asset-zoo
description: "Skill for setting up an asset zoo (asset line-up) — a world-building workflow that places and organizes a curated set of assets in the level for environment artists to inspect, compare, and evaluate assets side by side. This skill is specifically using PCG graph template \"Asset_grid_with_Frame\""
---

# Asset Zoo Skill

A step-by-step workflow to place and organize assets in the level for side-by-side comparison.

## Step 1 — Gather Assets

Get the asset list from one of three sources:
- **Content Browser selection** 
- **Level selection**
- **Semantic search**: use the semantic search toolset based on the user's description

## Step 2 — Determine Zoo Layout

Ask the user (or infer from context) whether all assets should go into a single grid or be split across multiple grids.

## Step 3 — Load Asset Paths

For each asset, call load_asset to get a valid `refPath` (with the `.AssetName` suffix).

## Step 4 — Spawn PCG Volume(s)

For each grid, spawn an instance of the `Asset_grid_with_Frame` graph (`/PCGPrimitives/Examples/Utilities/Asset_grid_with_Frame`) at the world origin using PCG toolset. Pass `Assets` as a plain string array of soft object paths (e.g. `["/Game/Path/SM_Mesh.SM_Mesh"]`), applying them to the parameters of the spawned PCG Graph instance.

Generate PCG graphs.
