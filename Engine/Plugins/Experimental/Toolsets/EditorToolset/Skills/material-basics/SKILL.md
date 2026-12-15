---
name: material-basics
description: "Provides guidance on working with Materials and MaterialInstances in Unreal Engine. Apply this skill whenever creating, modifying, or choosing between Material assets."
---

Decision order when asked for a material:
1. Search for an existing Material or MaterialInstance that already covers the need.
2. If a suitable parent exists, create a MaterialInstance from it.
3. Create a new Material only when nothing close enough exists.

When creating a new Material:
- Search for existing MaterialFunctions before writing graph logic by hand. Reuse what you find. Only create a new MaterialFunction when nothing suitable exists and the logic is worth sharing across materials.
- Expose parameters for anything a user would want to vary per-instance. Group related parameters under a shared name so they appear organised in the Material Instance editor.

Editing expression node properties:
- Every expression subclass exposes a different property set. Do not guess property names: list the node's properties first, then set them. When a set fails, read the valid-property list it reports back rather than guessing again.
- Input pins are not properties. Wire nodes through the connection tools; edit properties only for node settings such as constant values, parameter names, and groups.

Common gotchas:
- Neutral normal is (0, 0, 1) — pure blue, not zero.
- Static switch parameters multiply permutations: 2 switches = 4 shaders, 4 switches = 16. Keep them minimal on parent materials.
