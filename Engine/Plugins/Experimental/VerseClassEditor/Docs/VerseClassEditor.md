# Verse Class Editor

The Verse Class Editor is an editor window for one Verse class at a time: its settings, fields, functions, source and,
for mesh and material classes, a live preview. It is a prototype of a different way to build editor UI: **the panel has
almost no C++ of its own.** Its features (tabs, menus, toolbar entries) and its spaces (layouts of those tabs) are JSON
files, its data comes from a Python script, and every button runs a Python script. A generic host plugin, A2UIEditor,
draws the features' A2UI components natively in Slate, and A2UI Features turns the files into Feature Orchestrator
features and spaces.

Because the UI is data, an agent connected to the editor's MCP server can read it and change it without a build.

## The three pieces

```
+--------------------------------------------------------------------------------------------+
| VerseClassEditor plugin (content, one tiny module)                                          |
|   Config/Editor.ini                     registers the surface with A2UIEditor              |
|   Resources/A2UISurfaces/VerseClass/                                                       |
|     Surface.json                        manifest: id, key, files, menu entry              |
|     Features/*.json                     one feature each: tabs, menus, toolbar, A2UI       |
|     Spaces/*.json                       one space each: a layout of the features' tabs     |
|     build_model.py                      the data the UI binds to (Python)                  |
|     Actions/*.py                        what the buttons do (Python)                       |
|     Guide.txt                           authoring guide for agents (served over MCP)       |
|   Source/VerseClassEditor                the window: toolbar, navigation, host scope        |
+--------------------------------------------------------------------------------------------+
| A2UIFeatures plugin (generic bridge, no Verse code)                                        |
|   feature files -> feature factories, space files -> Feature Spaces, their MCP tools       |
+--------------------------------------------------------------------------------------------+
| A2UIEditor plugin (generic, no Verse code)                                                 |
|   A2UISlate    renders A2UI JSON in Slate: bindings, functions, templates, components      |
|   A2UIEditor   hosts surfaces: windows, tabs, layout store, Python runner, MCP tools       |
+--------------------------------------------------------------------------------------------+
| VerseCodeModel plugin                                                                      |
|   VerseCodeModelToolset (unreal.VerseCodeModelTools)  the only API the scripts call        |
|   VerseCodeModel                                      in-memory model of Verse classes     |
+--------------------------------------------------------------------------------------------+
```

* **A2UI** is an open JSON format for agent-generated UI (https://a2ui.org): a flat list of components, each with an
  `id`, a component type and properties. A property is a literal, a binding into a data model (`{"path": "/class/name"}`)
  or a function call (`{"call": "not", "args": {...}}`). The panel uses the basic catalog plus a few editor components
  (MenuBar, ToolBar, ToolMenuEntry, MeshViewport, ColorPicker, SearchPicker, CodeText, ...).
* A **surface** is one kind of A2UI UI the editor can show, described by a folder with a `Surface.json`. The Verse Class
  Panel is the surface `verse_class`. Its **key** is a class's Verse path, so each window shows one class.

## How a window opens

1. `Config/Editor.ini` lists the surface folder: `[A2UIEditor] +Surfaces=(Plugin="VerseClassEditor",Path=...)`.
   At startup A2UIEditor reads every listed `Surface.json` and adds its menu entry (here **Verse > Verse Class Editor**).
2. The menu entry runs the manifest's `openScript` (`open_verse_class.py`), which asks the user to pick a class and
   calls `open_surface` with that class path. **File > Open Verse Class...** and the toolbar's class picker do the same.
3. The VerseClassEditor module has taken the surface's windows over from A2UIEditor (`SetSurfaceEditorOpener`). It
   shows the class in the Verse Class Editor tab in front, and opens one only when there is none, placed as the
   "Asset Editor Open Location" preference says. The tab title is the class name.
4. Each tab (`SVerseClassEditor`) is a scope in the TEDS Editor Scope Tree and a **navigation context** under it. Showing a
   class navigates the context to the class's target row. The tab draws one toolbar: Open Tabs, the context's
   navigation bar (back, forward, breadcrumbs) and the layout picker on the right, with what the features contribute
   (Save, Compile Verse) placed among them. Everything under it is the context's navigation content.
   The bar, the content, the feature toolbars and the picker are all built through TEDS UI purposes. Open Tabs lists
   every class any Verse Class Editor tab views, and navigates this one.
5. The context names the **Feature Orchestrator** pane as its targets' view purpose, so each class is shown in a pane.
   The pane finds what hosts it in the tab's scope data: `FFeatureOrchestratorHostScope` (the document tab, the signals
   its toolbar and picker follow, the space store) and `FA2UIFeatureHostScope` (the surface, and the pane's class as its
   key). It runs the registered feature factories. A2UI Features registers one per **feature file** (`Features/*.json`):
   * `available` (a literal or a binding against the class's data model) is the factory's availability, evaluated again
     whenever the surface's data or the file changes. The previews are only there for mesh components and materials.
   * Its `tabs` each draw one `root` of the feature's own `components` for the class. Its `menus` and `toolbar` items are
     contributed as ToolMenus entries: the menus on the tab's menu bar, the ToolMenus menu `VerseClassEditor.MainMenu`
     (a Window menu only places the pane's own), and the toolbar items in the toolbars named by their keys. The tab
     draws one toolbar, the ToolMenus menu `VerseClassEditor.Toolbar`. Its native entries are two sections:
     `Navigation` (Open Tabs, then back, forward and the breadcrumbs) and `Spaces` (last). A feature's toolbar section
     goes before or after either (`insert: {name, position}`). The Verse class feature puts Save and Compile Verse before
     `Navigation`. Wherever the
     orchestrator presents a
     menu, a dynamic section adds the contributions of the pane it is generated for, so any plugin can also extend
     these menus through ToolMenus, telling panes apart by their `UFeatureOrchestratorMenuContext`.
   * `relevant` and `contextualTabs` open tabs while the feature is contextually relevant.

   Nothing in C++ names a feature or a tab.
6. A2UI Features also offers every **space file** (`Spaces/*.json`) as a built-in Feature Space, and the spaces users
   saved. A space holds a `layout`: the tab manager's own layout JSON, or the shorthand `{orientation, tabs: [{tab,
   stack, size, paneSize, active, state, optional}]}`. The pane starts in the best space available: one whose open,
   non-optional tabs the class all has. When the user rearranges the tabs, the space shows as modified. The toolbar's
   layout picker (the orchestrator's SpacePickerID purpose) and Window > Layouts both list the spaces. Revert Changes
   puts the tabs back.
7. The spaces the user saves are kept by the Feature Orchestrator: the editor's host scope sets `SpacesKey` to the
   surface's id, and the orchestrator's file store for it (`TedsFeatureOrchestratorSpaceStore.h`) keeps one file per
   space, holding its `layout`, `optional` and `contextual`. The pane's space model offers them, and follows the store,
   so a space saved over MCP with `a2ui_publish_space` shows in open editors at once:
   - User: `<editor user settings dir>/Editor/FeatureSpaces/<surface>/` (`%LOCALAPPDATA%/UnrealEngine/Editor/...` on Windows), in every project. Where Save keeps a built-in's changes.
   - Project (Local): `Saved/Editor/FeatureSpaces/<surface>/`.
   - Project (Shared): `Config/Editor/FeatureSpaces/<surface>/`, checked out or added through source control.

   Saving "Verse Class" keeps a *customization* with its ID, which takes its place until Reset deletes it. Save As keeps a
   new space based on the one shown. Spaces other than built-ins can be moved or copied to another location, and
   spaces other than customizations renamed and deleted.

## Where the data comes from

The surface's data model is one JSON object, built by `build_model.py`. A2UIEditor runs the script with
`context = {"classPath": ..., "valuePaths": [...]}` and uses its `result`. The script reads the class only through
`unreal.VerseCodeModelTools` and shapes it for the UI:

| Path            | What it holds                                                                     |
|-----------------|-----------------------------------------------------------------------------------|
| `/class`        | name, kind, supertypes, access, source text of the declaration, editability flags |
| `/fields`       | members the class declares, each with its value, type, access, nested `elements`  |
| `/memberGroups` | inherited members, one group per supertype (collapsed by default)                 |
| `/functions`, `/functionGroups` | own and inherited functions, with parameters and bodies           |
| `/outline`      | the Outliner tab's tree                                                           |
| `/mesh`, `/material` | what the Preview tab shows: asset path plus the class's own material values  |
| `/sourceControl`| state of the class's `.verse` file, for the Asset > Revision Control menu         |
| `/values/<path>`| extra values a published surface layout asked for through `valuePaths`           |
| `/ui`           | client state such as filters, the open edit pane and the hovered row              |
| `/revision`     | the editor's change counter                                                       |

The full field-by-field reference is in `Guide.txt`.

**Caching and refresh.** A built model is cached per key and reused until the editor's **revision** counter moves. The
counter moves after every action, undo or redo, layout publish, and every code-model edit, save or build. The
VerseClassEditor C++ module exists only to report those code-model events
(`IA2UIEditorModule::NotifySurfaceDataChanged`), so an edit made anywhere (another window, an agent, Python) refreshes
every open panel. On a refresh only the rows whose data changed are rebuilt: templates are keyed (`"key": "valuePath"`),
so a row keeps its widgets, focus and expansion while its neighbours change.

## What a button does

Every action in the layout is the same event, `run_python`, naming a script in `Actions/`:

```json
"action": {"event": {"name": "run_python", "context": {
    "script": "set_value.py", "description": "Set Verse Value",
    "classPath": {"path": "/classPath"}, "name": {"path": "valuePath"}, "value": {"path": "valueText"}}}}
```

1. The renderer resolves the context's bindings against the clicked row, so `valuePath` is that row's member.
2. A2UIEditor opens one editor transaction named by `description`, runs the script with the resolved context as the
   dict `context`, and closes the transaction. Whatever the script edits through the toolset is therefore **one undo
   step**.
3. The script sets `result = {"message": ..., "newFieldName": ..., "clipboard": ...}`. `message` is shown as a refusal,
   `newFieldName` opens that member's edit pane, and `clipboard` is copied. An exception becomes the message.
4. The revision moves and every open panel refreshes.

Edits stay in the code model until **Save** (`save_class.py`), which rewrites the `.verse` file. Save does not compile
unless the editor preference "Compile Verse on Asset Editor Save" is on. Both are toolbar entries of the Verse class
feature, before the navigation.

Two actions are the window's own rather than scripts: `show {classPath}` switches the window to another class, and
`close` closes it.

## Changing the UI

| To change...                         | Edit...                                                  | Needs a build? |
|--------------------------------------|----------------------------------------------------------|----------------|
| a tab's contents, label, icon        | its feature's file in `Features/` (reloaded when saved)  | no             |
| menus, toolbar entries               | the feature's file in `Features/`                        | no             |
| add a feature                        | a new file in `Features/` (new panes get it)             | no             |
| the default arrangement              | `Spaces/VerseClass.json` (reloaded when saved)           | no             |
| what a button does, add a new action | a script in `Actions/`                                   | no             |
| data the UI can bind to              | `build_model.py`                                         | no             |
| a new kind of widget or host feature | A2UISlate / A2UIEditor C++                               | yes            |
| a new code-model operation           | VerseCodeModelToolset C++                                | yes            |

Features and spaces are shared by every class. A feature published over MCP is kept under
`Saved/A2UIFeatures/verse_class/Features/` and replaces the shipped file with its id until it is restored.

## Agents and other clients

A2UIEditor and A2UI Features register MCP tools on the editor's MCP server (`127.0.0.1:8000/mcp`):

| Tool / resource          | Purpose                                                                 |
|--------------------------|-------------------------------------------------------------------------|
| `a2ui_surface`           | the data model for a key (and a text summary for clients without A2UI)  |
| `a2ui_action`            | run an action exactly as a button click would                           |
| `a2ui_revision`          | the change counter, cheap to poll                                       |
| `a2ui_error`             | a client reports its own error (e.g. a payload that failed validation); logged in the editor |
| `a2ui_features`, `a2ui_feature` | list the features (and which are available for a class), read one |
| `a2ui_publish_feature`   | replace a feature for every class, or restore the shipped one            |
| `a2ui_spaces`, `a2ui_space` | list the spaces, read one                                            |
| `a2ui_publish_space`     | save a space for the user or the project, or remove one                  |
| `a2ui://verse_class/authoring` | `Guide.txt`                                                       |

`a2ui_publish_surface` and `a2ui://verse_class` still replace and serve the surface's own layout, which the editor
window doesn't draw.

A typical agent request ("add a Color tab that edits the mesh's diffuse color") goes like this:

1. Read `a2ui://verse_class/authoring` (the guide), then `a2ui_features` and `a2ui_feature` for the feature to extend.
2. Call `a2ui_surface` for a class to find the right value path (`FrontColor.DiffuseColor`).
3. Publish the feature with one more tab whose root is a ColorPicker bound to that member's `color`, or publish a new
   feature holding just that tab.
4. Open windows show the changed feature at once (a new feature, the windows opened afterwards); `a2ui_publish_space`
   can save a space that places the new tab.
