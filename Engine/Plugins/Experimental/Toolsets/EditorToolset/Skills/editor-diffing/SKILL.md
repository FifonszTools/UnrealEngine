---
name: editor-diffing
description: "Provides guidance on diffing in the editor — assets, actors, and prior source-control revisions. Apply this skill whenever diffing."
---

WHERE DIFF TOOLS LIVE
- When an asset type supports diffing, the diff tool is exposed on that
  type's main toolset (e.g. blueprint diffs are a tool on the Blueprint
  toolset). If no diff tool is visible on an asset type's main toolset,
  diffing is not supported for that type.

DIFFING TWO LOCAL ASSETS
- Diff tools take any two local assets of that type, by content path.
  The two assets don't have to be different versions of the same asset.

DIFFING SOURCE-CONTROLLED REVISIONS
- Either or both sides of a diff can be a source-controlled revision,
  loaded from history.
- For each side that should be a source-controlled revision, first load it
  (which returns a transient in-memory asset), then pass that asset's path
  to the diff tool.
- Do this in a single execute_python script. Loaded revisions are kept
  alive only as long as something references them; splitting load and diff
  across separate tool calls risks the package being garbage-collected
  between them, leaving a stale path that no longer resolves.

DIFFING ACTORS
- Two live actors in a scene are diffed as instances, not by content path.
- OFPA actors (each actor stored as its own asset) can additionally be
  diffed against a prior source-controlled revision by looking up the
  actor's asset path, loading the prior revision of that path, and diffing
  both paths via the scene diff tool.
