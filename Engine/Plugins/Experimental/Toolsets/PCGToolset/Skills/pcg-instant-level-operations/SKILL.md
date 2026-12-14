---
name: pcg-instant-level-operations
description: "Use for quick, fire-and-forget batch operations: spatial placement of actors, actor transforms, or batch assets creation, spline shape or lines directly in the level. No graph authoring required — results appear immediately. Use this before reaching for a full PCG graph when the task is self-contained."
---

## Instant Fire-and-Forget PCG Operations

For quick procedural operations, you can use pre-built instant PCG graphs via the `RunPCGInstantGraph`
function in the PCG Spatial Toolset. These graphs execute asynchronously and are designed for common spatial, creation or transformation operations.

## Locating Instant Graphs

Instant graphs are PCG graphs whose names start with `Instant_`. Their location depends on the editor (UE or UEFN) and can change between versions.

- Last known location: `/PCGPrimitives/Instants/`. Try loading graphs from there first with `GetGraphSchema`.
- If that fails, search for PCG graph assets named `Instant_*`. The asset tools may not see plugin content, so a "does not exist" error doesn't mean the graphs are missing.
- Content Browser paths that start with `/All/...` are display names. Use the internal path in tool calls.
- Graphs prefixed `Input_` are helper subgraphs, not operations to run.

Usage:
- Use these for rapid iteration and common procedural tasks
- Use these as a linear chain of instant operations
- Insert in a series of linear operations
- Results appear in the scene automatically when generation completes, chaining operations requires previous operation to complete and succeed.
- Example: `RunPCGInstantGraph(InstantGraphObject, {{"ParamName": "ParamValue"}})`

## Workflow

1. **Understand** - Read the user's request. Load all relevant instants graphs with `GetGraphStructure`. Map the intent to available parameters prior execution. 

2. **Execute** -  Call `RunPCGInstantGraph`

## Constraints

** Refine Intent ** - Ask user to refine intent for instant operation(s) ONLY when parameters are undefined. Propose
options when possible. List only parameters requiring additional user's input with brief input examples based on their descriptions.

** Ask Confirmation ** - MUST ask for confirmation BEFORE executing any delete operations. When in doubt, ask user for confirmation.
