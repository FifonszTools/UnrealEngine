---
name: metasound-workflows
description: "Choosing between authoring a MetaSound from scratch, presetting one, inspecting one, or editing one in place -- and why building from an attached asset silently forks a duplicate."
---

Commit to one of four paths before touching anything. They use different verbs, and the wrong pairing
fails silently rather than erroring. If the request doesn't make the path obvious, ask.
In an editor that permits presets only, the preset path is the only one; retuning an existing preset
is the edit path applied to a preset.

## The four paths

- **From scratch** -- a new Source or Patch whose topology you define. Create a builder for the kind
  and audio format the user asked for, add and wire nodes, arrange the graph, then build it to a new
  asset.
- **Preset of an existing** -- reference a parent asset and override its graph-input defaults only.
  Topology is inherited and refused for editing. Create a preset builder, set the defaults, build.
  Skip arranging the graph; the layout comes from the parent.
- **Inspect an existing asset** -- a read-only walk of what is already on disk. Attach a builder to
  the asset, enumerate its nodes and connections, then read per-node pin detail as needed. Nothing is
  saved and nothing should be.
- **Edit an existing asset** -- change an on-disk graph and save it back. Attach a builder, discover
  the existing topology before mutating it, mutate, then commit.

## The trap that makes this a decision rather than a preference

Two verb pairs look interchangeable and are not:

- Creating a builder and then **building to an asset** always produces a *new* asset at the path you
  name.
- Attaching a builder to an asset and then **committing** writes back to *that* asset.

Building from an attached builder is the failure case: it succeeds, spawns a second asset, and leaves
the original untouched. Nothing reports a problem -- the user discovers a duplicate later. Never build
from a builder you attached, and never expect a commit from a builder you created fresh.

## Ordering that matters within a path

- Ask the user for the audio format and whether the source is one-shot or looping. Don't default
  them; both are baked into the builder at creation and both change what the graph must wire.
- Reach interface-provided nodes -- a source's audio output, its start and finish triggers -- by
  asking the builder which interfaces it declares and then looking up the nodes each contributes.
  Adding a graph output of the same name creates a second, unconnected node instead of finding the
  existing one.
- Wire the audio path first, then the trigger path. The trigger skill covers what a source must wire
  to make sound at all and to release its voice.
- Arrange a graph you authored before building or committing it: nodes added through a builder stack
  in one column until arranged. That covers an asset you built earlier and then attached to. Never
  arrange an asset someone laid out by hand, however large the edit: arranging discards their node
  positions, even though each comment box keeps its members and is refit around them.

## Clean up failed attempts
A node that could not be wired still bakes into the saved asset; there is no dead-code elimination.
Remove it before trying a different approach. When the problem is the edge rather than the node --
most often a wrong producer feeding an interface-provided output that cannot itself be removed --
clear what feeds the target pin and reconnect, rather than deleting the output.
