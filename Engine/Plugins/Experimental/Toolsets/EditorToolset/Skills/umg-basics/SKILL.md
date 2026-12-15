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

TREE VS. NAMED SLOTS
- CreateAndAddWidget places a widget as a panel child. Named slot content is separate from
  the tree hierarchy - use SetNamedSlotContent for it.

COMPILING
- Compile with CompileWidgetBlueprint once the tree and properties are set, then
  save separately via AssetTools.save_asset.

EVENTS
- Use BindToEventProperty for binding to blueprint events on a widget. Just pass 
  the required parameters and it will create the event, no need for extra nodes. 
  Examples include UButton::OnClicked / OnPressed / OnReleased / OnHovered / OnUnhovered, 
  UCheckBox::OnCheckStateChanged, USlider::OnValueChanged
