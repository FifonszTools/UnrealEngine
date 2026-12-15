---
name: blueprint-basics
description: "Provides guidance on creating and editing Blueprints in Unreal Engine. Apply this skill whenever creating, modifying, or reviewing Blueprint assets."
---

READING GRAPHS
- Use the DSL to read a graph as text; this is the natural way to understand
  logic before modifying it. Read one entry (an event or function) at a time
  to isolate one event chain from a large Event Graph.
- Use the node query tools (FindNodes, GetNodeInfos, GetConnectedSubgraph)
  when you need to locate specific nodes rather than read the whole graph.

WRITING GRAPHS
- Every graph edit goes through the DSL: read the graph as text, edit the
  text, write it back. A pin default, a connection, a single node, a note and
  a comment box are all text edits; for a small change, Edit replaces just the
  text you name. Statements whose text you leave alone keep their existing
  nodes and layout, so a careful text edit is also a careful graph edit.
- Entries and declarations (events, functions, variables, parameters,
  dispatchers, timelines) have their own tools, such as AddEvent and
  AddFunctionGraph; the DSL then fills in their bodies.
- A Write scoped to one entry moves nothing outside that entry, though it
  can lay out that entry's own nodes again. A Write without an entry scope
  can lay out every entry in the graph again, so scope a Write to the entry
  you changed. To set a position, read with bIncludePositions and edit the
  statement's :!pos.
- If reading fails, or writing rejects a statement it cannot recreate, the
  error names the construct; change the text rather than the graph.
- Never guess node references or pin names; look them up with FindNodeReferences
  and GetNodeTypePins and confirm the exact spelling before writing DSL.
- Use function graphs for logic that returns values or needs to be reused;
  keep the Event Graph for event-driven and async logic.
- Only compile once all graph modifications for a logical unit are complete.

DOCUMENTING GRAPHS
- ';' comments PERSIST in the graph - use them freely so the logic reads
  clearly to a human opening the Blueprint later. An own-line ';' becomes a
  titled comment box around the statements that follow it; a trailing ';' on a
  statement becomes that node's note bubble. Prefer a titled box to leaving a
  block of related logic unlabeled. Full syntax (colors, multi-line labels,
  explicit notes) is in the DSL reference.

BATCH OPERATIONS
- For work that spans multiple assets (creating many Blueprints, adding variables
  in bulk, reparenting), write one execute_python script that calls the tools with
  call_tool, instead of making many individual tool calls.

COMMON GOTCHAS
- Pure node outputs are not cached: each wire connected to a pure node output
  reruns the calculation. Store the result in a variable if used more than once.
- Casting to a Blueprint creates a hard load dependency: all assets that Blueprint
  references load into memory even if the cast fails. Prefer interfaces for loose coupling.
- The Blueprint must be compiled before structural changes take effect. Added or
  removed components, new variables, and function signature changes won't appear
  on the CDO or on newly spawned instances until the next compile.
- Runtime physics operations require Movable component mobility. Components inherit
  a default mobility that is often Static; set mobility to Movable before enabling
  simulation or applying impulses, or the call is rejected at runtime.
