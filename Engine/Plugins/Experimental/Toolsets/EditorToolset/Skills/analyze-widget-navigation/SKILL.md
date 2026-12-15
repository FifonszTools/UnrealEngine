---
name: analyze-widget-navigation
description: "Explain how focus and navigation move through a UMG widget or C++ UUserWidget, as a Mermaid flow diagram plus narrative. Triggers on: focus order, what gets focus first, why does the controller go to the wrong widget."
---

## Goal
Statically analyze the navigation/focus flow of a UMG widget — a C++ UUserWidget
subclass or a Widget Blueprint asset — and produce two deliverables:
  1. A **Navigation Flow Diagram** as a Mermaid `flowchart` in a fenced ```mermaid block.
  2. A **narrative** explaining where focus starts and how it moves between widgets.

This is analysis-only. NEVER modify the widget, its blueprint, or any source file.

Toolsets and subsystems used
----------------------------
  UMGEditor.WidgetBlueprintEditorSubsystem
  BlueprintToolset   (for Widget Blueprint graphs/parent)
  BlueprintDslToolset   (Graph DSL tools for Blueprint assets, to read Widget Blueprint graphs as text)
  Plus Grep / Read over the engine source for C++ classes.

The WidgetBlueprintEditorSubsystem tools are also Python-callable on the editor subsystem, with
snake_case names, which suits reading many widgets in one step:
  subsystem = unreal.get_editor_subsystem(unreal.WidgetBlueprintEditorSubsystem)
  tree = subsystem.get_widgets(widget_blueprint)
  doc = subsystem.get_container_widget_navigation_doc(widget_class)
A failure raises an exception there.

---

## Why this is hard (read first)
A widget's navigation behavior is NOT defined by the leaf asset alone. It is the sum of
behavior inherited up the ENTIRE class chain (C++ and Blueprint), plus runtime input
interception. You MUST inspect every ancestor up to UUserWidget/UWidget. Skipping a parent
class is the most common cause of a wrong analysis.

Four interacting systems decide focus and navigation. Evaluate all four for every class in
the chain:

### 1. CommonUI (highest-level intent)
Header: Engine/Plugins/Runtime/CommonUI/Source/CommonUI/Public/CommonActivatableWidget.h
- If the class (or ANY ancestor) derives from UCommonActivatableWidget, activation drives the
  whole flow. When the widget activates, it explicitly sets focus to its desired focus target.
- Desired focus target resolves via GetDesiredFocusTarget(), which dispatches to:
    * C++ override  NativeGetDesiredFocusTarget()  — find with Grep over the class .cpp/.h.
    * Blueprint event  BP_GetDesiredFocusTarget  — find with BlueprintDslToolset.Read and look
      for an override of that event returning a widget.
  Examine the implementation carefully: it tells you the INITIAL focused widget.
- Focus-related UPROPERTYs to read (on the class CDO / defaults):
    * bSupportsActivationFocus (default true) — if false, activation does not move focus.
    * bAutoRestoreFocus (default false) — if true, restores the last focused descendant on
      reactivation; GetDesiredFocusTarget is only the fallback when no cached target exists.
    * bIsModal — traps navigation inside this widget (focus cannot escape to ancestors).
    * bIsBackHandler — consumes the Back action.

### 2. Slate (low-level routing, C++ only)
Header: Engine/Source/Runtime/SlateCore/Public/Widgets/SWidget.h
For each widget, find the backing S-widget (e.g. the SWidget subclass a UWidget builds) and
check for OVERRIDES of these — they only matter if overridden (not the SWidget base impl):
    * OnNavigation        — returns FNavigationReply; dictates custom directional routing.
    * OnFocusReceived / OnFocusLost / OnFocusChanging — side effects on focus changes.
    * SupportsKeyboardFocus — if false, the widget is skipped by navigation.
FNavigationReply rules (Engine/Source/Runtime/SlateCore/Public/Input/NavigationReply.h):
  Explicit / Custom / CustomBoundary / Wrap / Stop / Escape — note which is returned.
Also search (C++ AND Blueprint graphs) for direct focus calls that bypass normal routing:
    * FSlateApplication::SetUserFocus / SetKeyboardFocus
      (Engine/Source/Runtime/Slate/Public/Framework/Application/SlateApplication.h)

### 3. UMG (per-widget configuration)
Header: Engine/Source/Runtime/UMG/Public/Components/Widget.h
- UWidget::Navigation (UWidgetNavigation, Widget.h:465). Read per-direction rules in
  Blueprint/WidgetNavigation.h: FWidgetNavigationData for Up/Down/Left/Right/Next/Previous,
  each with an EUINavigationRule (Escape/Explicit/Wrap/Stop/Custom/CustomBoundary) and a target
  widget name. This is the explicit nav graph the designer set up.
- UMG focus calls in C++ or BP graphs: SetUserFocus / SetFocus / SetKeyboardFocus (Widget.h:659-684).
- Container child order is the default Tab/directional order, but DO NOT infer container behavior
  by hand — call GetContainerWidgetNavigationDoc (see procedure) for the authoritative answer.

### 4. Input pre-processors (C++ only, global priority)
Header: Engine/Source/Runtime/Slate/Public/Framework/Application/IInputProcessor.h
A registered IInputProcessor sees input BEFORE focus routing and can consume it. Search the
widget's owning module(s) for IInputProcessor subclasses and for
FSlateApplication::RegisterInputPreProcessor calls. If one exists and is active for this UI,
it takes priority over everything above — call this out prominently.

---

## Procedure

### Step 1 — Resolve target and build the full class chain
- Widget Blueprint asset: call WidgetBlueprintEditorSubsystem.GetWidgets(widgetBlueprint=...) to get the tree and
  FUMGWidgetBlueprintInfo (ParentClass, RootWidgetClass, InheritedWidgetCount). Use
  BlueprintToolset.GetParent to climb each Blueprint layer.
- C++ class: Grep/Read the header to find its parent, and repeat upward.
- Continue until you reach UUserWidget / UWidget. List the ORDERED chain (leaf → root). State
  for each link whether it is a Blueprint or C++ class. Inspect EVERY class — do not stop early.

### Step 2 — Probe the four systems for each class in the chain
For each class, in this order: CommonUI → Slate → UMG → IInputProcessor (see definitions above).
- C++ classes: use Grep (for the symbols/overrides) and Read (to understand the implementation).
- Blueprint classes: use BlueprintDslToolset.Read(AssetPath=..., Scope="") to read the whole
  Blueprint as canonical DSL (or Scope set to one graph name; call BlueprintDslToolset.Docs first
  if you need the DSL format) to find BP_GetDesiredFocusTarget overrides and
  SetFocus/SetUserFocus/SetKeyboardFocus calls.
- Read CDO/default values for the CommonUI focus properties.

### Step 3 — Per-container navigation docs
For the root widget and EVERY container widget in the tree — both layout panels
(FUMGWidgetClassEntry.bIsPanel via GetWidgetClassInfo tells you which classes are panels) and
list views (UListView/UTileView/UTreeView and other UListViewBase subclasses) — call
WidgetBlueprintEditorSubsystem.GetContainerWidgetNavigationDoc(widgetClass=...). Fold its ChildFocusPolicy,
RelatedProperties, and Notes into your model. These describe how each container passes,
gates, or scrolls focus among its children.

### Step 4 — Determine the entry (initial) focus
- If any class in the chain is a UCommonActivatableWidget AND bSupportsActivationFocus is true:
  initial focus = bAutoRestoreFocus ? (cached last-focused descendant, fallback to
  GetDesiredFocusTarget) : GetDesiredFocusTarget result.
- Otherwise, if the UUserWidget has DesiredFocusWidget set: receiving focus forwards it to that
  widget (UUserWidget::NativeOnFocusReceived).
- Otherwise: the first focusable widget in child order, honoring each widget's UWidgetNavigation
  and the panels' GetContainerWidgetNavigationDoc policies.
- Note global overrides: bIsModal traps navigation inside the widget; an active IInputProcessor
  may intercept input before any of this resolves.

### Step 5 — Emit the Navigation Flow Diagram (Mermaid)
Output a ```mermaid `flowchart TD` (or LR) where:
  - Nodes = widgets (use the widget variable name; include class in the label).
  - Mark the INITIAL-focus node distinctly (e.g. a note or a `:::initial` class + classDef).
  - Solid edges (-->) = directional/Tab navigation between widgets; label with the direction
    and the EUINavigationRule when not the default (e.g. `-- Right (Explicit) -->`).
  - Dashed edges (-.->) = programmatic redirects: GetDesiredFocusTarget result and explicit
    SetUserFocus/SetFocus calls. Label them (e.g. `-. GetDesiredFocusTarget .->`).
  - Annotate boundary behavior (Wrap / Stop / Escape) on the relevant panel/edge.
  - If an IInputProcessor is active, add a clearly-labeled note node indicating it intercepts
    input first.
Keep node ids alphanumeric/underscore (sanitize widget names) so the diagram parses.

### Step 6 — Emit the narrative
Plain prose covering:
  - The class chain and which class contributes which navigation behavior.
  - Where focus starts and WHY (which system won), referencing the resolved GetDesiredFocusTarget
    / restore logic when applicable.
  - How focus moves for each direction (Up/Down/Left/Right/Next/Previous), including escapes
    past panel boundaries.
  - Which system takes precedence at each decision point (input processor > activation focus >
    Slate OnNavigation override > UMG Navigation rules > default child-order traversal).
  - Gotchas: surface FUMGNavigationDoc.Notes (from GetContainerWidgetNavigationDoc), modal trapping, ancestor GetDesiredFocusTarget
    overriding a child's UMG Navigation, and Escape rules bubbling to ancestors.

---

## Key precedence (apply consistently)
1. Active IInputProcessor (consumes input before routing).
2. CommonUI activation focus (GetDesiredFocusTarget / auto-restore), and bIsModal trapping.
3. Slate OnNavigation / OnFocusReceived overrides (custom FNavigationReply).
4. UMG UWidgetNavigation explicit per-direction rules.
5. Default child-order traversal within containers (per GetContainerWidgetNavigationDoc).

## Common Gotchas
- Do NOT analyze only the leaf asset — a parent class often defines GetDesiredFocusTarget or an
  OnNavigation override that overrides everything the child set up.
- A Slate override is only meaningful if it differs from the SWidget base implementation; an
  unoverridden virtual contributes nothing — say so rather than inventing behavior.
- bAutoRestoreFocus means GetDesiredFocusTarget is only the fallback; the real initial focus may
  be a previously-focused descendant that cannot be known statically — state this explicitly.
- EUINavigationRule Escape lets navigation bubble PAST a panel boundary to an ancestor; Stop
  blocks it; Wrap cycles within the boundary.
- IInputProcessors are C++-only and not Blueprint-exposed; only look for them in C++.
