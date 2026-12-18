---
name: umg-basics
description: "Provides guidance on creating and editing UMG Widget Blueprints in Unreal Engine. Apply this skill whenever building or modifying widget trees, slots, or UI components."
---

PROPERTY NAMES
- Widget, slot, and UI-component property names vary per class and cannot be
  guessed. Call ObjectTools.list_properties on the object first, then read or
  write with get_properties / set_properties using those exact names.
- The Slot pointer on a widget carries its layout (padding, alignment, anchors);
  read and write it the same way.

LISTS AND REPEATED CONTENT
- One entry widget per item of a data array goes in a ListView (TileView for a grid,
  TreeView for a hierarchy), not in a VerticalBox/HorizontalBox/WrapBox filled from the
  graph with CreateWidget + AddChild in a loop. List views virtualize and pool entries,
  handle scrolling and selection, and take an array of items or ViewModels directly.
- Create the entry Widget Blueprint first; it must implement the User Object List Entry
  interface. Set it as the list view's Entry Widget Class.
- Space entries with the list view's entry spacing properties (e.g. VerticalEntrySpacing),
  not by setting padding on each entry.
- Use a plain panel only for a small, fixed set of children authored in the tree.
- For ViewModel-driven lists, follow the mvvm-widget-binding skill (Viewmodel Extension).

TREE VS. NAMED SLOTS
- CreateAndAddWidget places a widget as a panel child. Named slot content is separate from
  the tree hierarchy - use SetNamedSlotContent for it.

COMPILING
- Compile with BlueprintToolset.CompileBlueprint once the tree and properties are set, then
  save separately via AssetTools.save_asset. It returns every compiler error and warning.
- Until a widget blueprint is first opened in its editor, the compiler reports a missing
  BindWidget as a warning. Pass bWarningsAsErrors=true to fail the compile on it.

EVENTS
- Use BindToEventProperty for binding to blueprint events on a widget. Just pass 
  the required parameters and it will create the event, no need for extra nodes. 
  Examples include UButton::OnClicked / OnPressed / OnReleased / OnHovered / OnUnhovered, 
  UCheckBox::OnCheckStateChanged, USlider::OnValueChanged
