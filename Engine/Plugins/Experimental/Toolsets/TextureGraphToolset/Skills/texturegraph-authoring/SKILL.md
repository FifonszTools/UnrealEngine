---
name: texturegraph-authoring
description: "Creating, editing, wiring, baking, or inspecting a TextureGraph asset: the non-obvious pin, connection, and node behaviors that cause silent failures."
---

## Verify pin and enum names before wiring

Pin and enum names rarely match shader-graph shorthand (channel pins are full words; a constant
node's output is a dedicated value-out pin, not "Output"). Read a node's real pins, and an enum's
real values, before wiring or setting them. This is the most common cause of silent failed connections.

## Batch multi-node builds

Building a graph one call at a time is slow. Batch multi-node create-and-wire work through
one execute_python script, calling the tools with call_tool, in a single round-trip.

## Variant and reference pins are connection-driven

Variant pins (polymorphic scalar/color/vector/texture: inputs of Multiply/Lerp/MAD, an Output's
source) take their type and value from whatever feeds them. Setting a value does not write the pin;
a matching constant node is created and connected for you, replacing any existing source. Texture and
subgraph-reference pins are reference-driven: point them at an asset by path via the object-reference
source pin.

## Re-typing a connected variant pin drops its downstream links

A variant node's output type follows its inputs. Feed an input a different type than before and the
output re-types, its pins regenerate, and any connection leaving it is dropped. Nothing reports this
and an issues check will not catch it. After changing the type into an already-wired variant node,
re-read and reconnect. Re-setting the same type with a new value is safe.

## A failed pin set raises

A failed pin set raises rather than failing silently, so diagnose the error instead of proceeding
with an unset value. Usual cause: the pin name did not resolve (read the node's pins). For a variant
pin, a value that is not a scalar, color, or vector also fails. Re-setting a pin to its current value
is an idempotent success.

## The auto-created Output node

A new graph ships with one Output node already set to export. Repurpose it as your primary output or
remove it, or it bakes a stray texture.

## Output names stay in sync, but read them back

Both paths keep an Output node's display name and its baked filename aligned: configuring output
settings sets the base name and retitles the node, and renaming by node alias retitles the node and
updates the output name with it. Still take export names from the graph's outputs rather than a
filename you assume, because a second Output added to a graph is auto-suffixed, so the name you
asked for is not always the name you get. Name it before relying on it.

## Blend ignores its Mask pin by default

Blend ignores alpha by default (foreground alpha drives opacity), leaving the Mask pin inert. Turn
ignore-alpha off to blend by the Mask.

## Single-channel textures do not broadcast to RGB

A single-channel texture (e.g. one channel of an RGBA source) does not broadcast across channels in
channel-wise math. Expand it first by feeding the same source into all three color inputs of a
channel-combine node.

## Tiling a shape through Transform zeros its transparent background

Transform multiplies by source alpha, so a shape's alpha=0 background bakes to black. Force alpha to
1 first (max the shape against an opaque black color) before tiling.

## Noise is [0,1], not centered

Noise is 0..1 (midpoint 0.5), not signed. Subtracting 0.5 clips the lower half; center it with a
levels node instead.

## Check the graph for issues after editing

After editing, validate the graph: it reports errors and warnings (missing inputs, unsupported
types/materials, bad texture paths, subgraph problems) without a bake, so resolve what it reports.
It is the graph's own validation, so it will not flag logical mistakes like a dropped connection or
a defaulted pin.

## Verify the bake visually

A clean bake is not a correct one: a defaulted pin, the alpha trap, wrong scale, or one-sided noise
all bake without complaint. Inspect the baked texture before calling the task done.
