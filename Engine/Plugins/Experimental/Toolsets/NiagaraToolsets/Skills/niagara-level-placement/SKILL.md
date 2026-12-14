---
name: niagara-level-placement
description: "Placing or spawning a gameplay VFX in a level -- smoke, fire, explosion, spark, trail, muzzle flash, impact. Searches for an existing asset and confirms with the user before placing."
---

Generic template systems can be found in the Niagara and NiagaraToolsets plugins.

Search the project for candidate VFX assets matching the user's request. Present the matches with location and a brief description, then stop and wait for the user to pick one. Do not place the first match. If nothing matches, say so -- do not author a new system unless the user explicitly asks.
