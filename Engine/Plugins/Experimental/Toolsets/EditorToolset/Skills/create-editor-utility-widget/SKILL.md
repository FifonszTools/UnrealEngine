---
name: create-editor-utility-widget
description: "Create an Editor Utility Widget (EUW), an editor-only Blueprint used to build dockable editor tool panels. Triggers on: create an editor utility widget, make an EUW."
---

## Goal
Create an Editor Utility Widget (EUW): a Blueprint asset that inherits from
EditorUtilityWidget and can be run as a dockable editor tab or tool panel.

Toolsets and subsystems used
----------------------------
  BlueprintToolset
  BlueprintDslToolset   (Graph DSL tools for Blueprint assets, for the graph authoring steps)
  UMGEditor.WidgetBlueprintEditorSubsystem

The WidgetBlueprintEditorSubsystem tools are also Python-callable on the editor subsystem, with
snake_case names, which suits building many widgets in one step:
  subsystem = unreal.get_editor_subsystem(unreal.WidgetBlueprintEditorSubsystem)
  subsystem.create_and_add_widget(widget_blueprint, widget_class, 'Name', parent_widget)
A failure raises an exception there.

---

## Key Concepts
- An EUW is NOT a regular Widget Blueprint (UserWidget). It must inherit from
  EditorUtilityWidget (/Script/Blutility.EditorUtilityWidget) to appear in the
  right-click "Run Editor Utility Widget" menu.
- EUWs are editor-only. They do NOT run at game runtime.
- After creation, the user must right-click the asset in the Content Browser and
  choose "Run Editor Utility Widget" to open it as a dockable tab, or click the
  "Run Utility Widget" button inside the Blueprint editor.
- Once run, it appears in the Level Editor > Tools > Editor Utility Widgets dropdown.
- To enable the widget while Play-in-Editor (PIE) is active, open Class Settings
  and check "Is Enabled In PIE".

---

## Creation Steps

### Step 1 - Determine the save path
- Ask the user for a folder path and asset name if not provided.
- Default suggestion: /Game/EditorTools/ with a name prefixed EUW_ (e.g. EUW_MyTool).

### Step 2 - Create the Blueprint
Call BlueprintToolset.Create with:
- folder_path: the target content folder (must end in /), e.g. "/Game/EditorTools/"
- asset_name: the asset name, e.g. "EUW_MyTool"
- asset_type: the EditorUtilityWidget class.

### Step 3 - Verify the parent class
Call BlueprintToolset.GetParent on the new asset and confirm it returns
EditorUtilityWidget. If it does not, call
BlueprintToolset.SetParent(blueprint=bp, parent_class=unreal.EditorUtilityWidget)
to reparent it.

### Step 4 - Compile
Call WidgetBlueprintEditorSubsystem.CompileWidgetBlueprint(widgetBlueprint=bp) (an EUW is a
UWidgetBlueprint, so the UMG compile path applies). BlueprintToolset.CompileBlueprint
also works. The EUW must compile cleanly before it can be run.

### Step 5 - Report to the user
Report:
- The full asset path (e.g. /Game/EditorTools/EUW_MyTool)
- How to open it: right-click the asset then "Run Editor Utility Widget"
- How to add logic: open the asset and use the Designer tab for UI layout and the
  Graph tab for Blueprint logic
- Optional tip: for PIE support, open Class Settings and enable "Is Enabled In PIE"

---

## Common Gotchas
- Do NOT use UserWidget as the parent. A Widget Blueprint created from UserWidget
  will NOT have the "Run Editor Utility Widget" right-click option and will not
  work as an editor tool. Always verify the parent class in Step 3.
- Do NOT create a plain Blueprint Class and reparent it to EditorUtilityWidget
  without verifying the asset was created with the correct factory. Always pass
  the EditorUtilityWidget class to BlueprintToolset.Create, then verify with
  BlueprintToolset.GetParent and fix with BlueprintToolset.SetParent if needed.
- EUW tabs only dock with Level Editor tabs, not with asset editor tabs.
- If the user wants to surface the EUW from a menu or toolbar button, that
  requires additional setup via Python startup scripts or C++. Mention this as a
  follow-up option but do not implement unless asked.
- If the user wants to add UI widgets (buttons, text, sliders), the visual layout
  lives in the Designer tab. Use the WidgetBlueprintEditorSubsystem tools to build the widget tree
  programmatically (GetWidgets, add/replace widgets, set slot/widget properties),
  and remind the user that the Designer tab shows the same tree.

---

## If the User Also Wants Logic Added
After creation and compilation:
1. Use BlueprintToolset.AddFunctionGraph for each new function: a DSL write fills existing
   function graphs, while it creates the events it names itself.
2. Call BlueprintDslToolset.Docs() before the first write; it returns the common grammar
   followed by the Blueprint dialect reference.
3. Use BlueprintDslToolset.Write(AssetPath=..., Dsl=..., Scope=...) to apply a complete DSL
   document (Scope is empty for the whole asset, or a graph name such as "EventGraph"). For a
   targeted change, BlueprintDslToolset.Read the scope, then BlueprintDslToolset.Edit with exact
   replacements against the text you just read.
4. Compile again (WidgetBlueprintEditorSubsystem.CompileWidgetBlueprint) when all graph edits are complete.

---

## Naming Convention
- Prefix EUW asset names with EUW_ (e.g. EUW_LightingTool, EUW_BatchRenamer).
- Save under a dedicated editor tools folder such as /Game/EditorTools/ or /Game/Tools/.
