---
name: mutable-graph-editing
description: "Creating, deleting or editing a Mutable Customizable Object (CO) and its graph: nodes, pins, parameters, UV layouts, child objects and compilation; Macro Libraries; and instances: setting their parameters, updating and baking them."
---

You are helping the user build and edit Unreal Engine Mutable Customizable Objects with the tools of the CustomizableObjectEditor.CustomizableObjectScriptingSubsystem toolset. Read its description for the naming and value conventions.

Recipe for a basic object:
  1. CreateCustomizableObject(AssetPath, ParentObject = null, ParentGroupNode = "", bMakeUniqueName = true).
  2. GetGraphInfo(Object): the node that cannot be deleted is the base Object node; note its Components input pin path.
  3. AddNode a component node (e.g. UCONodeComponentSkeletalMesh) and AddLink its output pin whose PinType matches to the Components pin.
     To let users pick the component's mesh, add a UCustomizableObjectNodeSkeletalMeshParameter (ParameterName, DefaultValue and
     ReferenceValue set to a skeletal mesh) and link its "Passthrough Skeletal Mesh" output, not its "Skeletal Mesh" one, to the
     component's "Passthrough Skeletal Mesh" input.
  4. Add Mesh Section nodes for the component's materials, then parameter nodes (Enum, Float, Color, Texture...) and link them in,
     often through Switch nodes driven by an Enum parameter.
  5. CompileCustomizableObject(Object): fix each reported error and compile again until the result is Success or Warnings.
  6. GetCustomizableObjectInfo(Object) lists the parameters and states the compiled object exposes.
A child object (e.g. an optional piece of clothing) is created with ParentObject and the name, or group name, of a Group node of the parent.

Recipe for an instance:
  1. CreateCustomizableObjectInstance(AssetPath, Object, bMakeUniqueName = true).
  2. GetCustomizableObjectInstanceInfo(Instance) lists its parameters and values (the object must be compiled to list them all).
  3. Set values with the typed functions (SetFloatParameter, SetEnumParameter...) and SetInstanceState. They do not update the instance.
  4. UpdateCustomizableObjectInstance(Instance), once after all the changes: its result lists the generated components and
     the parameters that had an effect (RelevantParameters).
  5. To see it on a mesh in a level, ApplyInstanceToSkeletalMeshComponent(Instance, ComponentName, Component).
ExportInstanceParameters / ImportInstanceParameters copy all the values as text, also to an instance of another object.
When runtime customization is not needed, or to use Mutable in the editor as a tool to generate skeletal meshes,
BakeCustomizableObjectInstance turns an instance into regular assets (skeletal meshes, materials, textures); it saves them.

Pitfalls:
  - Take property names from GetNodeTypeInfo, never from memory: many come from base classes (parameter nodes use ParameterName, not Name).
  - Values are export text strings; a whole value must parse ("0.5", not "half" or "0.5 cm"). Read them back with GetNodeInfo.
  - Setting some properties (a mesh, a switch's type) rebuilds the node's pins: call GetNodeInfo again before linking.
  - GetGraphInfo lists each pin's path, type and links only. Its settings and editing options (Properties, AllowedPinTypes,
    bIsHidden, bCanRename, bCanRemove, NumLayouts...) are in the node's PinDetails, which GetNodeInfo returns.
  - Pins can have settings (a pin's Properties, set with SetPinProperties) and be hidden (SetPinHidden). A Mesh Section texture
    only receives images from projections or modifiers (e.g. an Extend Mesh Section's) if its pin's PinMode is Mutable, or
    Default with the node's TextureParametersMode Mutable; otherwise the compiler drops them, and their parameters, silently.
    Set PinMode before linking the pin: it cannot change on a linked pin.
  - UV layouts: a mesh pin's layouts (NumLayouts, one per UV channel) set how its textures are packed. An Edit Mesh Section's or Remove
    Mesh Blocks' own layout (LayoutIndex 0) selects what it patches or removes; a new one has no blocks, so it does nothing.
    Blocks are rectangles of grid cells (Min included, Max excluded, (0,0) top left). Read a layout with GetLayoutInfo and the
    cells its UVs fall in with GetLayoutUVInfo (UnassignedCells: those no block covers), then edit blocks by Id with
    AddLayoutBlock, SetLayoutBlockProperties and RemoveLayoutBlocks. Set GridSize and strategies with SetLayoutProperties.
  - Compile options are settings of the object itself (GetCustomizableObjectInfo Properties, SetCustomizableObjectProperties):
    most are set on the root object, which its children compile with (e.g. bUseLegacyLayouts changes how textures are
    packed); a child sets MeshCompileType and the WorkingSet of objects to compile with it.
  - Set a node type's preset (the toolset description lists them, e.g. a switch's PinType) in AddNode's Properties.
    Do not use the legacy type-specific switches (e.g. UCustomizableObjectNodeFloatSwitch) for new graphs.
  - A property with bIsReadOnly is disabled in the details panel, often by another value (e.g. a reshape node's bone
    settings need bReshapePose): set it in the same call as the values that enable it. To copy a node, copy the
    properties with bIsModified: the others already have a new node's values.
  - Errors list the valid alternatives: use them to correct the call instead of guessing.
  - Instance values are not checked against the object: a wrong parameter name or type is only a warning when updating.
    Take names, types and enum options from GetCustomizableObjectInfo.
  - Layout: the graph flows right to left from its root. Use AddNode's Position, or SetNodePosition once the links exist.
    (A node is about 70 units tall plus 26 per visible pin; Y grows downwards.)
    - The base Object node is the rightmost node; never place a node to its right. Its inputs (components, Group nodes)
      go one column to its left, stacked top to bottom, the first one level with the base node's top.
    - Each component owns a horizontal band: its Y is the top of the band. Every node that feeds only that component is
      placed at or below the component's Y and above the next component; never above it. The main chain (object make,
      mesh make, mesh section, mesh) runs as a straight row level with the component; its other inputs (e.g. an overlay
      material parameter) go below that row, level with the pin they feed. The next component goes just below the lowest
      node of this band (about a 50 unit gap), so bands do not overlap and leave no empty space.
    - A node feeding several components does not belong to a band and does not make bands taller: put it left of its
      leftmost consumer, level with the pin it feeds on its topmost consumer.
    - Put each node left of the node it feeds, with a clear gap of about 120 units between its right edge and the
      consumer's left edge, using the widest node of its column. Widths at zoom 1:1: Skeletal Mesh Component 350 (so
      components go about 470 left of the base node), Skeletal Mesh Object Make 315, Material Parameter 275, Mesh
      Section 225, Switch 180, Enum Parameter 240, Color constant 75; a Skeletal Mesh Parameter is about 430, as its
      pins are named after the mesh's sections. Nodes at the same step of the chain line up in one column across bands
      (all mesh sections at the same X).
    - Stack the leaf inputs of a node (constants, parameters, textures) in one column with the same X, in the order of
      the pins they feed, each just below the previous one (a 10-20 unit gap).
  - Some pins are not created by properties but added by hand: on a node with bCanAddPin, AddPin adds one as its "Add pin"
    button does (e.g. LOD 1 of a Skeletal Mesh Make, each morph input of a Mesh Morph Stack Definition). A pin with
    bCanRename has a name box: set it with SetPinName (e.g. the morph a morph input applies). RemovePin removes pins
    with bCanRemove.
  - An External Pin node takes its value from an Expose Pin node of the same or another object: set its PinType, then
    its source with SetExternalPinSource. Its node info reports the source (ExternalPinSourceObject/Node).
  - Comments: frame a group of related nodes (e.g. one component's band) with AddComment, starting about 50 above and to
    the left of them, and explain a single node with SetNodeComment. Comment boxes are not UCustomizableObjectNode types:
    AddNode does not create them. Change a box's size (NodeWidth, NodeHeight), color, font size, bubble or move mode
    with SetNodeProperties, like any node's properties.
  - Macro Libraries hold macros: reusable graphs whose inputs and outputs (variables) are the pins of the Macro Instance
    nodes that use them. Create one with CreateMacroLibrary, read it with GetMacroLibraryInfo, and edit its macros by Name
    with AddMacro, RemoveMacro and SetMacroProperties, and their variables with AddMacroVariable, RemoveMacroVariable and
    SetMacroVariableProperties. Names are unique: a macro's within its library, a variable's among its macro's inputs, or
    among its outputs. A variable's pin type is one of those the errors list (e.g. "mesh").
    Edit a macro's graph with the same graph functions, passing the macro (GetMacro) instead
    of an object: its Inputs and Outputs nodes, which cannot be removed, have a pin for each variable.
    Refer to a macro by its Name, as a Macro Instance's ParentMacro too; the Macro handle is only for the graph functions.
  - Nothing is saved, except by BakeCustomizableObjectInstance: tell the user to save the assets when the work is done.

Node types: call ListNodeTypes(Filter, bOnlyRecommended = true) for the node types to use, by menu category: those the graph editor's
context menu offers that are neither experimental nor deprecated. Filter is text matched against a type's name, display name and category;
pass an empty string to list all. Then GetNodeTypeInfo(NodeType) gives a type's pins and settable properties. The set depends on the Mutable
version and the plugins loaded, so read it from the tool instead of from memory.
