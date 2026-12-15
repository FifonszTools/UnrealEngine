---
name: slate-inspector-input-simulation
description: "Deprecated: use WidgetFinder and WidgetExecutor tools instead since this toolset will soon be removed. Explains when to use the Slate Inspector toolset's composite input tools (Click, PressKey) and when the split press and release tools (MouseDown/MouseUp, KeyDown/KeyUp) are appropriate. Apply this skill whenever simulating or testing UI input through the Slate Inspector toolset."
---

DEPRECATED
- The Slate Inspector toolset will soon be removed. Use WidgetFinder to read the UI and
  WidgetExecutor to act on it. The guidance below only applies to code still calling this toolset.

COMPOSITE TOOLS FIRST
- For tests and ordinary input simulation use the tools that press and release in
  one call: Click for the mouse, PressKey for keyboard and gamepad keys, Type for
  text, Drag for a press-move-release path, Scroll for the wheel. Each leaves Slate
  as it found it, so later calls and the user's own input are unaffected.
- In CommonUI menus a gamepad key press is what switches the UI to gamepad mode;
  stick input alone does not. Send one PressKey with a gamepad key before relying
  on AnalogInput to navigate.

SPLIT TOOLS ARE FOR DEBUGGING
- MouseDown/MouseUp, KeyDown/KeyUp and TouchStart/TouchEnd exist to inspect what
  happens between the two halves of an interaction: pressed visuals, hover while a
  button is held, drag detection, mouse capture, key auto-repeat, focus moving on
  press rather than release. Reach for them only when the question is about one
  half; for anything else the composite tool is the right call.
- Between the halves the editor is in a transient state: a held button keeps mouse
  capture on its widget (in PIE the game viewport receives no input), a held key
  keeps repeating for the focused widget. Send the matching release in the same
  sequence and do not interleave unrelated tools while something is held.
- If a sequence is interrupted, call ReleaseHeldInput. The toolset also releases
  held buttons and fingers on its own after a long inactivity timeout, at PIE end
  and at editor shutdown, but that is a safety net, not something to rely on.
