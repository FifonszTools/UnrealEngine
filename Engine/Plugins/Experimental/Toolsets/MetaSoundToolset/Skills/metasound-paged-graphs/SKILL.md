---
name: metasound-paged-graphs
description: "Default and Mobile pages on one MetaSound: how paging scopes every edit, diffing two pages, adding a Mobile variant, and per-page input defaults."
---

One MetaSound can carry several graphs, one per page; the runtime picks by platform. Pages are declared
project-wide, so a name means the same page on every asset. Fortnite uses two: Default, and Mobile --
which Switch shares.

## Two questions, answered in different places
Pages cross the API as names, never ids. "What pages exist" splits in two: what the project declares,
and so can be added, comes from discovery; what one asset carries rides on every graph record as
Pages, with BuildPage naming where edits land. Never call just to find out where you are.

## Every edit lands on one page
Chosen at attach, moved only by an explicit switch. Adding, removing, wiring, node defaults and
layout all follow it.

Attach requires a page instead of inheriting one: the page a builder arrives on differs by whether the
asset is open, was opened earlier, or never has been, and you cannot tell which from here. Pass
"Default" unless the asset is paged.

A mutator's page is checked, never applied -- a wrong page fails the call rather than switching. Use it
as a guardrail on a paged asset. Switching is separate and deliberate, and an open editor follows it.

Every batch result names the page it landed on. Read it rather than assuming a batch went where the
last one did.

Commit covers every page at once; there is no per-page save. So editing part of one page, switching,
editing another, then committing once is legitimate -- but the switch is silent, so state the page on
each mutator when working that way.

## Reading another page
Page-scoped reads resolve the page directly, so reading Mobile while targeting Default leaves the
builder alone. Topology, node ids, variables and graph-input defaults are per page; graph outputs and
interfaces are not.

Re-read refs per page. Duplicating a page copies every node id, so a ref often resolves against its
duplicate -- an independently built page gives equivalent nodes unrelated ids.

A diff matches by class, not id, since the independently-built case is the one worth answering. Counts
are significant: ten wave players against four reports six extras. It tells you how many differ, not
which.

## Adding a Mobile page
Anything the project declares but Pages omits can be added. Duplicating the latest page is the normal
move: Mobile starts as Default's graph, which you then make cheaper. Duplicate, switch, prune or swap
for cost, commit.

Duplication copies topology but not graph-input defaults. Default cannot be removed, and removing the
targeted page moves the builder to an adjacent one silently -- read the next result's BuildPage.

Adding and removing are refused on presets; switching is not.

## Per-page input defaults
The common Mobile optimization is a different value, not a different graph: a cheaper wave asset, a
trimmed voice count, a narrower channel format. Each default names its own page and writes there
without moving the builder, so one call can span pages. Empty follows the targeted page. Node-pin
defaults have no paged form and ignore it.

## Before calling a member unused
An input, output or variable unreferenced on the page you are reading may still drive another page, and
may hold a per-page default even where nothing references it. Check every page before recommending
removal -- the most frequent source of a wrong "dead member" finding.
