---
name: metasound-recipes
description: "Named multi-node MetaSound patterns worth reusing, such as random one-shot layers fired at randomised intervals over a looping ambient bed."
---

Named multi-node patterns. Each names nodes and node classes, never pin names -- pin names vary by
class and version, so read each node's interface before wiring it.

## Random one-shot layers over a looping bed
For a looping ambience with sporadic one-shots fired at random intervals on top: distant thunder,
fluttering wings, sparse percussive detail. One chain per layer.

The cycle, in order:

1. **A trigger-typed graph variable**, one per layer, named for that layer. This is what breaks the
   feedback loop later.
2. **A Trigger Any with two inputs**, whose output starts the delay in step 4. One input takes the
   source's start trigger, which kicks the very first cycle; the other takes the delayed variable read
   from step 6, which kicks every cycle after that. Both are needed: without the merge the layer either
   never starts or never repeats, because an input pin accepts only one edge.
3. **A random float** producing this cycle's interval, its range set by the user. Trigger it from the
   same merge output, so the interval is re-rolled every cycle rather than locked to whatever the first
   roll produced. Skipping the re-roll is what makes a "random" layer sound metronomic.
4. **A trigger delay**, started by the merge output, whose duration comes from the random float. The
   duration input is time-typed and the random float is float-typed; these do not connect directly, and
   the engine refuses the edge. Insert a float-to-time conversion between them.
5. **The layer's behaviour** -- a wave player, an envelope gate, a synthesised one-shot -- fired by the
   delay's output.
6. **A set of the variable** from the layer's completion trigger, and a **delayed get** of the same
   variable feeding back into the merge in step 2. The delayed read is the cycle break; a direct edge
   from completion back to the merge is a same-block cycle the engine rejects at build.

For several parallel layers, repeat with a distinct variable per layer and sum their audio at the bed's
mixer. The source's start trigger can feed every layer's merge -- one output fans out to many inputs,
since the one-edge rule applies per input.
