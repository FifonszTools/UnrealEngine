---
name: metasound-fundamentals
description: "Load first for any task authoring, inspecting, or editing a MetaSound: builder and pin identity, preset limits, discovery discipline, and what the other MetaSound skills cover."
---

## Builders are the working surface
A MetaSound on disk is not edited directly. Work happens through a builder, registered under a name
you choose, held by the editor for the rest of the session. Every operation re-resolves the live
builder from that name, so nothing is cached between calls and a name is safe to thread through a
long script. The name is yours to pick and is unrelated to the asset's path.

## Node and pin identity
Nodes are addressed by a readable ref that every read reports, like "WavePlayer_3f2a". A raw node id
works anywhere a ref does, and a graph input, output or variable is addressed by its own name rather
than a generated one. A ref is stable for as long as the node exists, and goes stale when it is
removed.

Pins are addressed by name on their owning node. Pin names vary by node class and by class version,
and are frequently not what the name suggests -- a mono wave player's audio output is not called
"Out". Read a node's interface before wiring it. Guessing pin names is the single most common cause
of a rejected connection that looks like something else. Where a node has exactly one pin on the
side you want, the name can be omitted.

## Presets are structurally read-only
A preset inherits its topology from a parent MetaSound. Only graph-input defaults can be overridden;
every structural operation is refused. If a task needs the structure changed, the parent is what
needs editing -- or the user wants a new graph rather than a preset. Say so rather than working
around the refusal.

## Some editors permit presets only
There, every tool that creates a non-preset asset or changes a graph's structure or pages is absent,
as are node discovery and graph inspection. What remains is the Presets skill's workflow, and the
other skills describe tools you will not find. If the tools you expect are missing, don't search for
them or approximate them: tell the user the editor does not allow it, and offer a preset of a built-in
MetaSound when that would serve the request.

## Batches apply in order and can stop partway
Every mutating tool takes a list. The whole list is validated before anything is applied, so a
malformed item applies nothing at all. But an item the engine refuses during the apply stops the
batch there and leaves the items before it applied -- the applied count can be anything from zero to
the whole list. Read it rather than assuming the call was all-or-nothing, and re-read the graph
before retrying, since part of what you sent is already on it.

## Discovery before assumption
For any "what exists?" question -- node classes, interfaces, data types, the pages a project declares,
the pins on this node -- query the registry rather than answering from memory. The registered set
changes as plugins and assets load, so a remembered list is stale by construction. What one *asset*
carries is a separate question, answered by reading the asset.

## A class name is not a label
The class triple is a registry key, not a description. Some classes register under a name copied
from an unrelated node, so matching on the name alone silently skips past a node that does exactly
what was asked for. Identify a class by its display name and description instead.

Display name is optional. It comes back empty for a class whose author never set one, and an empty
display name is also what makes the editor fall back to the class name -- so there it is the best
label available, not a missing one.

## Search returns one result per node, not one per variant
A class search collapses classes that differ only in the variant segment of their triple into a
single result carrying a variant list, because that segment is a data-type or channel-configuration
discriminator: Mono / Stereo / Quad on a wave player, Float / Audio / "Audio by Float" on a
multiply. Pick the variant whose type matches the pin it has to reach -- a mismatch surfaces as a
connection failure that reads like a pin-name problem -- and read the triple as the group's namespace
and name plus the variant you chose.

Search does not return pins. Describe the one class you settled on to get them, and do that before
wiring rather than guessing pin names. Do not describe every candidate to choose between them: the
variant list is what choosing is for.

A group's description comes from its best-ranked variant. Its display name is carried only where
every class in the group answers to it, so a family whose labels name the configuration comes back
with none -- read the group's name there, exactly as you would for an unlabelled class.

There is no per-variant prose: where a node family does describe each type separately it only restates
the variant name, which the list already gives you.

Nothing on this surface takes a version. Describing and adding both resolve the highest registered,
which is the only one the listing reports and the one to add; a group's major version is there to read,
not to quote back.

Some node families put the configuration in the name instead, one class per channel count or input
count -- the audio mixers, the crossfades. Those group on the shared prefix and come back with Suffixes
filled: the class name is the group's name and one suffix joined by a space, and the group's single
variant goes with it. Where a family uses both axes, as the crossfades do, you get one group per
variant, each listing its own input counts.

So a group always offers exactly one list to choose from. Suffixes empty means the name is already
whole and the variants are the choice; Suffixes filled means those are the choice and Variants holds
the one that applies to all of them. Never read anything out of a suffix to rebuild a triple -- join
it to the name and take the variant as given.

## Sibling skills
- **Workflows** -- choosing between authoring from scratch, presetting, inspecting, and editing in
  place, and the asset-forking trap that separates them. Read before starting any task.
- **Presets** -- making a preset of an existing MetaSound and retuning its input defaults.
- **Trigger topology** -- cycles, source start and finish lifecycle, and merging several triggers
  into one input.
- **Paged graphs** -- Default and Mobile variants of one asset, and how paging scopes every edit.
- **Recipes** -- named multi-node patterns worth reusing.
- **Performance** -- Fortnite ship-readiness rules and how to audit an existing asset.

## Out of scope
The toolset authors graph structure and values. It does not audition, render, or measure runtime cost,
and it does not edit the wave assets a graph references. If a task needs any of those, surface the
limit rather than approximating it.
