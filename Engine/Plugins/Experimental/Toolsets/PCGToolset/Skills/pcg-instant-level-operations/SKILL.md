---
name: pcg-instant-level-operations
description: "Use for quick batch operations such as placing or transforming actors, creating assets, or drawing spline shapes or lines directly in the level. For self-contained tasks, try an instant graph before authoring a full PCG graph."
---

# Instant PCG Operations

Use `RunPCGInstantGraph` in the PCG Spatial Toolset to run a prebuilt graph asynchronously. Results appear when generation completes.

## Locating Instant Graphs

Instant graphs are PCG graphs whose names start with `Instant_`. Their location depends on the editor (UE or UEFN) and can change between versions.

- Look in `/PCGPrimitives/Instants/` first. Use `GetGraphSchema` to inspect a candidate graph's parameters.
- If that fails, search for PCG graph assets named `Instant_*`. The asset tools may not see plugin content, so a "does not exist" error doesn't mean the graphs are missing.
- Content Browser paths that start with `/All/...` are display names. Use the internal path in tool calls.
- Skip `Input_` graphs. They are helper subgraphs.

## Workflow

1. **Understand** the request. Inspect the relevant instant graphs with `GetGraphStructure` and map the request to the available parameters.
2. **Execute** the chosen graph with `RunPCGInstantGraph(InstantGraphObject, {"ParamName": "ParamValue"})`.
3. When chaining operations, wait for each operation to finish and check that it succeeded before starting the next.

In an editor Python coroutine, pass the graph and a dictionary of string keys and values to the PCG editor subsystem.

```python
pcg = unreal.get_editor_subsystem(unreal.PCGEditorSubsystem)
messages = await pcg.execute_transient_graph_async(graph, params)
```

## Constraints

- **Clarify missing parameters.** Ask only for values that need user input. Where possible, suggest options and brief examples based on the parameter descriptions.
- **Confirm deletions.** Always ask for confirmation before executing a delete operation. When in doubt, ask for confirmation.
