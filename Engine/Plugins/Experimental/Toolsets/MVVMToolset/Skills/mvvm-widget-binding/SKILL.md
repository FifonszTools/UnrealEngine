---
name: mvvm-widget-binding
description: "How to get ViewModel data into a UMG widget (or widget input back into a ViewModel). Apply whenever a widget should display, format, or react to ViewModel state, including when the value needs a cast, condition, or formatting first."
---

Express ViewModel <-> widget data flow as MVVM bindings, not Blueprint graph logic. Bindings are declarative, show up when listing the widget's
view bindings, are validated at compile time, and survive ViewModel refactors. Event-graph code like a 'RefreshLabel' function called from
Construct or a ViewModel delegate is invisible to MVVM tooling and silently goes stale.

Pick the first option that works:
1. Plain view binding: ViewModel field -> widget property. Use the binding-conversion-options query to check whether the two ends bind directly.
2. View binding + conversion function: when the value needs a type change, formatting, a cast, or a conditional. Use an existing conversion
   if one fits; otherwise author one (below). Creating the binding with a conversion name feeds the source to the conversion's first input
   that accepts the source's type, which can be an earlier input of a base class or a convertible type rather than the one you meant, so
   list the view bindings to see which ArgumentName holds the source before you set the others. To feed its other inputs (e.g. a second
   ViewModel field the result depends on), bind each one to its property path by the ArgumentName listed in the binding's conversion
   Sources; to pass a fixed value instead, set that argument's literal. The destination can also be a setter function with one argument
   (e.g. a function on the widget Blueprint that applies the value); its argument's type is the destination type, and its conversion must
   be named, as it isn't inferred for a setter.
3. Viewmodel Extension: for collections driven by an array of ViewModels, add a Viewmodel Extension so each entry widget gets its
   ViewModel, instead of spawning entries in a graph. Prefer a list/tile/tree view with the list view extension
   (AddListViewViewModelExtension); it virtualizes and scrolls. Use an empty panel such as a VerticalBox or WrapBox with the panel
   extension (AddPanelViewModelExtension) only for a small, fixed-size set that must not scroll or virtualize. Give it the entry
   widget and the entry widget's ViewModel (a list view uses its own Entry Widget Class), then bind the ViewModel array to the list view's
   BP_SetListItems, or, after a compile, to the panel's <Panel>_Viewmodel_Extension.BP_SetItems on the widget Blueprint itself. Compile.
   An entry gets its ViewModel only if it has an MVVM view at runtime: a binding, event or condition of its own, or
   bCreateViewWithoutBindings on in its view config; turn that on for an entry with none of them. A list view's entry widget must
   implement the User Object List Entry interface, or the list view won't compile, and each item in its array must be a distinct
   object: the same object twice is a fatal error when the list generates its entries.
4. Event binding: for widget -> ViewModel flow (button clicks, text committed), bind the widget's delegate to a ViewModel function or property.
   To send a fixed value (e.g. each button passing its own int to one ViewModel function), set the event binding's argument literal by the
   ArgumentName listed in the event binding's Arguments. To send a property's value instead, bind the argument to its property path. An event
   binding can't forward the event's own parameters; to send a value the event carries (e.g. a text box's committed text), bind the argument
   to the widget property that holds it when the event fires (the text box's Text).
5. Blueprint graph logic: last resort, only when none of the above can express the behavior. Tell the user why.

A needed cast, null check, or if/else is NOT a reason to fall back to Blueprint. It is the reason a conversion function exists.

Authoring a conversion function:
- Default: a function on the widget Blueprint itself, created with the Blueprint tools. It MUST be flagged both Pure and Const, or MVVM won't
  accept it. It needs at least one input and exactly one return value. Type the input as the source field's declared type and do any cast or
  branching inside the function body; return the destination type (e.g. Text, bool, ESlateVisibility, LinearColor). When the result depends
  on more than one field, give it one input per field and bind them as in 2; put the source field's input first. The binding updates when
  an input's path notifies: its deepest FieldNotify field and every field before it must be FieldNotify (in VM.Child.Field, Child too;
  ViewModel properties added with the ViewModel tools are). Any other input doesn't start an update and is only read when one happens.
- Compile the widget Blueprint after authoring the function. Uncompiled functions aren't visible as conversions.
- Then create the view binding with the function's name as the conversion name. If the binding is rejected, verify the flags and signature
  rather than switching approaches.
- Only put the conversion in a Blueprint Function Library (static + pure) when the same transform is genuinely reused across several widgets.

Property paths: a path like VM.Child.Field resolves against each segment's declared type. If Field only exists on a subclass of Child's declared
type, the path won't resolve. Bind to VM.Child instead and cast to the subclass inside a conversion function.

After creating bindings, list the widget's view bindings and compile to confirm they're valid.
