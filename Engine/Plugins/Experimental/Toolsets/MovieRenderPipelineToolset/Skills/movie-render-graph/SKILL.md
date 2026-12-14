---
name: movie-render-graph
description: "Movie Render Graph (MRG): inspect and author graphs, render layers, collections, modifiers, graph variables, and evaluated settings with Python."
---

## Python-first Movie Render Graph workflow

Use EDA's execute_python_in_editor tool for Movie Render Graph (MRG) work. Import
unreal and call the reflected Unreal Python APIs directly. There are no dedicated
MovieRenderPipelineToolset tools for graph work.

## Discover, create, load, and save graph assets

Load existing assets with unreal.load_asset('/Game/Rendering/MyGraph') or
unreal.EditorAssetLibrary.load_asset(path). Discover assets through
unreal.AssetRegistryHelpers.get_asset_registry().

Create a blank graph with:
  tools = unreal.AssetToolsHelpers.get_asset_tools()
  graph = tools.create_asset('MyGraph', '/Game/Rendering',
                            unreal.MovieGraphConfig, None)

Pass unreal.MovieGraphConfigFactory() instead of None to initialize the graph
from the project's configured graph template. Never delete or overwrite an
existing asset unless the user explicitly requests that action. Save requested
edits with unreal.EditorAssetLibrary.save_loaded_asset(graph).

For meaningful asset changes, group edits in
unreal.ScopedEditorTransaction('Edit Movie Render Graph'), call graph.modify()
before changing it, and prefer set_editor_property() so editor notifications,
undo, and dirty tracking are preserved.

## Inspect graph structure and find existing nodes

A graph is a directed acyclic network from an Inputs node to an Outputs node.
The Globals branch applies to every render-layer branch. Branch names and render
layer names are distinct: a branch is an output pin, while a Render Layer node
supplies the render-layer name used by output filename tokens.

Core inspection calls:
  graph.get_branch_names()
  graph.get_input_node()
  graph.get_output_node()
  graph.get_all_nodes()
  graph.get_graph_topology()
  graph.get_node_for_branch(unreal.MovieGraphGlobalOutputSettingNode, 'Globals')
  graph.get_nodes_for_branch(unreal.MovieGraphRenderLayerNode, branch_name)
  node.get_input_pins()
  node.get_output_pins()
  pin.get_connected_nodes()
  pin.get_all_connected_pins()

Call graph.get_graph_topology() when you need a readable snapshot of all nodes,
exact pin labels, duplicate-name disambiguation, or disconnected-node diagnosis.
Snapshot lines contain [Display Name] {ObjectName}; resolve a specific node with:
  node = unreal.find_object(graph, 'MovieGraphRenderLayerNode_0')

graph.get_all_nodes() returns every node except the Inputs and Outputs nodes,
including disconnected ones. Traversal from the output only finds nodes
contributing to an output branch; get_graph_topology() marks the rest
[DISCONNECTED FROM OUTPUT].

Discover available node or query classes with:
  unreal.ToolsetLibrary.get_derived_classes(unreal.MovieGraphNode)
  unreal.ToolsetLibrary.get_derived_classes(
      unreal.MovieGraphConditionGroupQueryBase)

Not every discovered class is addable: filter abstract, deprecated, internal,
and branch-incompatible types. Some node types must remain on Globals; others
belong only on render-layer branches.

## Create nodes, edit branches, and connect pins

Create or insert nodes directly:
  node = graph.create_node_by_class(unreal.MovieGraphWarmUpSettingNode)
  node = graph.insert_before(existing_node,
                             unreal.MovieGraphSamplingMethodNode)
  node = graph.insert_after(existing_node,
                            unreal.MovieGraphCollectionNode)

insert_before() and insert_after() reconnect their neighbors automatically. Do
not add the same edges again. create_node_by_class() creates a disconnected node
that must be wired before it affects a render.

Use an empty string for an unnamed default pin:
  graph.add_labeled_edge(first_node, '', second_node, '')
  graph.add_labeled_edge(last_globals_node, '',
                         graph.get_output_node(), 'Globals')

Do not treat add_labeled_edge()'s return value as a success flag. It reports
whether an existing connection was broken, so successfully connecting an empty
pin returns False. Verify the resulting connection directly:
  globals_pin = graph.get_output_node().get_input_pin('Globals')
  globals_pin.get_connected_nodes()

Use graph.remove_labeled_edge(), graph.remove_all_inbound_edges(),
graph.remove_all_outbound_edges(), graph.remove_inbound_edges(), and
graph.remove_outbound_edges() when rewiring occupied pins. Remove obsolete nodes
with graph.remove_node(node).

Create named branches with:
  output = graph.add_output()
  output.set_member_name('Beauty')
  input = graph.add_input()
  input.set_member_name('Beauty')

A branch typically contains a render-pass node and a Render Layer node:
  renderer = graph.create_node_by_class(unreal.MovieGraphDeferredRenderPassNode)
  layer = graph.create_node_by_class(unreal.MovieGraphRenderLayerNode)
  layer.set_editor_property('override_layer_name', True)
  layer.set_editor_property('layer_name', 'Beauty')
  graph.add_labeled_edge(renderer, '', layer, '')
  graph.add_labeled_edge(layer, '', graph.get_output_node(), 'Beauty')

For reusable subgraphs, connect matching branches through the graph input node.

## Comment boxes

Group and label sections of a graph with comment boxes. They work whether or
not the graph is open in the editor, and are saved with the graph:
  box = unreal.MovieGraphCommentBox()
  box.text = 'Lighting'
  box.position = unreal.Vector2D(-400, 0)
  box.size = unreal.Vector2D(600, 300)
  box.color = unreal.LinearColor(0.2, 0.6, 1.0, 1.0)
  box = graph.add_comment_box(box)

add_comment_box() returns the comment box with its id assigned. Edit one by
changing a box from graph.get_comment_boxes() (or add_comment_box()) and passing
it to graph.update_comment_box(box). Remove one with
graph.remove_comment_box(box.id); its nodes stay in the graph. unreal.Guid does
not support ==, so compare ids with
unreal.GuidLibrary.equal_equal_guid_guid(box.id, other.id).

graph.get_nodes_in_comment_box(box.id) returns the nodes whose position
(node.get_node_pos_x(), node.get_node_pos_y()) falls within the box. Position
nodes with node.set_node_pos_x() and node.set_node_pos_y() before drawing a box
around them.

## Common settings and edit-condition ordering

Useful node classes include MovieGraphGlobalOutputSettingNode,
MovieGraphImageSequenceOutputNode_PNG, MovieGraphImageSequenceOutputNode_JPG,
MovieGraphImageSequenceOutputNode_EXR,
MovieGraphImageSequenceOutputNode_MultiLayerEXR,
MovieGraphDeferredRenderPassNode, MovieGraphPathTracedRenderPassNode,
MovieGraphRenderLayerNode, MovieGraphSamplingMethodNode,
MovieGraphWarmUpSettingNode, MovieGraphCollectionNode, MovieGraphModifierNode,
MovieGraphLightModifierNode, MovieGraphBranchNode, MovieGraphVariableNode, and
available burn-in, audio, console-variable, and video-output nodes. Some nodes
may be contained within plugins, thus those plugins need to be enabled in the
Project; advise the user about this if this is required.

Most graph settings require their override flag to be enabled before the value
can be set or can affect evaluation:
  output = graph.get_node_for_branch(
      unreal.MovieGraphGlobalOutputSettingNode, 'Globals')
  output.set_editor_property('override_output_resolution', True)
  output.set_editor_property(
      'output_resolution',
      unreal.MovieGraphLibrary.named_resolution_from_profile('1080p (FHD)'))

Always set the override property in a separate operation before its guarded
value. The Python property layer enforces EditCondition restrictions. Use
help(type(node)), dir(node), and get_editor_property() when property naming is
unclear.

## Collections, condition groups, queries, and modifiers

Collection nodes select actors or components. Modifier nodes refer to a
collection by its exact collection name.

Create a collection and actor-type query:
  collection_node = graph.create_node_by_class(unreal.MovieGraphCollectionNode)
  collection = collection_node.collection
  collection.set_collection_name('MyActors')
  group = collection.add_condition_group()
  query = group.add_query(unreal.MovieGraphConditionGroupQuery_ActorType)
  query.set_editor_property(
      'actor_types', [unreal.StaticMeshActor.static_class()])

ActorType queries compare an actor's exact class; they do not match subclasses.
In particular, unreal.Actor is not an all-actors wildcard, and a base class will
not select its Blueprint or native derived classes. Enumerate concrete classes
only when exact-class selection is actually intended.

For a broad selection of actors in a World Outliner folder, use an EditorFolder
query instead. It matches the specified folder and all descendant folders:
  folder_query = group.add_query(
      unreal.MovieGraphConditionGroupQuery_EditorFolder)
  folder_query.set_editor_property('folder_paths', ['Environment'])

Folder paths refer to World Outliner actor folders, not Content Browser asset
directories. Actors outside the selected folder hierarchy or without a folder
will not match. EditorFolder queries are editor-only.

Other query classes include MovieGraphConditionGroupQuery_Actor,
MovieGraphConditionGroupQuery_ActorName,
MovieGraphConditionGroupQuery_ActorTagName,
MovieGraphConditionGroupQuery_ActorLayer,
MovieGraphConditionGroupQuery_DataLayer,
MovieGraphConditionGroupQuery_EditorFolder,
MovieGraphConditionGroupQuery_Sublevel,
MovieGraphConditionGroupQuery_ComponentName,
MovieGraphConditionGroupQuery_ComponentTagName,
MovieGraphConditionGroupQuery_ComponentType,
MovieGraphConditionGroupQuery_LightActorType, and
MovieGraphConditionGroupQuery_IsSpawnable.

Control query and condition-group composition with set_operation_type(),
set_enabled(), get_queries(), remove_query(), duplicate_query(),
move_query_to_index(), get_condition_groups(), remove_condition_group(), and
move_condition_group_to_index().

Always verify the collection against the live editor world before relying on
it for a render. Incorrect queries often match nothing or the wrong actors
without raising an error:
  world = unreal.get_editor_subsystem(
      unreal.UnrealEditorSubsystem).get_editor_world()
  result = collection.evaluate_actors_and_components(world)
  matched_actors = list(result.matching_actors)
  matched_components = list(result.matching_components)
  print('Matched actors:', len(matched_actors))
  print('Matched components:', len(matched_components))
  print('Example actors:', [actor.get_actor_label()
                            for actor in matched_actors[:10]])

Compare the results against the intended inclusion or exclusion set.

Create and configure a visibility modifier:
  modifier_node = graph.create_node_by_class(unreal.MovieGraphModifierNode)
  modifier_node.add_collection('MyActors')
  modifier = modifier_node.get_modifier(
      unreal.MovieGraphRenderPropertyModifier)
  modifier.set_editor_property('override_b_is_hidden', True)
  modifier.set_editor_property('is_hidden', True)

Use unreal.MovieGraphMaterialModifier for material overrides. Light and material
parameter collection modifier nodes expose their own configurable properties.
Connect collection and modifier nodes into the desired render-layer branch.

## Graph variables, promoted pins, and overrides

Expose a node property as a pin with its original Unreal property name:
  node.promote_property_to_pin('OutputResolution')

Create and connect a typed graph variable:
  variable = graph.add_variable('CustomOutputRes')
  variable.set_value_type(
      unreal.MovieGraphValueType.STRUCT,
      unreal.MovieGraphNamedResolution.static_struct())
  variable.set_value_serialized_string(
      unreal.MovieGraphLibrary.named_resolution_from_size(1920, 1080)
      .export_text())
  variable_node = graph.create_node_by_class(unreal.MovieGraphVariableNode)
  variable_node.set_variable(variable)
  graph.add_labeled_edge(variable_node, variable.get_member_name(),
                         node, 'OutputResolution')

Use set_value_bool(), set_value_int32(), set_value_string(), or the matching
typed method for simple values. Struct values use export_text(),
set_value_serialized_string(), and import_text().

Graphs should be saved before overriding graph variables in a queue job.
Veriable overrides in the queue do not modify the underlying graph asset:
  overrides = job.get_or_create_variable_overrides(graph)
  overrides.set_value_serialized_string(variable, serialized_value)
  overrides.set_variable_assignment_enable_state(variable, True)

Always enable the same variable whose value was changed. Job and shot overrides
are grouped per graph; fetch a separate override container for each subgraph.
Use MovieGraphBranchNode and a boolean variable for conditional render passes.

Use MovieGraphSelectNode to follow one of several branches by value. Options
default to String; set_data_type() also accepts BOOL, BYTE, INT32, INT64, NAME,
TEXT, and ENUM (pass the enum as the second argument, otherwise None), and
raises an error for other types. Set the type first; it clears the options:
  select_node = graph.create_node_by_class(unreal.MovieGraphSelectNode)
  select_node.set_data_type(unreal.MovieGraphValueType.INT32, None)
  select_node.set_options(['1', '2', '3'])
  select_node.set_selected_option('2')

set_options() and set_selected_option() take values as strings ('true'/'false'
for BOOL, enumerator names for ENUM) and raise an error, changing nothing, if a
value isn't valid for the type; ENUM values must be between 0 and 255.
get_options() and get_selected_option() return
the same format. The node gets one input branch pin per option, named by its
value ('1', '2', '3'; enum options use the display name), plus 'Default' and
'Selected Option'. Option pin names must be unique (case-insensitively) and
cannot be 'Default' or 'Selected Option'. Reordering options preserves their
existing connections. A variable of the same type connected to 'Selected Option'
overrides set_selected_option(). The Default branch is followed when no option
matches.

## Evaluate effective settings

For graph evaluation, populate unreal.MovieGraphTraversalContext with the job,
shot, root graph, shot index, and shot count; call
graph.create_flattened_graph(context). Inspect effective values with
flattened_graph.get_setting_for_branch(setting_class, branch_name, True, True).
Use unreal.MovieGraphLibrary filename resolution helpers for output tokens.

After edits, verify topology, branch connectivity, settings, and override flags.
Render only if the user explicitly requests rendering; queue and Quick Render
execution belong to the Movie Render Queue skill.
