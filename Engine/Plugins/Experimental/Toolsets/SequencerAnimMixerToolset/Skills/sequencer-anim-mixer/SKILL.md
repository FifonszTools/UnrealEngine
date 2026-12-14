---
name: sequencer-anim-mixer
description: "Use this skill for the Sequencer Animation Mixer: managing layers, blending overlapping sections with transitions, adding CRs and decorations (mask, mirror, layer weight, root motion) to layers."
---

## Animation Mixer

Use layered animation when a skeletal-mesh binding needs overlapping clips,
layer weights, decorations, or Control Rig polish. A skeletal-animation track
is simpler for a single clip. The experimental Mixer plugin is unavailable in
UEFN; do not enable it or work around host restrictions there.

Discover the registered native Mixer APIs for layer, transition, decoration,
and channel operations. Their Python APIs are also available for scripts.
Native composite operations handle display-frame placement and hosted-section
setup. Native async operations await root-motion evaluation before completing;
use them when the next operation needs an evaluated pose. The same native
operations can be awaited from Python or called through MCP.

### Setup and layers

Validate that each animation uses the bound mesh's skeleton before adding it.
A mismatched skeleton can produce empty motion without an obvious failure.
Layers stack with the higher index evaluating on top. Each layer holds either
animation sections or one child track, never both.

Add a Control Rig to a layer with the Mixer's own Control Rig operation, which
assigns the rig class as it creates the child track. Creating a normal Control
Rig track makes a peer outside the mixer. Layered Control Rig insertion requires
Backwards Solve and rejects an incompatible rig before creating the track.
Verify the rig's layered state after adding it; an unknown state is not the same
as not layered.

### Transitions

Transitions are generated automatically where two sections on a layer overlap.
Change their configuration (changing a transition's type keeps blend data where
possible) rather than manually constructing or deleting them.

Each kind of layer item, such as a skeletal animation clip, a bus, a Stitch or
Generated Animation section, a Control Rig or a nested Mixer, has its own add
operation that sets it up the way the layer's add menu does. Add a clip at a
display-rate frame: it is placed at that final position, so transitions are
computed against the sections it actually overlaps. The layer index names an
existing layer, or equals the layer count to append one. Resizing a Mixer
animation section recomputes transitions. Confirm an expected transition
exists before configuring it.

For example, clips at frames 0-90 and 50-140 have a 50-90 overlap. Set both
ranges, then query the transition between those clips.

### Decorations

Discover compatible decoration classes before adding one. The decoration
workflow also initializes hosted sections for section-providing decorations.
A provider may decline section creation: check the returned sections before
accessing their channels.

Layer weights require explicit keys; adding the decoration does not animate
the weight. Animation masks select bones; mirroring and root-motion targeting
are separate operations. Root-motion targeting controls where motion ends up,
while root-motion settings control its extraction; both can coexist.

Keyable decoration settings may live on a hosted section or its channels,
rather than as properties on the decoration itself. Inspect the host and its
channel names before choosing property editing or channel defaults. Resolve
unexposed decoration classes by their reflected class paths; not every native
class has a Python module attribute.

### Evaluation and errors

Root-motion matching, clearing a match, recentering, and pose inspection must
operate in the sequence currently focused in Sequencer. Focus the appropriate
subsequence first. Await evaluation workflows before reading the skeletal
mesh: returning from a synchronous mutation does not mean its animation has
been evaluated later in the editor tick.

Check MCP errors before reading outputs. Native script errors and asynchronous
failures propagate through their respective error channels.
Validate created objects and query the resulting state before dependent edits.
