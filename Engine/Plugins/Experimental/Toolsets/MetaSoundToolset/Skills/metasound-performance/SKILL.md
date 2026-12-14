---
name: metasound-performance
description: "Fortnite ship-readiness for a MetaSound: wave player counts, subgraph nesting, paging to scale for mobile, channel formats, and pre-submit cleanup. Load when auditing or optimising an asset."
---

Fortnite ships across a wide hardware range, with mobile and Switch as the constrained floor. Expensive
sounds are fine when they earn their cost; everything else should take the easy wins. Source of truth
is the Fortnite MetaSound Content Performance Guidelines page on Confluence -- cite it when the user
wants the rationale or wants to share guidance onward.

## Wave players -- the highest-impact area
Decoding wave assets is the most expensive thing a graph does.

- Limit how many wave players are *active*. A graph may host any number on one voice, but every active
  one is paid for.
- Stop them when they become inaudible. One running silently -- mixed out, miswired, never gated off --
  is pure waste. The editor's relative render cost readout during preview reflects the live count; its
  floor is one even with none active, so anything above that is real.
- One MetaSound, one purpose. Bundling unrelated sounds into a single multi-trigger graph compiles
  slower at runtime, pressures the operator cache, and is harder to lifecycle-manage. Cache misses land
  during heavy combat, which is the worst moment to pay for instantiation.

## Subgraphs
Nesting buys modularity and costs operator instantiation, parameter passing, and allocation -- small
individually, large at scale.

- Flatten unless reuse or genuine abstraction earns the layer.
- Avoid wrapper subgraphs holding one or two nodes purely to tidy the parent.
- Prefer a Patch over a Source when the graph is being used as a subgraph; a Source additionally pays
  I/O and interface binding.
- Reduce a subgraph's inputs and outputs. Each one adds runtime binding and operator-graph complexity,
  and the cost scales with nesting depth.
- Don't nest more than one layer deep. You may have subgraphs; your subgraphs shouldn't.
- Watch for the same logic duplicated across parallel subgraphs -- shared pitch, volume, and selection
  logic in two near-identical children is a flattening opportunity.

## Pages are the primary scaling tool
Paging is how one asset serves both ends of the hardware range. The paged graphs skill covers the
mechanics; what matters here is what to change on the cheaper page:

- Fewer wave-asset variations. Ten explosion variants on Default might become four on Mobile. There is
  no fixed ratio -- it depends on play frequency and how distinguishable the variants actually are.
- Narrower channel formats.
- Non-critical processing removed: filters, noise generators, ornamentation.
- Cheaper substitutes for expensive subgraphs.

## Channel format is not a blanket rule
Downgrading surround to stereo is a *Mobile-page tactic*, not a general recommendation, and treating it
as one is a known failure mode.

First-person and local-only sources legitimately benefit from surround: the listener is at the source,
so the surround channels carry authored spatial body -- room reflection, a shell ejecting to one side,
mechanical detail behind the head. Downgrading those on Default loses authored content.

Surround is overkill only when the channels are demonstrably redundant, such as all channels driven by
the same signal, or surrounds carrying a near-duplicate of the front bus with a gain offset. That is
the evidence bar. Until it's met, ask whether the channels carry distinct content per channel and frame
it as a question rather than a finding. On the Mobile page the calculus changes and paging down is
appropriate regardless.

## Cleanup before submitting
- **Remove every print-log node.** Unlike Blueprint, these are *not* stripped from Test or Shipping. A
  forgotten one spams the log for a whole build and can block QA and profiling for everyone. Never
  trigger one at block rate.
- **Remove unused nodes.** Graphs are interpreted at runtime with no dead-code elimination; a
  disconnected chunk still instantiates and holds memory.
- **Remove unused inputs, outputs, variables, and interfaces.** Asset references on members load into
  memory even when nothing uses them. Check every page first -- see the paged graphs skill.
- **Avoid constructor inputs on Sources used as presets** unless genuinely needed. They bake in at build
  time and can't change without rebuilding the operator, which defeats the operator cache the whole
  optimization strategy rests on.

## Auditing an existing asset
Inspect it read-only, enumerate its pages before making any page-related claim, then walk this skill's
sections against what you find. Order findings by impact, and keep two buckets strictly separate:
confirmed findings, and candidates that still need the author's intent confirmed. Cite the section each
finding comes from. Promoting a candidate into the confirmed bucket is how wrong recommendations get
made.

## Recurring failure modes -- read before each audit
- Making a page claim without enumerating pages first. Page contents are observable; guessing isn't
  warranted.
- Recommending a surround downgrade on a first-person or local source without evidence the channels are
  redundant.
- Calling an input or variable dead after inspecting one page.
- Counting opaque-named child graphs and recommending action without checking whether each is a Patch
  or a Source -- the cost difference is the whole point.
- A confident tone on an inference that depends on authorial intent. Phrase those as verification asks.
