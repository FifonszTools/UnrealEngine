---
name: generate-widget-description-document
description: "Produce one self-contained description document of a UMG Widget Blueprint -- tree, properties, bindings, view models, and property-override chains, with every composed child widget expanded inline. Apply when asked to fully document or describe a widget."
---

## Goal
Produce ONE self-contained description document of a Widget Blueprint, with every composed
child widget expanded inline rather than left as a reference. This is analysis only: never
modify the widget, its Blueprint, or any source file.

## How to work
The widget static analysis functions are exposed to Python on
`unreal.get_editor_subsystem(unreal.WidgetBlueprintEditorSubsystem)`. Call them directly from a Python script and read each
function's docstring for its options. Ask for full detail: properties still at their class
default, and each widget's composed rendered colors. The defaults return a summary that
leaves both out.

Build the document in that same script and write it to disk from there. Never copy tool
output into the document by hand: a hand-copied row is how a value gets mislabeled and a
count comes out wrong. Counts come from the length of what was returned, and every value is
written exactly as the tool returned it.

## What a complete description contains
For the root and for every composed child:
- its parent class -- what kind of Widget Blueprint this is, not only what is inside it;
- the widget tree: each widget's name, class, depth and parent, its properties and slot
  properties, and its composed colors -- including every gap reported where a color could
  not be resolved;
- every property's override chain, the winning write for each property, and every flag;
- every connection (bindings, events, delegates), including unconnected and misconfigured
  ones and the fix each misconfigured one reports;
- the view model classes its bindings use;
- its Widget Animations: at least their name, length, and what they bind.

Render every row a tool returns. Don't summarize, filter to "the interesting ones", or
collapse a list into a count. When a tool reports fewer rows than are available, say so in
the document next to that section.

## Composed children don't expand themselves
Every analysis function covers one asset at a time. A widget in the tree whose class is not
a native engine class (its class path does not start with `/Script/`) is an instance of
another Widget Blueprint. Its own tree, properties and connections live in that asset and are
never pulled in automatically. Run the same analysis on that asset and place its section
where the parent references it. Repeat until every leaf is a native class. A native C++
UserWidget subclass with no generating asset is a legitimate leaf; record it as one.

Guard the walk with a depth cap and a set of visited assets. The engine does not compile a
widget that contains itself, so hitting the cap means something is wrong with the asset; say
so rather than pushing through.

## A child's member variables only show up on its parent
A plain Blueprint member variable on a UserWidget class (a label, a color) is not a node in
that class's own widget tree, so describing the child asset never shows it. When another
asset's tree contains an instance of that child, the description of that instance does
include the variable's value. While walking, record the values each instance of a composed
child sets -- the default-skipping view of that instance shows exactly these -- tagged with
the parent asset and widget name. Report
them in the child's own section under "Class-level variables observed via instantiation",
or write "None observed" when nothing was. This only covers values set on an instance the
document walked, so state that it is not exhaustive.

## Known blind spot
Logic in a Blueprint graph that writes into a composed child through its accessor functions
(for example, setting a child's text or color on construct) is not visible to these
functions. When the rendered result depends on it, note it in the document; reading the
graph itself is the only way to recover it.

## Done means
Every widget is either a native leaf or a composed child that has been expanded. Every
chain, winner, flag and connection the tools returned is in the document. Every asset states
its parent class and has its class-level variables section. Every caveat a tool reported is
carried into the document as written. Tell the user where the document was written. If
finishing required summarizing, truncating or skipping something, the document is not done.
