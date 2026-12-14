---
name: metasound-trigger-topology
description: "Wiring MetaSound triggers: breaking feedback cycles, a source's start and finish lifecycle, merging several triggers into one input, and graph variable chain pins."
---

## Cycles are rejected at build, not at connect
Individual connections succeed even when the resulting graph contains a cycle. The engine only refuses
at build time, so a cyclic graph looks fine right up until the last step. Retrying the build does not
help -- the topology is the fix, and it has to be planned before wiring starts.

Two break strategies, one per domain:

- **Audio feedback** -- delay lines, resonators, anything routing a signal back on itself. Insert a
  delayed-get audio node inside the loop.
- **Trigger feedback** -- a downstream node's completion needs to re-fire something upstream. Declare
  a graph variable of trigger type, set it from the downstream node, and read it with a *delayed* get
  to drive the upstream one. The delayed read is what breaks the block; a same-block read plus a
  feedback edge is still a cycle.

Variable accessor and mutator classes have dedicated operations and cannot be added the way ordinary
nodes are. A class search hides them by default for exactly that reason; they appear only if you
widen it to include non-addable classes, and adding one from there is a dead end.

## Variable get and set nodes carry two pin pairs
Each exposes a data pin matching the variable's declared type, and a separate chain pin whose type
reads as the data type suffixed with "Variable". The chain pin is engine bookkeeping between
successive variable nodes -- leave it alone. Connect producers and consumers to the data pin. Wiring
a chain output into an ordinary input is the canonical way to produce a data-type mismatch that reads
as a mystery.

## A source has two lifecycle triggers and both matter

- **Start.** The runtime fires the source's start trigger once when playback begins. Anything
  trigger-driven -- wave players, delays, envelopes -- needs it, directly or through a merge. Without
  it, the source is silent apart from whatever generators run unconditionally. Looping sources need it
  too; a loop has to begin somewhere.
- **Finish.** A one-shot source must drive its finish trigger from the audio actually finishing.
  Nothing driving it means the voice never releases and occupies a slot indefinitely. With a single
  layer, wire that layer's completion trigger straight in. With several layers, gate them through an
  accumulating merge so the source reports finished only once every layer has. A looping source needs
  no finish wiring at all.

Find both by asking the builder which interfaces it declares, then reading the nodes each contributes.
Read their pin names rather than assuming them.

## Merging triggers -- an input pin accepts exactly one edge
When several triggers must drive the same input, they cannot all be wired to it; the second edge is
refused. Two combinators, opposite logic:

- **Trigger Any** -- fires when *any* input fires. Use it when several unrelated sources should each
  kick the same downstream node.
- **Trigger Accumulate** -- fires once *all* inputs have fired at least once. Use it to wait for
  several things to complete, which is the multi-layer finish case above.

Both come in numbered variants; find the arity you need by searching the registry.

The one-edge rule is per *input*, not per output. A single trigger output fans out to as many inputs
as needed, so a source's start trigger can feed one merge per layer without an extra combinator.

## Sentinel values worth knowing
A repeating trigger's repeat count treats zero as "indefinitely". A negative value is not a synonym --
it yields no emissions at all. When a numeric parameter plausibly has an edge case like this, verify
before building on it.
