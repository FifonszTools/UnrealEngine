---
name: 'Subsonic'
purpose: 'High-level audio authoring and playback: named events of ordered actions on a collection asset, fired by gameplay through an executor that overrides parameters by scope'
status: 'experimental'
status_remark: 'not enabled by default; API and on-disk layout are freely breakable and carry no deprecation weight'
---

# Subsonic

Subsonic is a high-level audio authoring and playback system. An audio designer authors a **Subsonic
Event Collection** asset: a named set of **events**, each holding an ordered list of **actions**,
parameterized by **parameter stores** that gameplay overrides at runtime through an **executor**.
Collections inherit from other collections, so a family of sounds shares one authored surface.

**Subsonic is Experimental. Features are incomplete, and APIs and data formats change without
notice.** It is not enabled by default; a project opts in through its `.uproject`.

## Status

There are no shipped users and no serialized content that must survive plugin changes, so the API
and the on-disk data layout are treated as freely breakable. The plugin carries **no**
`CoreRedirects`, custom versions, `PostSerialize` migration, or deprecation shims -- see
[Development conventions](#development-conventions).

Automated coverage is thin: CQTest classes over the collection model, asset tags, sound containers, Sound action
sounds and their completions, GeneratorSource action validation, Delay Event's parameter overrides, the editor's event view registry and card models, and the scripting subsystem (see [Testing](#testing)).
The generator-source playback path and the rest of the editor have no automated coverage, so
changes there are validated by hand.

## Concepts

**Collection** -- `USubsonicEventCollection`, the `.uasset`. Wraps an
`FSubsonicEventCollectionDefinition`: a map of named events, a collection-scope parameter store, and
references to parent collections.

**Event** -- `FSubsonicEvent`, keyed by `FName` inside a collection. Holds an ordered action list,
its own parameter store, and an access level. Events are a `TMap`, so they have no authored order;
the editor derives display order itself.

**Action** -- an `FSubsonicEventActionBase` subclass stored as a `TInstancedStruct`. The unit of
work: play a sound, modify it, fire another event. Actions are ordered and index-addressed,
so an action's identity is `(collection, event name, index)`. Each carries an enable flag, and a
disabled action is skipped at dispatch.

**Instanced mix** -- a Control Bus Mix authored on an Activate Mix action (source Instance) and
addressed by name (an audio object of `FControlBusMixHandle`); each executor runs its own copy. Not linked to any asset, and unrelated to the Event
Instance scope.

**Modifier** -- a smaller unit than an action, operating on a target an action has already resolved.
Authored once, then reachable both from an inline modifier list and from a one-modifier action shell.

**Parameter store** -- `FSubsonicParameterStore`, an `FInstancedPropertyBag` plus a per-name access
level.

**Scope chain** -- at dispatch, those stores are stacked most-specific-first and resolved by name and
type; the first compatible match wins:

| Order | Scope | Written by |
|---|---|---|
| 0 | Event Instance | The store passed to one `ExecuteEvent` call, such as a Delay Event's parameter overrides |
| 1 | Event Definition | Authored on the event |
| 2 | Executor | `SetParameters` on the executor |
| 3 | Collection | Authored on the collection |
| 4..N | Ancestors | Each effective ancestor, depth-first leftmost-first. Empty in cooked builds. |

Only Public parameters take part, in the editor as in a cooked build, which strips the rest (see
[Cooked builds](#cooked-builds)), with one exception: a binding reads the event's own parameter first,
Private included, so an event's Private parameter shadows a collection parameter of its name. Two
consequences worth internalising: an executor-scope write can never override a Public event-scope parameter of the same name, and a local Public collection
parameter always shadows an inherited one, even one of another type: the collection's levels count
as one store that holds the first Public parameter of each name, and a binding that parameter cannot
drive reads none of theirs. A Private parameter is a constant: the editor seeds its value into the
properties bound to it. A collection's Private parameter gives way to a Public one of its name in its
levels that a binding reads; an event's own Private parameter gives way to none, as a cook moves the
bindings it drives under the `<Constant>` key, which no parameter can be named
(`FSubsonicEvent::MakeCookedCopy`), and the editor's read stops at it. No
script writes one: an executor takes only the collection's Public parameters, and an execution only its
event's, so a value of any other name, from a Blueprint node's Override store or from native code, is
dropped with a warning.

**Binding** -- a recorded link from an action property path to a parameter name. **A property with
no binding never reads a store at all** -- its authored value is authoritative. This is the single
most common source of "my parameter is being ignored".

**Executor** -- `FSubsonicExecutor`, wrapped by `USubsonicEventCollectionExecutor`. The RAII caller
handle bound to one collection on one audio device. It fires events and carries the executor-scope
store.

**Data store** -- an `ISubsonicDataStoreInterface` implementation, one per audio device, owning the
state actions manipulate: sounds, generator sources, pending delayed events. State is keyed by the name of an
action's handle within its executor, so the same handle addresses the same object across that
executor's events and a different object for every other executor.

**Audio handle** -- an object a data store holds, such as a generator source or a sound, as a
collection declares it; the editor calls it an **audio object**. A handle is a hidden collection parameter
whose type is its data store's handle struct, such as `FGeneratorSourceHandle`, and whose value carries
free-form tags and, in the editor, a description that shows wherever the editor shows the handle. It is
always `Private`: a cook keeps it with its tags, no executor write reaches it, it never shows among the Variables
tab's parameters, and is listed in that tab under its handle type instead. An action's handle member binds to it by name; the editor declares the parameter when
an action first binds the handle and removes it when the last one goes. A handle member the action hides, such as
a Control Bus Mix's while it uses a mix asset, loses its name. An action whose handle member has no name addresses
nothing when it runs. A collection inherits its ancestors' handles, which only the collection declaring a handle
renames or edits the tags and description of; validation reports a handle declared twice, by a collection and an
ancestor or by two ancestors. The Variables tab lists the handles the actions of the collection's events use. See
`SubsonicCore/Public/SubsonicDataStoreHandle.h`.

**One namespace** -- events and collection parameters, handles included, share one set of names, compared
ignoring case and in their parameter-bag form, so an event `My Event` and a parameter `My_Event` clash; two events
compare by name, so events `My Event` and `My_Event` can both exist. Validation reports an
event and a collection parameter that share a name, and the editor refuses one where it can. Pasted actions
whose handle name an event or a collection parameter of another type holds take a free name instead, the same
one for every action that shared it.

## Using the plugin

### Creating an executor

```cpp
USubsonicEventCollectionExecutor* Executor =
    USubsonicSubsystemBlueprintLibrary::CreateExecutor(WorldContextObject, TEXT("MyEmitter"), Collection);
```

Also available as `Create Subsonic Executor` in Blueprint, and on `USubsonicSubsystem` itself. The
executor registers with every data store on its audio device at creation and unregisters on
`Unregister()` or destruction -- **unregistering is what releases the sounds and generator
sources it accumulated**, so drop it deliberately rather than relying on GC.

### Firing events

```cpp
Executor->ExecuteEvent(TEXT("Play"), Parameters);
```

Returns false when the event does not exist or is `Private`. `Play` and `Stop` are the conventional
names but carry no special dispatch handling -- nothing enforces their presence.

From Blueprint, use the **Execute Subsonic Event** node: it resolves the bound collection, offers its
public events as a dropdown, and exposes a strongly-typed pin per event parameter, opted in from the
details panel. **Set Collection Parameters** does the same for the executor-scope store, offering only
collection-level parameters -- event-level ones sit above the executor in the chain and could never
be overridden from there.

### Writing parameters

`SetParameters` takes `ESubsonicParameterSetMode`: `Merge` overlays the supplied names and leaves the
rest, `Replace` discards the store's contents first. `ClearParameter` / `ClearAllParameters` drop
back to the collection's own values.

A Public collection parameter whose value a write changes reaches what the actions bound to it started, while
it plays, for each binding the action observes (`FSubsonicEventActionBase::ObservesBoundValue`): Play Sound's and
Play Source's sounds take the container's level, pitch and filters, a MetaSound's inputs and, for Play Sound, the
attenuation, each moved by the random amount its play picked rather than picked again. Only the bindings that changed
are read again, so a value the play's event passed stays as passed. So do `ClearParameter` and `ClearAllParameters`,
which bring the collection's values back. An event's own parameters are passed anew with each execution, and a Private
parameter is a constant a cook strips, so neither changes anything an action started, and a write of the value a
parameter holds already reaches nothing. The executors of a collection share the table of observed bindings, which a
cooked build gathers once, and the editor again after an edit. In the editor, an edit of a collection parameter's value in the Variables tab reaches the audition's sounds
the same way, Private parameters included (`FSubsonicExecutor::NotifyCollectionParametersEdited`).

Only `Public` parameters exist at runtime; see [Cooked builds](#cooked-builds). A write keeps only the collection's
Public parameters, the ones **Set Collection Parameters** offers, and an execution only its event's Public
parameters, the ones **Execute Subsonic Event** offers, so no script writes a Private parameter.

### Scripting collections

Editor Python authors collections, events and actions through `USubsonicEventCollectionEditorSubsystem`:

```python
subsystem = unreal.get_editor_subsystem(unreal.SubsonicEventCollectionEditorSubsystem)
collection = subsystem.create_event_collection("/Game/Audio", "SC_Footsteps")
subsystem.add_event(collection, "Play")
```

Each call is one undoable edit that raises a script error on failure and follows the Event Collection
Editor's rules.

Parameters, as the Variables tab manages them. Each parameter function takes an event name: pass the string `"None"`
(or `unreal.Name()`; a Python `None` isn't a name) for the collection's own parameters, or a local event's name:

```python
name, removed = subsystem.add_parameter(collection, "None", "Gain", unreal.PropertyBagPropertyType.FLOAT, None, True)
subsystem.set_parameter_value(collection, "None", "Gain", "-3.0")
subsystem.bind_action_property(collection, "Play", 0, "Context.Sound.Container.ContainerData.Volume", "Gain")
```

`add_parameter` and `rename_parameter` return the name as stored and the bindings they removed, as a tuple.

- `add_parameter(collection, event_name, name, type, type_object=None, is_public=False, container_type=NONE)` adds a
  parameter of a type the tab offers and returns its name as stored, sanitized as the tab sanitizes it, and the
  bindings it removed. The tab offers Bool, Int32, Float, Double and String; Object, SoftObject, Class and SoftClass
  with the class they hold as `type_object`; and Struct with `unreal.SoundContainer.static_struct()`, which a binding
  on a Play Source's or Play Sound's whole sound container takes. It offers no Name, Text, Enum or other Struct type, so neither
  does the script. `container_type` (`unreal.PropertyBagContainerType`) makes it an `ARRAY` of any of these but the
  Struct, or a `SET` of an Object or SoftObject type, as the tab's container picker offers them; no `MAP`. A
  collection parameter can't take the name of an event or an audio object, here or in a loaded child collection. A
  public parameter can hide one of its name that bindings read; those bindings are removed, logged and returned. A
  new local parameter of an inherited parameter's name hides it with a fresh value;
  `override_inherited_parameter(collection, name)` copies the inherited one instead, with its type, value and access,
  as the tab's override button does, and returns the bindings the copy hides. An inherited array or set copies its
  value too, in the script and through the tab's override button.
- `rename_parameter(collection, event_name, name, new_name)` moves every binding that reads the parameter to the new
  name, in loaded child collections too, keeps its access, and returns the name as stored and the bindings it removed
  (those the renamed parameter can't drive, or now hides from the one that drove them). A change of case alone is
  ignored, as in the tab. It refuses a name that another parameter in reach of a moved binding already holds (an
  event's own, the collection's or a parent's), which the binding could read instead. This and the child-name rule of
  `add_parameter` are stricter than the tab, which checks neither (see Known issues).
- `set_parameter_type(collection, event_name, name, type, type_object=None)` sets the value type as the tab's type
  drop-down does, keeping an array or a set unless the new type can't be held in it, and
  `set_parameter_container_type(collection, event_name, name, container_type)` sets `NONE`, `ARRAY` or `SET` as its
  container drop-down does. Each keeps the value where the new type can hold it, removes the bindings the new type
  can't drive, here and in loaded child collections, logs a warning for each and returns them. `remove_parameter` and
  `set_parameter_public` do the same for the bindings they leave without a parameter that can drive them.
- `set_parameter_value(collection, event_name, name, value)` imports the default value from text, in the format
  `describe_event_collection` exports in `parameters`, and copies it into the properties bound to it; a string is its
  text, unquoted, and an array or a set is Unreal export text, as the Details panel copies it, such as `"(1.0,2.0)"`.
- `bind_action_property(collection, event_name, action_index, property_path, parameter_name)` binds a property,
  addressed as for `set_action_property`, to a parameter of the event, the collection or a parent collection whose
  type can drive it, as the binding menu and the sound container card do, and copies the value in. A Play Source's or
  Play Sound's whole sound container (`Context.Sound.Container`), an entry's wave
  (`Context.Sound.Container.SoundData[0].SoundWave`) and its MetaSound (`Context.Sound.MetaSound`) bind as the card
  binds them, each path only while the action holds its kind: binding the container removes the bindings inside it,
  and binding a wave removes the bindings on its entry's values, which then stay at their defaults. Play Sound's
  MetaSound takes an Object or SoftObject parameter of class MetaSound Source, and Play Source's an Object parameter
  whose class implements the MetaSound document interface, of the classes the Variables tab offers MetaSound Source.
  An entry's wave takes an Object or SoftObject parameter of class Sound Wave exactly, not of a subclass such as
  MetaSound Source, whose objects the container refuses. Where the card asks before removing them, the script removes
  them without asking and returns them (a binding the path itself had is replaced, not returned). The Inspector's
  binding menu asks first, as the card does, then removes those bindings in the same edit. It refuses what the card
  and the binding menu don't offer: an audio handle, a NoBinding or read-only property, a path inside a bound value, an
  entry's value while its wave is bound, a parameter of a subclass for its wave, and an entry's StopTime or DecayTime
  while its sounds loop.
- `unbind_action_property(collection, event_name, action_index, property_path)` removes the binding and leaves the
  value. `describe_event_collection` lists the bindings on each action, with `binding_levels`, where each binding's
  parameter is found as the binding menu shows it (`EVENT`, `COLLECTION`, which includes a parent collection, or
  `NONE` when no parameter can drive it), and the parameters of the collection and of each event, with type, type
  object, container type, value text and access.

Audio objects are hidden collection parameters: these functions refuse them and leave them out of `parameters`, and
`set_action_audio_handle` names them. Inherited parameters and the parameters of inherited events are read-only, as
other inherited content is.

Audio handles. The API calls an audio object, such as the Source a Play Source plays on, an audio handle:

- `describe_event_collection` lists them in `audio_handles`, the collection's own and inherited ones, sorted, each
  with its type, tags, description, `is_local` and, for an inherited one, `declared_by`.
- `set_audio_handle_tags(collection, name, tags)` and `set_audio_handle_description(collection, name, description)`
  set them as the audio object's Tags and Description rows do. Tags are stored sorted, once each whatever their case;
  a `None` tag is left out and a blank one raises. Only the collection that declares the handle edits it; an inherited one raises, naming that
  collection.
- `get_audio_handle_tags_in_use(collection)` returns the tags the Add Tag menu offers: those of the collection, its
  parents and the loaded or registered collections that inherit from it.
- `rename_audio_handle(collection, handle_type, old_name, new_name)` renames a handle the collection declares, as its
  Rename entry does. Every action of the collection that uses it follows, and it keeps its tags and description. A
  name anything else holds raises; a collection inheriting from it keeps the old name, which it then declares itself.

Structure:

- `add_parent(collection, parent)` and `remove_parent(collection, parent)` edit the parents the References tab lists,
  through the same property change as the details panel, so loaded descendants rebuild. Adding refuses a cycle, a
  duplicate, a collection the user can't see, and a transient parent of a saved collection. Removing turns an
  override of the parent's events into a plain local event and keeps bindings to the parent's parameters for
  validation to report.
  `describe_event_collection` lists the parents.
- `get_children(collection)` returns the paths of the collections that directly inherit from it, from the editor's
  collection registry.
- `copy_event(source, event_name, target, new_name="None")` copies a local or inherited event and returns the copy's
  name. Within one collection it is Duplicate Event; into another it is Add Existing Event, which clears bindings to
  collection parameters and renames an audio object whose name the target holds as something else; `new_name` can't
  be one of the copied audio object names. Without `new_name` the copy keeps `event_name`, or takes `event_name_N`
  when an event of that name, or a collection parameter or an audio object of its parameter name, holds it, as the
  editor names it.
- `clear_actions(collection, event_name)` removes every action of a local event in one undo step.
- `copy_actions(source, source_event_name, action_indices, target, target_event_name, target_index=-1)` copies actions of a
  local or inherited event into a local event, in the order given, at `target_index` or at the end, as copy and paste
  of actions in the editor does: each copy keeps its bindings, an audio object name the target holds as something else
  is renamed, and an instanced mix gets its own copy. The bindings no parameter of the target can drive are then
  removed, logged and returned.

Validation:

- `validate_event_collection(collection, raise_on_error=False)` returns each finding of the validation the editor
  runs, with its severity, message, event, action index, parameter and producer. With `raise_on_error` it raises
  when any finding is an error. Validation warns of each binding that does nothing, saying which case it is: its
  property path no longer exists on the action, or no parameter of the event, the collection or its parents can drive
  it. The next edit or a reload removes such a binding.
- `describe_event_collection` marks an action whose type no longer exists with `failed_to_load`;
  `set_action_property`, `set_action_audio_handle` and the binding functions raise for it, while `set_action`,
  `move_action`, `set_action_enabled`, `remove_action`, `clear_actions`, `copy_actions` and `copy_event` still accept it.
  `get_action` returns an empty struct for it.

Sounds, for a Play Source or a Play Sound, each as the action's card does it. An action plays a MetaSound or a sound
container, the two kinds its `Context.Sound` holds, and a switch from one to the other starts the new kind empty and
removes the bindings inside the old one:

- `set_meta_sound(collection, event_name, action_index, meta_sound)` makes the action play a MetaSound in place of a
  container, as the card's MetaSound entry does, and removes the source parameters the MetaSound doesn't offer;
  `None` clears it. Play Sound plays a MetaSound Source. Play Source plays a MetaSound Source or Patch that declares
  the UE.Source interface and an output format, and a Patch plays nothing yet. Any other asset raises.
- `set_container_sound(collection, event_name, action_index, sound)` sets Single mode's one sound, a Sound Wave whose
  class is exactly SoundWave, as the card's Single entry does; `None` clears it. A MetaSound raises and points to
  `set_meta_sound`, as does a wave of any other class.
- `set_container_sound_mode(collection, event_name, action_index, mode)` switches to a selector rule, one of
  `get_container_sound_modes()`, such as Random and Shuffle, as the card's Selector entry does, and each entry keeps
  its playback values. Single mode isn't one of the modes: `set_container_sound` sets it.
- `add_container_sounds(collection, event_name, action_index, sounds)` adds Sound Waves to the selector, making a
  Single mode action a Random selector that keeps its wave and a MetaSound action a Random selector of the new waves
  alone, and skips waves the action holds already. An empty entry takes a wave first, unless a binding supplies its
  wave. A MetaSound or a wave of any other class raises.
- `remove_container_sound(collection, event_name, action_index, sound_index)` removes a selector's wave. Its
  bindings go with it, and the bindings of the waves after it move down with them. Removing the last wave leaves an
  empty selector, as on the card. A Single mode or MetaSound action raises.

Each refuses an action whose whole container, Single mode sound or MetaSound a binding supplies, as the card does. A
selector takes only Sound Waves, and Single mode keeps only the first wave, so add the waves first and pick the rule
after. Set per-wave playback values with `set_action_property`:

```python
subsystem.add_container_sounds(collection, "Play", 0, [wave_a, wave_b, wave_c])
subsystem.set_container_sound_mode(collection, "Play", 0, unreal.SoundContainerMode_Shuffle.static_struct())
subsystem.set_action_property(collection, "Play", 0, "Context.Sound.Container.SoundData[1].EntryData.Volume", "-6.0")
```

Instanced mixes:

- `get_instanced_mix(collection, event_name, action_index)` returns the `SoundControlBusMix` an Activate Mix owns
  when it uses an instanced mix, from a collection the user can write, as it is the way in for edits. Edit its stages
  through the mix's own properties. `describe_event_collection`
  reports them as `instanced_mix_properties`. For undo, make the edit inside a transaction and through
  `set_editor_property`, which calls `Modify` on the mix, as in the example below.
- `set_mix_instanced(collection, event_name, action_index, instanced)` switches an Activate Mix or a Deactivate Mix
  between an asset mix and an instanced mix, as the card's source drop-down does. A new instanced mix starts as a copy
  of the asset it replaces; a Deactivate keeps the name of an instanced mix it had, or takes the only one. Where the card
  asks for a name the action lacks, as for a Deactivate with several instanced mixes to pick from, the script leaves it
  unnamed: the name is an audio object, so set it with `set_action_audio_handle`.
- `copy_instanced_mix_from_asset(collection, event_name, action_index, asset)` replaces the instanced mix's Duration,
  Retrigger and stages with a mix asset's, as the card's Copy From Asset does, in one undo step.
- `save_instanced_mix_as_asset(collection, event_name, action_index, package_path, asset_name)` saves a copy of the
  instanced mix as a new, unsaved Control Bus Mix asset and returns it, as the card's Create Asset does; the action keeps
  its instanced mix. An existing asset, a folder the user can't write and a bad name raise. Creating the asset isn't
  undoable, as in the editor.

```python
mix = subsystem.get_instanced_mix(collection, "Duck", 0)
with unreal.ScopedEditorTransaction("Duck music"):
    mix.set_editor_property("mix_stages", [unreal.SoundControlBusMixStage(bus=music_bus, value=unreal.SoundModulationMixValue(target_value=0.5))])
```

Audition drives the Event Collection Editor's own audition, as `unreal.MetaSoundEditorSubsystem`'s preview drives its
open editor, so open the collection's editor first:

```python
unreal.get_editor_subsystem(unreal.AssetEditorSubsystem).open_editor_for_assets([collection])
subsystem.set_event_auto_audition(collection, "Play", True)
subsystem.start_audition(collection)                  # as the toolbar's Start Audition: fires Play
subsystem.fire_audition_event("Hit")                  # as the event's play button does
subsystem.set_audition_float_parameter("Gain", 0.5)   # for the events fired after
subsystem.clear_audition_parameters()
subsystem.stop_audition()
```

- `start_audition(collection)` starts the audition of the editor open on the collection, as its Start Audition button
  does, firing each public event, local or inherited, whose auto-audition is on in this collection; a running audition
  keeps running. It raises when no Event Collection Editor is open for the collection, and when the editor's preview
  scene has no audio device (as under `-nosound`), in which case the editor's own audition doesn't start either. The
  other audition functions act on the editor of the collection last passed to it.
- `stop_audition()` stops it, as the Stop Audition button does, and forgets it, so the other audition functions raise
  until `start_audition` is called again; `is_auditioning()` says whether it runs. The editor's
  own buttons, a binding edit it confirms, the end of a PIE session and closing the editor stop it too.
- `fire_audition_event(event_name)` fires a public event, as the event's play button does, which starts the audition,
  without its auto-audition events, when the editor stopped it; after `stop_audition()`, call `start_audition`
  first. It raises for a missing or private event, and when the editor was
  closed.
- `set_audition_float_parameter(name, value)`, `set_audition_int_parameter` and `set_audition_bool_parameter` override
  a public collection parameter, the collection's own or inherited, of a matching single type, for the events fired
  after; `set_audition_parameter(name, value_text)` does so for any single type, from text in the format
  `set_parameter_value` imports. The type is checked against the public parameter the audition writes, a public
  parent's past a private one of the name in the collection. They raise when no audition runs, for a missing parameter,
  a private one (the executor would drop the write), an array or set, a type the value can't set, and a non-finite
  float. `clear_audition_parameter(name)` drops one override, raising when there is none, and
  `clear_audition_parameters()` drops them all.
- `get_audition_parameters()` returns each overridden parameter's name and value, as text in the format
  `set_audition_parameter` imports. It raises when no audition runs.
- `set_event_auto_audition(collection, event_name, auto_audition)` and `get_event_auto_audition` set and read the
  event's audition toggle, for public events, local or inherited. Setting it is one undoable edit. The flag is
  transient editor state: a save doesn't clear it, but it isn't written to the asset.

The audition is the editor's: it plays on the editor's preview scene and device, follows the editor's focus muting, and
follows edits of the collection's parameter defaults, script edits included. Script starts, stops, fired events and
parameter overrides log under `LogSubsonic`.

The Content Browser preview, saved with the collection, as the editor toolbar's preview event and Timeout set it:

- `set_browser_preview_event(collection, event_name)` sets the event the Content Browser's play button plays: a public
  event, local or inherited, or `None` to hide the button. A private or missing event raises.
- `set_browser_preview_timeout(collection, enable_timeout, seconds=0.0)` stops the preview by itself after `seconds`;
  without it, the preview plays until stopped. A negative value raises.
- Each is one undoable edit, and `describe_event_collection` reports `browser_preview_event`,
  `browser_preview_timeout_enabled` and `browser_preview_timeout`. `USubsonicEditorSubsystem.play_event_collection_preview`
  plays the preview without an open editor.

Source parameters, on the stores of Play Source and Play Sound (`Context.SourceParameters`), Set Parameters
(`SourceParameters`), the Parameters modifier and the MetaSound Template, named by their property path as
`describe_event_collection` lists the action's properties:

- `get_source_parameter_candidates(collection, event_name, action_index, store_path)` lists what the store's Set
  Parameter menu offers: the inputs of the sound a context plays, such as a MetaSound's, and the built-ins, less those
  set and those the action hides, with each one's group and type. `get_source_parameter_names` lists those set.
- `set_source_parameter(collection, event_name, action_index, store_path, parameter_name)` sets a candidate at its
  default, the sound's own where it has one, as picking it in the menu does.
- `add_custom_source_parameter(collection, event_name, action_index, store_path, parameter_name, type, type_object=None,
  container_type=NONE)` adds an input no candidate lists to a store outside a sound context, such as Set Parameters', as
  its Add Custom Parameter menu does: Bool, Int32, Float or String, or Object with a class the menu lists, as a single
  value or an `ARRAY`. A context store, which has no such menu, and a built-in, hidden or set name raise.
- `remove_source_parameter(collection, event_name, action_index, store_path, parameter_name)` removes one, as its row's X
  button does.
- `set_action_property` sets one's value, as its row does, at the path a binding to it uses:
  `<store_path>.Parameters.<name>`, with the name sanitized as a property name, such as
  `Context.SourceParameters.Parameters.Volume`.

A sound container parameter's value is the container's export text, conformed on import as the Details panel conforms a
container no action holds (Single mode keeps one entry, and either mode clears a wave that is not exactly a SoundWave,
keeping its entry). Build it from
`describe_event_collection`'s exported value, or write it out:

```python
sounds = '(Mode=/Script/SoundContainer.SoundContainerMode_Random(),SoundData=((SoundWave="{}"),(SoundWave="{}")))'.format(wave_a.get_path_name(), wave_b.get_path_name())
subsystem.set_parameter_value(collection, "None", "Sounds", sounds)
```

Favorites, on `unreal.SubsonicEditorSubsystem`:

- `get_favorite_events(collection)`, `add_favorite_event(collection, event_name)` and
  `remove_favorite_event(collection, event_name)` read and set the stars of the event rows. An inherited event's
  star belongs to the collection that defines it. Favorites are per-user editor settings, outside undo.

View settings, on `unreal.SubsonicEditorSubsystem`, per-user and outside undo:

- `get_event_picker_organization()` and `set_event_picker_organization(organization)` read and set how the Copy
  Existing Event menu groups events: `COMPOSITION` (by collection inheritance) or `FOLDER` (by the content folder each
  collection is saved in). The menu uses it the next time it opens.
- `get_action_event_view_mode(action_type)` and `set_action_event_view_mode(action_type, mode)` read and set where
  actions of a type edit: `SIMPLE` is View as Lane Editor, `ADVANCED` is View in Details Panel. Open editors follow
  at once. An action type with no lane editor always edits in the Details panel.

## Extending the plugin

### Adding an action type

Declare a USTRUCT deriving from `Core::FSubsonicEventActionBase` with a `DisplayName` -- that is what
the Add Action menu shows -- and `meta = (Category = "...")` naming its group in that menu, such as
`Generator Source`, `Sound` or `Modulation`. A subclass with no `Category` takes its nearest
parent's; a type with none sits at the top level. There is no registration step; the editor
discovers action types by reflection.

Then:

- Mark identifiers and configuration discriminators (`Name`, trigger modes, curve selectors)
  `meta = (NoBinding)` and read them directly. Leave value properties unmarked.
- Give a member that addresses an object a data store holds, such as a sound or a generator
  source, the data store's handle struct as its type, such as `FGeneratorSourceHandle`, the name `Handle`,
  and `meta = (NoBinding)`, so the editor offers it a handle selector labeled with the handle type. Read
  the handle's name with `GetAudioHandleName(MemberPath)`; the member's own value carries nothing. See
  `SubsonicCore/Public/SubsonicDataStoreHandle.h` and `SubsonicEditor/Private/SubsonicAudioHandleTypes.h`.
- Read value properties through `ResolveParameter<T>`. See
  [the binding policy](#action-property-binding-policy).
- Reach data store state through `FindDeviceSubsystem<T>(FExecutorScopeKey)`, never by reaching for
  `FAudioDeviceManager` from core.
- Override the editor-only hooks you need: `GetHeaderFormat`, `GetDisplayInfo`, `GetEditorIcon`,
  `IsDataValid`, `IsPropertyVisible`, `OnPostLoad`, `OnPostEditChange`, `InitializeDefaultName`.
  `IsDataValid` is handed the collection being validated, so an action can check what it names
  elsewhere in it, such as the event a Delay Event executes.
  `GetHeaderFormat` makes the row header read as a sentence around the type picker, the handle selector
  and asset pickers, such as `{Type} of {Handle} to {Modifier.Attenuation}`. `GetDisplayInfo` follows
  the header, so it leaves out what the header shows. `InitializeDefaultName` only reaches an action
  with no handle struct member: the others are asked for a handle on the action card.
- Optionally, give the action an inline card in the Event Tree: implement
  `ISubsonicActionEventViewCustomization` and register a factory for its struct with
  `FSubsonicActionEventViewRegistry` in the editor module's `StartupModule`, unregistering in
  `ShutdownModule`. Override `IsAvailable` to drop the card while the action is in a state it does not
  present, or `HasBody` to keep the row's header content while the action has nothing to show in a
  body. `CanAcceptRowDrop` and `AcceptRowDrop` take a drop on the row, such as a Content Browser asset,
  and `GetRowDropRefusal` says on the drag why the row refuses one. Write through `FScopedActionEdit` so every card edit is one undo entry and follows the same
  rebind policy as a Details edit.

Full contract in `SubsonicCore/Public/SubsonicEventCollection.h`.

### Adding a modifier

Derive from `FSubsonicEventAction_ActiveSoundModifierBase`: a modifier operates on the
`FSubsonicActiveSoundInstance` its owning action already resolved, so its `Execute` takes that target directly. A
one-modifier action shell makes the same modifier available as a first-class action.

Mechanics in `SubsonicEngine/Private/StandardActions/ActiveSound/SubsonicActiveSoundModifierBase.h`.

### Adding a data store

Derive from `USubsonicDataStoreBase`. There is no registration step, but two traps decide
whether it works at all: chaining `Super::Initialize` / `Super::Deinitialize`, and
`OnExecutorUnregistered` as the only teardown signal.

A data store that holds named objects declares a handle struct deriving from
`Core::FDataStoreHandle` and adding no members, with the `DisplayName` the editor shows for its handles, and returns it
from `GetAudioHandleType`. No two data stores share one. Give the struct a `DefaultName` too, such as
`meta = (DefaultName = "Source")`: while a collection has no handles of the type, the handle selector
suggests that name, numbered (`Source_01`). A `PluralName`, such as `"Sources"`, names the Variables tab category that
lists its handles; without one the category takes the `DisplayName`. The standard handle structs are in
`SubsonicEngine/Public/StandardDataStores/SubsonicStandardDataStoreHandles.h`.

Full recipe, and the test for whether a data store is warranted, in
`SubsonicEngine/Public/StandardDataStores/SubsonicDataStoreBase.h`.

## Architecture

| Module | Type | Role |
|---|---|---|
| `SubsonicCore` | Runtime | The authoring model with no engine-audio dependency: collection / event / action definitions, parameter stores, the binding resolver, handles, the executor, the registry interface, and validation. |
| `SubsonicEngine` | Runtime | Everything touching the audio engine: the asset UObject, the subsystem and registry implementation, the shipped actions, and the data stores owning sounds and generator sources. |
| `SubsonicEditor` | UncookedOnly | The asset editor and its audition preview world, details customizations, the binding chip, the parameter-bag schema, the Blueprint K2 nodes, the subsystem holding the action, collection, and favorite registries behind the event picker, and the Python authoring subsystem. |
| `SubsonicEngineTest` | UncookedOnly | CQTest coverage for the model, binding, asset tags, and Delay Event's parameter overrides. |

Dependency direction is strictly `SubsonicCore <- SubsonicEngine <- SubsonicEditor`. Subsonic depends on the SoundContainer plugin, whose `FSoundContainer` Play Source and Play Sound play from, unless they play a MetaSound in its place; `SubsonicEngine` exposes it in its public headers and so depends on it publicly. Its README covers the container itself. `SubsonicEditor` depends on its `SoundContainerEditor` module, whose knob banks and lanes the card hosts. `SubsonicCore`
never includes an `AudioDevice` header; runtime code needing one lives in `SubsonicEngine` behind
`FindDeviceSubsystem`, and the collection editor owns a device of its own. `SubsonicEditor` cannot
see `SubsonicEngine` private types, and reaches them by reflection off metadata markers.

### Editor versus cooked

| Behaviour | Editor | Cooked |
|---|---|---|
| Event lookup | `FindEffectiveEvent` -- local, then ancestors | `FindEvent` -- local only |
| Inherited content | Resolved on demand | Folded into local storage at `PostLoad` |
| Private parameters | Present, seeded into bound properties, passed over by the runtime read, which stops at an event's own one | Stripped at cook, audio handles aside, the bindings an event's own one drives moved under `<Constant>` |
| Binding staleness | Re-validated on load, edit, undo, ancestor refresh | Never re-validated |
| Validation | Runs on editor open, edit, audition, and asset check | Does not exist |

### Threads

The generator-source path is where threading matters at runtime. `FInstanceSources`, the parameter
store, and proxy creation are game-thread; the parameter transmitter is audio-thread; the generator
and its inner generator belong to the **audio render thread** once initialized and may only be
reached through `FSubsonicRelay`, which batches a tick's commands into a single hop. Details in
`SubsonicEngine/Private/StandardDataStores/SubsonicGenerator.h`.

## Cooked builds

Two transformations happen on the way to a package, and both surprise people.

**Private parameters are stripped.** `FSubsonicParameterStore::Serialize` drops every non-`Public`
name on a cooking save but the audio handles (`IsKeptByCook`), and `FSubsonicEvent::Serialize`
moves each binding an event's own Private parameter drives under `<Constant>`
(`BindingUtils::GetConstantBindingName`), a key no parameter can hold, so it reads nothing. A binding
to a Private parameter plays the value the editor seeded into its property, in the editor as in a
package, a nested one inside a struct another binding supplies included, as `ResolveParameter`
leaves a nested binding that reads nothing the value seeding set. A binding to a collection's Private parameter plays a Public
parameter of its name in the collection's levels instead, where one can drive it. **The
default for an unmarked parameter is `Private`** -- that is the usual cause of a parameter that
Blueprint or Verse cannot set, and of a local override that an inherited Public parameter beats.

**Inheritance is flattened once.** In a cooked build `PostLoad` folds inherited events and Public
collection parameters into local storage, `GetEffectiveAncestors` returns empty, and the executor
resolves against local storage alone. The flatten mutates in-memory state only, so cook output stays
independent of ancestor content.

Handles are Private collection parameters, so no script writes them, and the cook keeps them anyway,
tags included, so the flatten folds inherited ones in; `ForEachAudioHandle` then visits every handle as local,
with its tags. An action reads its handle's name from its binding, which is not editor-only either.

Editor-only machinery is compiled out wholesale: the access map, binding mutators, the validation
pass, and the action base's presentation hooks. `Bindings` itself is **not** editor-only -- it is a
plain UPROPERTY so the cooked `GetParameter` path can consult it. An editor build that loads cooked
data, which has no access map, marks each parameter in it Public, the only ones a cook keeps.

Diagnosing "works in the editor, not in the package", in order:

1. Is the parameter marked `Public`? Unmarked means `Private` means stripped, and seeded as a
   constant in the editor and a package alike.
2. Is the property actually bound? Without a binding no store is read.
3. Can the parameter's type drive the property? A binding reads only a parameter the binding gate
   admits: the property's own type, the other real width, or an object of the property's class or a
   subclass for an object or a soft object property. Integer widths never mix. A parameter of another
   type is passed over, and without one the action's authored value stands.
4. Did you rely on validation? Nothing validates at runtime.

## Development conventions

Epic's engine-wide C++ standard and the usual house style apply as normal. Everything below is
specific to this plugin.

### Documentation

**One README, plus per-feature detail in the header that owns the feature.** The README is the single
orientation read; a header is the single depth read; nothing appears in both. Restating a header's
detail here means paying for it twice on every future task.

A type's comment may describe the feature, its cross-system flow, and how to extend it. Per-member
comments keep the strict rule: describe only what the member does locally, never how a caller uses it
or how a value flows onward.

**On a reflected declaration the comment is the editor tooltip.** UHT turns the comment above a
`USTRUCT`, `UCLASS`, `UENUM`, enum value, `UPROPERTY` or `UFUNCTION` into its tooltip, whole. Where a
user can see it (a type in a picker, a property, an enum value, a Blueprint node), open with a
sentence or two in plain words and no code names, then put the developer notes on `//~` lines below
it, which UHT leaves out of the tooltip. A type no user sees (`Hidden`, a base, a test type) may keep
its notes in a `/** */` block.

A code change that adds, removes, or reshapes a feature updates its documentation in the same
changelist. Where documentation and code disagree, the code is right and the documentation is the
defect. Documentation describes what *is* -- no change narration, no version history, no changelist
or ticket references.

### No backward-compatibility code

Do not add `CoreRedirects`, `FCustomVersion` scaffolding, `PostSerialize` migration hooks,
deprecation shims, `UE_DEPRECATED`, or "legacy path" members. When a member's name or type changes,
change it; in-development assets can be re-authored. **API-breaking changes are acceptable.**

### Keep the exported API surface small

The cheapest breaking change is one with no callers, so the default is not to export. Advance a step
only when something forces it: private header, then no export macro, then `MinimalAPI` on reflected
types, then `UE_INTERNAL` on anything exported that is not meant to be called from outside the
engine.

**`UE_INTERNAL` is not deprecation**, and the ban on `UE_DEPRECATED` above does not apply to it. The
two share an underlying attribute for opposite purposes: `UE_DEPRECATED` means "this is going away",
`UE_INTERNAL` means "this is not yours to call". Use it liberally. While the plugin is experimental, every
function the public `StandardActions` and `StandardDataStores` headers declare, other than an override of an
interface declared outside them, is `UE_INTERNAL`.

### Action property binding policy

Identifiers and configuration discriminators get `meta = (NoBinding)` and are read directly off the
UPROPERTY -- making them parameter-overridable would make an action's target unpredictable from the
asset. On a struct or array member, `NoBinding` covers its fields and elements too. Value properties
carry no markup and resolve through the parameter chain.

**Read value properties through `ResolveParameter<T>`**, which returns a copy rather than a pointer
that can be null, and overlays bindings nested inside a USTRUCT, outermost first, so the binding
nearest a value sets it: a field's own binding overrides one on the struct that holds it, and a
nested binding that reads nothing, a constant, leaves its field the value seeding set. Every
binding, top-level or nested, reads the parameter the binding gate lets drive its property, converted:
a `Double` bag entry -- which is what Blueprint produces for a float pin -- drives a `float` field,
and an object parameter a soft object field. `GetParameter<T>` returns a pointer into bag memory, so
it reads a parameter of the property's own type only, and refuses a real or soft object `T` at
compile time. A fixed-size array property (`T Field[N]`) takes no binding, since a parameter holds one
value. `SubsonicEventCollection.h` has the mechanism.

**A binding reads the parameter of its name a cooked build reads**, which has only the public ones:
the event's own when it can drive the value, else, through the collection's own parameters and then
its ancestors', leftmost first, the first public one, which ends the search whether or not it can, as
a cooked build folds those levels into one bag that keeps the first public parameter of a name. With
no public parameter of the name that drives the value, the nearest private one that can is a
constant the editor seeds into it, which nothing at runtime replaces: a cooked build strips it, and
the editor's runtime read passes over it. `BindingUtils::FindBindingSource` holds the rule, and the binding menu, the
editor's value seeding (`BindAllParameters`, outermost first) and stale-binding detection
(`FindStaleBindings`) all use it, so they show the parameter that plays.

## Testing

Coverage is CQTest editor automation in two modules, registered under the `Audio.Subsonic` category.
Runtime model tests live in the `UncookedOnly` `SubsonicEngineTest` module; editor-side model tests
live in `SubsonicEditor` under `Private/Tests`, next to the private types they cover:

| Category | Module | Covers |
|---|---|---|
| `Audio.Subsonic.Engine` | `SubsonicEngineTest` | Collection creation and executor dispatch; a binding playing the same value in the editor as in its collection cooked, pruned and flattened, with a collection's private parameter giving way to an inherited public one, an event's own private parameter shadowing the collection's public one of its name, through an executor write of that name too, with the cooked event moving its binding under the constant key, and a constant inside a struct a binding supplies, in the editor and cooked, an executor write, and a private constant under a public parameter of another type, the event's or the collection's over an inherited one, with every authored value changed after seeding so a live read shows; and a store loaded without editor-only data reading its parameters as public, and a merge taking a soft object parameter's class along with its value; validation warning of a collection's private parameter an inherited public one of its name replaces, and of no constant, an event's own private parameter included; a write of a public collection parameter reaching no binding the event's own private parameter of its name drives, which a cook moves under the constant key; no script writing a handle, even one marked public; a Sound action sound: when it counts as playing, a restart's completions, Set Sound restarting it, a finished listener heard once per owner, no UAudioComponent created by playing; the completion queue recording and settling in order, and counting what is still to settle while earlier completions settle; script writing only Public parameters, an executor dropping a Private, an event's or an undeclared name and an execution all but its event's Public ones; a changed Public collection parameter reaching only the actions that observe a binding on it, once each with the value they now read, and not for the value it holds already, a Private parameter, an event's own, a disabled action or one that observes nothing, a clear, or a replace that leaves it out, bringing the collection's value back, and an edit in the editor reaching a Private parameter's observers with its seeded value |
| `Audio.Subsonic.Engine.CollectionAssetTags` | `SubsonicEngineTest` | Event duplication semantics, asset-registry tag round-trip |
| `Audio.Subsonic.Engine.BrowserPreview` | `SubsonicEngineTest` | The Content Browser preview settings a new collection starts with; the events a preview can play, the public ones of the effective set; a negative timeout clamped; the settings moving with the definition; the preview event cleared when its event is removed, made private or taken away by an ancestor, at the ancestor's refresh, and kept when removing an override leaves a public inherited event, the timeout left as it is; the asset tag naming only an event the preview can play |
| `Audio.Subsonic.Engine.SoundContainer` | `SubsonicEngineTest` | Subsonic's layer of the sound container: the container's warnings reaching an action's findings with their severity and message from the ActionConfig producer; the built-in store taking the shared levels and the entry's window; finding containers inside an action, and gathering the Load with Parent waves of enabled actions; an object parameter driving a soft wave while a soft one never drives an object; Play Sound's container and rules (the exact waves Play Source plays, with a window end and a fade out but no release), its play reaching the device with the stacked level, pitch and low pass, a live edit reaching the playing sound with the values of the entry it plays even where entries share its wave, a play inside its window's fade out fading from the level the fade reached, its play starting with its modulation routing and a live edit of the routing reaching the playing sound, and its window end fading the sound out at its time; and a binding on the whole container leaving only itself to bind, with the bindings inside it, its shared values' included, which would override it, warned of and removed; a loop leaving every entry's stop and decay out of binding, their bindings removed, and the other values bound; and a binding on a wave holding its entry's values at their defaults, without their bindings, and leaving the other entries' values alone; the levels and the holder a binding path names, the key that carries them, and the paths in a parameter store; a store keeping only the parameters changed bindings set, a binding on the whole store passing over a parameter with a binding of its own; and a play following only the bindings that changed, a level's own binding read with no container, and a binding on the container supplying only the levels no nearer binding sets, though still every level's random offset, its entry's only while the entry holds the playing wave or a binding on its wave, nearer than the container, supplies it, and leaving a value the event passed; each consumer's paths to its container and to the MetaSound it plays in the container's place; gathering Play Sound's soft MetaSound with the Load with Parent waves, but not Play Source's hard one or a disabled action's; and pruning Play Source's or Play Sound's parameters keeping them while a MetaSound is set that gives no sound, Play Source's patch or a Play Sound path whose asset is no MetaSound Source, and dropping them once none is set |
| `Audio.Subsonic.Engine.ActiveSoundActions` | `SubsonicEngineTest` | The Sound actions run by an executor: Play Sound playing under its handle on the device with no UAudioComponent, a released one-shot playing on and tracked until its completion, a stopped sound still finishing when its name is reused, Execute On Finished running its event once and not for a start the device rejected, and a sound stopping on the device when its owner is destroyed or its executor unregisters, even while something still holds it, and never playing again once released; a play giving way when the owner's actor sound parameters hand its name to a new sound, so no looping sound is left without a handle; the Loop playback mode looping a wave that ends by itself and the next play stopping the loop; the Limit trigger mode playing no more sounds than its Max Count, and at least one, counting a finished sound out before its report settles, and a play at a lower Max Count stopping the oldest sounds down to it before it ignores the play, and one whose container has no wave to pick stopping none; the Steal trigger mode stopping the last sound at a Max Count of 1, though it ends by itself, and the oldest sounds past a higher one; Play Sound starting with its Attenuation and Concurrency modifiers; a short loop starting out of range, where the device turns a short one-shot away; the One Shot playback mode playing a wave that loops by itself once; a MetaSound following the trigger mode only when it declares the OneShot interface, and without it playing until the next play stops it; the modes Play Sound shows for each sound; and Stop Sound releasing the sound over its release time; and a playing sound following a Public collection parameter its pitch is bound to, moved by its play's random amount, and not a Private one; Play Sound's MetaSound kind playing its MetaSound Source on the device; and its validation warning of a MetaSound path that loads no MetaSound Source, as a deleted asset's does, unless a binding can supply the MetaSound |
| `Audio.Subsonic.Engine.GeneratorSourceActions` | `SubsonicEngineTest` | A new Play Source context holding its one empty entry, with the playback values it reads; Single mode playing its one entry only while it holds an exact wave, and a selector keeping only exact waves to pick; the MetaSound kind playing its MetaSound in the container's place, each switch starting the new kind anew, and the kind taking a MetaSound that declares UE.Source and an output format, but playing only a MetaSound Source; an object parameter whose class implements the MetaSound document interface driving the MetaSound, and a wave or a soft reference not; how a mode change keeps what the mode plays and each entry's values; the binding paths naming the container and resolving into its playback data, a renamed parameter taking its bindings into the container along, finding its new name only among the parameters the binding's event can read, a collection parameter found past an event parameter of its name that cannot drive the value, two renamed parameters both taking the name they share, and a wave parameter renamed in place taking its wave's binding along past another wave parameter bound nowhere, by the ID the rename keeps, and a collection wave or an event container renamed through the edit notification the Variables tab sends, which reaches the rename prompt, and an undo of the rename keeping the parameter Public; a binding reading past such an event parameter, neither stale nor left unseeded; a field's own binding overriding one on the instanced struct that holds it, whichever came first, and seeding its own value; a binding on the whole container supplying its entries, mode and playback mode under the shared values' own bindings; a top-level field reading every parameter the binding gate lets drive it, converted, and never an integer of another width, and a fixed-size array field taking no binding; a collection parameter of another type hiding an ancestor's of its name only while public; a rename never taking bindings to a parameter an event's own of its name comes before, while a clear candidate beside it is still found; an edit dropping the bindings of entries past the container's end; how the trigger and playback modes decide whether a sound loops, whether the next play stops it, and how many may play, including a MetaSound with and without the OneShot interface; a pick at its Max Count loading nothing, in Single mode and in a selector; Steal stopping the oldest sources to make room, and Limit at a lower Max Count stopping them down to it before it ignores the play, and a play whose container has no wave to pick stopping none; the sounds Play Source warns on in each mode and kind, a container holding no exact wave, a MetaSound that is no source it can play and a selector's entries no play plays among them, and a wave a binding can supply left to the play; and the modes the Inspector shows for each sound; Play Source's MetaSound kind playing nothing, with a warning, for a MetaSound Patch it takes, and a MetaSound Source through its own generator, which Max Count leaves out as it plays until stopped, and which the executor keeps, so one that only an execution's parameters pass stays the name's playing sound through a garbage collection, while `au.NumGeneratorSources` leaves it a generator source |
| `Audio.Subsonic.Engine.ControlBusMixActions` | `SubsonicEngineTest` | Activate and Deactivate Mix validation and display info |
| `Audio.Subsonic.Engine.InstancedControlBusMix` | `SubsonicEngineTest` | Validation and display info of an instanced Mix action, the collection check of instanced mix names, how a copied instanced Activate Mix gets its own mix and a unique name, and how a switched one gets its own mix |
| `Audio.Subsonic.Engine.DataStoreNames` | `SubsonicEngineTest` | The namespace events and collection parameters share (a local clash, clashes with an inherited event or parameter, case, handles); handles as Private entries that a sync keeps Private and a cook keeps with their tags, where it strips a Private loose parameter; the runtime flatten folding a cooked parent's handles in, tags included; a local handle shadowing an inherited one; an action reading its handle's name from its binding; each standard handle struct belonging to exactly one data store; validation of an action with no handle and of a name another type holds; gathering the tags of a store's handles; a sync clearing the name of a hidden handle member; a name whose entry another ancestor's declaration can't take (two parents declaring it with two types, a collection's own entry against its second parent, a parent narrowing an entry its child resolves to the wider one); a handle declared twice (by a child and its parent, or by two parents, but not by parents sharing one ancestor's) |
| `Audio.Subsonic.Engine.EventDispatchActions` | `SubsonicEngineTest` | Delay Event's parameter overrides: validation flagging each override its event does not define, marks Private, or defines as another type, but not against an event the collection does not define or a bound event name; execution forwarding an override of the event's own parameter while dropping one of a collection parameter it would shadow; and a pending delay keeping a UObject it forwards from GC until its executor stops |
| `Audio.Subsonic.Editor` | `SubsonicEditor` | Event view registry lookup and scoped action edit transactions; when the Play Source card shows, sound acceptance, drop rules in each mode, a mode change keeping the entries the mode plays and their values, the parameter named in its place (the container's in either mode, over a leftover one on a wave, else Single mode's wave's, the MetaSound's in the MetaSound kind, and none for a selector's bound wave), and the Set Sound (which keeps the entry's values, its window, fades and release scaled to a new wave's length unless bound, a first wave, as one dropped on an empty selector row or filling an empty entry, scaling them from the knobs' 10 s span), mode and rule, Add Waves (which keeps a selector's rule, and fills an empty entry a binding keeps before appending) and Remove Wave (which moves later bindings, on waves and values, with their entries) transactions; the MetaSound picker offering each action only the MetaSounds it plays, a MetaSound set in the container's place in one undoable edit and Single or Selector starting a new container, the MetaSound's binding standing in for the drop-down and keeping the kind, and a Play Sound card playing a MetaSound Source in place of its container; the value each bank knob and lane handle edits, each wave's own values and time limit, bindings and their paths, and the knob edit and the confirmed bind and unbind transactions, which seed a bound value; the level a binding reads its parameter from (an event's own before the collection's, by name and for a target), a collection parameter offered and named under an event parameter of its name that cannot drive the value, as the runtime passes over that one, an ancestor's parameter hidden only by a public one of its name, and an entry's wave offered a Sound Wave parameter but no MetaSound Source one, which the type gate admits; the knobs that randomize, every one of a wave's and the shared level, pitch and filters, the offset an Alt drag sets, and its readout and typing; turning randomizing on and off and setting the offset, each one undoable edit, stopping setting the offset back to zero, a read-only row and an entry's value writing nothing; a reset stopping randomizing in the value's edit, the offset back at none, an offset written with Randomize off cleared too, and a read-only row writing nothing; a wave's value randomizing in its own entry, a wave a binding supplies refusing it, and its time offset scaling with a new wave; a bound value still randomizing, its offset set on its own, no random offset taking a binding, and a reset keeping the value's binding; the parameter types offered, only those a binding takes, Vector, Rotator and Transform left out, the sound container a single value only, and an object class an instanced modifier holds, Play Sound's attenuation, offered; a time knob binding before a sound is picked; a bound time value, or one the action leaves out, holding no other time back; a binding on an entry driving the knobs inside it; the knobs a loop grays out and the lane it draws, Play Sound's with the wave before its start; the Loop toggle writing the container's playback mode in one undoable edit, a loop taking the stop's and the decay's bindings away in the same edit, and both then taking none; binding a wave, and the whole container, which takes the bindings inside it away, its shared values' included, in the same undoable edit and leaves nothing inside it to bind, the card's edits to its entries and playback mode writing nothing while it is bound; binding a wave holding its entry's values at their defaults, without their bindings, in the same undoable edit, its knobs then taking no binding, and the confirmation of either binding naming the bindings on that entry's values alone, as the whole container's names those inside it; action type menu groups (a parent's Category, every standard action grouped, the Delay Event actions under Event) and listing (a Hidden type left out, as an Abstract one is; no Fade In or Fade Out Sound action, and their modifiers and Execute On Finished hidden); names (which action members are handle slots, the names a collection and its parents declare for a type, a new name adding an entry and a binding in one undoable edit, an entry going with the last action that uses it, recency order, which names carry over when an action's type changes, how typed text becomes a name, the names events, loose parameters and other types hold being refused, renaming a local name and not an inherited one, a rename leaving another local entry of the new name alone, the default name each type suggests, numbered past the names in use, and pasted actions giving up a name an event or a parameter of another type holds); the audio object edits (one undoable edit per tag change, an inherited name's tags staying its parent's, a child's unused entry for an inherited name going, a description as one undoable edit that children show and can't change, the tags offered from the collection, its parents and the collections inheriting from it); the Variables tab's audio object rows (a group per handle type in display name order, names in order within it, each name's uses and the collection's own uses, where an inherited name comes from, only the names the collection's events use, and an edit showing as a change); the parameter an edit in the Variables tab names for the audition to follow (the first past the store's bag and the bag's Value node, and none for a paste over the whole bag); action row headers (how a header format splits into words and member arguments, the widget each argument shows, an asset picker for a set of assets, what an action with no format reads as, and the sentences the standard actions read as); Activate Mix card model, transactions and read-only rules, the Mix action views, and the audition (Duck/Unduck, reset); the instanced Mix source, its name counting as an audio object only while instanced, copy from an asset, and each executor's own instanced copy in audition; the scripting subsystem's collection, event, action, audio handle and Play Source and Play Sound container sound edits, an action set whole checking only a wave it changes and no binding can supply, refusing one that is not exactly a SoundWave, and a MetaSound no binding can supply that the action can't play, as `SetMetaSound` refuses it, and the edits it refuses (inherited events, read-only collections, bound and read-only paths, an entry's values while a binding supplies its wave, and paths that change which sound plays, pointing to `SetMetaSound` and `SetContainerSound`), its parameter edits (each type the Variables tab offers, at both scopes, and those it doesn't; a rename moving the bindings that read the parameter, in loaded child collections too, and refusing a name another parameter in reach of them holds; a retype, removal or access change dropping only the bindings it breaks and returning them; names a loaded child's events and audio objects hold being refused; an inherited parameter overridden with its type, value and access; undo restoring a parameter with its bindings, in a child no editor made transactional too) and its bindings (a parameter of the event, the collection or a parent, the value copied in as the binding menu copies it, and the container, a wave and each consumer's MetaSound bound as the card binds them, the MetaSound to an Object parameter, with the bindings they replace, as the Inspector's binding menu binds them too, a MetaSound Source parameter refused for an entry's wave, and the level each binding reads its parameter from); its audio handle edits (the handles a collection shows, own and inherited, with their tags and descriptions, tags, descriptions and renames as the editor's rows make them, and the inherited ones refused); its action copies (as paste of actions copies them, across collections and within one); array and set parameters (added, retyped, set from text, and overridden with their values, as the Variables tab's override button overrides them too); its sound edits (the MetaSound, Single mode's wave, the selector rules, Add and Remove Waves as the card makes them from each kind and mode, each refusing what the action can't play and what a binding supplies, and a sound container default conformed as the Details panel conforms one); its source parameter edits (the Set Parameter menu's candidates of a context store and a bare store, a pick, a custom parameter and a removal, and the paths and inherited events refused); its instanced mix edits (the source switch, Copy From Asset and Create Asset as the card makes them); its audition of an open Event Collection Editor (refused without an editor or a device, started as the toolbar starts it, the editor's play button, overrides type-checked against the public parameter the executor writes, and the calls once the editor stops or closes); the sound container editors' default rules matching Play Source's, and a container inside a Play Source or Play Sound action edited under its action's rules; the sound container preview: one entry alone through Play Sound, a stop fading over the entry's release, a new preview stopping the last at once, an edit reaching only the preview playing, and an entry with no sound, or a wave that is not exactly a SoundWave, which Play Sound starts nothing for, giving no preview, even while an earlier preview fades out, which it cuts short; the Content Browser preview of a collection: a script rename moving the preview event, a remove clearing it and its undo bringing it back, making it private clearing it, the audition controls' public events in name order with inherited ones marked, their search, and the headphones turning blue only for a public event's auto-audition, several auto-auditions set in one undoable edit and none when nothing changes, a preview settings change one undoable edit and none for the settings already held, a preview playing until stopped and only for a public preview event, the next one taking its place, the subsystem's sound container preview stopping it, and a timeout that is on and above zero stopping it by itself |

No test needs a rendering context. The executor host and Delay Event execution tests spawn a world,
and Delay Event's two execution tests need an audio device too, as the data store that executes its
event lives on one: run with `-nosound`, they skip with a warning, so run
`Audio.Subsonic.Engine.EventDispatchActions` with audio enabled to cover them. The Activate Mix audition
tests (asset and instanced) also need an audio device, and skip with a note without one. So do the Sound action tests,
`Audio.Subsonic.Engine.ActiveSoundActions` and the instance test that plays a sound, which skip with a warning. Play Source's play tests in `Audio.Subsonic.Engine.GeneratorSourceActions` need an audio device and enough
generator sources (`au.NumGeneratorSources`, 10 in AudioQA), and skip with a warning without them. The rest need
neither, so they run in any editor target that enables the plugin. Filter on `Audio.Subsonic` to run
everything.

Assert on behaviour, not log text: expected-log matching is order-dependent across a test group, so
inserting a test can silently stop an existing one's expectations from matching.

## Deviations

- **`FSubsonicEventCollectionDefinition` is move-only and holds a process-unique `CollectionId`
  independent of any UObject.** Reason: a definition can be created, registered, and executed without
  a UObject wrapper, which is what lets tests and native tooling drive the model directly. Copying one
  would duplicate a registered id.
- **Events are a `TMap` rather than an ordered array.** Reason: an event's name is its identity and
  its key. The cost is that renaming is a map re-key, which the editor performs through the key
  property handle and the scripting subsystem performs directly, each inside one transaction.
- **Handles are transient and never serialized.** Reason: an `FActionHandle` carries an index, so any
  insert or reorder invalidates it.
- **Bindings live on the outer action, not on the modifier.** Reason: one place per asset to look for
  binding state, at the cost of paths that must encode the modifier's index.
- **The editor discovers action types, modifier shells, and bindable object classes by reflection**
  rather than a registry. Reason: `SubsonicEditor` cannot see `SubsonicEngine` private types, and a
  registry would force those types public purely for the editor's convenience.
- **Editor view refreshes are deferred through `FTSTicker`.** Reason: rebuilding a details panel
  inside the property-change or ancestor-edit dispatch that triggered it tears down the panel
  mid-walk.
- **Play Source and Play Sound hold a MetaSound beside their container, not in it.** Each context's `Sound` is an
  instanced struct of one of two kinds, a MetaSound or a container. Reason: a MetaSound is procedural, so it needs
  none of the container's entries, lanes or editor, and the container stays exact-wave with no MetaSound dependency.
  A switch of kinds starts the new one empty.

## Known issues and limitations

- **Enum and container action properties are read straight off the UPROPERTY**, so a binding
  authored on one never applies at runtime.
- **A modifier cannot nest its own modifier array.** The owner path prefix is a single name, not a
  path stack, so the indexed scheme does not compose recursively.
- **`Modifier_ExecuteOnFinished` holds a `mutable FDelegateHandle`** on a const `Execute`. That state
  belongs in a data store, where it could support cancellation and deterministic ordering.
- **Editing a parent collection dirties every loaded descendant**, because their materialized
  inherited values must follow. Expected, but surprising when a save dialog lists unopened assets. Every
  script edit does this, even one that changes nothing a descendant copies, such as an event's description.
- **A script edit of an instanced mix is not a collection edit.** `get_instanced_mix` hands back the mix itself, so an
  edit to it skips what every other script edit does: loaded child collections keep their copy of the mix, an open
  Event Collection Editor isn't told, and only a transaction the script opens with `Modify` on the mix (as
  `set_editor_property` calls) makes it undoable. `UAudioModulationStatics` calls such as `UpdateMix` call no
  `Modify`, and `UpdateMix`, `UpdateMixByFilter` and `LoadMixFromProfile` change only the running mix, not the object,
  so they don't author it.
- **There's no one-call script setup of a selector.** Build one with `add_container_sounds`, then
  `set_container_sound_mode`, then playback values through `set_action_property`.
- **Audition needs an open Event Collection Editor.** `start_audition` drives the open editor's own audition; open the
  editor with `unreal.AssetEditorSubsystem` first. It has no volume, pitch, pause, trigger, start time or wait, as the
  editor's audition has none.
- **A script binding edit doesn't stop the audition.** The editor stops its audition before its own binding edits
  (`ConfirmBindingEdit`), which ask first; a script's binding edit goes through no editor, so the audition keeps running.
- **`start_audition` doesn't restart a running audition.** As the Start Audition button, it leaves one running; stop it
  first to fire the auto-audition events again.
- **A script can't read the overrides an audition holds.** It sets and clears them; the editor shows none either.
- **The source parameter tests cover Play Source and Set Parameters.** Play Sound, the Parameters modifier and the
  MetaSound Template keep their action structs in private headers; they reach the same path-based store lookup.
- **A script edit removes stale bindings without asking.** Where the editor prompts to remove, revert or rebind,
  the scripting subsystem removes them and logs a warning for each.
- **`copy_actions` prunes every stale binding of the target.** As the editor's paste does, it removes each binding of the
  target collection that no parameter can drive, not only the copies', and returns them all.
- **An audio handle rename doesn't reach child collections.** As in the editor, a collection inheriting the renamed handle
  keeps the old name on its actions and declares it itself on its next sync; rename it there too.
- **A script reports only the bindings loaded collections lose.** Each parameter edit returns the bindings it removed in
  the collection and in loaded child collections. A child collection that isn't loaded drops its bindings
  when it next loads, without a report, and keeps a binding to a renamed parameter under the old name.
- **A scripted rename moves the bindings that read the parameter.** The Variables tab's rename rebinds what the renamed
  parameter's ID shows it drove, in the edited collection only, and leaves a binding on the old name when a parent's
  parameter of that name can still drive it; the script moves it to the new name, in loaded child collections too.
  Neither updates Blueprint nodes or Delay Event overrides that name the parameter.
- **A scripted rename refuses names that would shadow it.** Where the new name is held by another parameter a moved
  binding could read (an event's own, the collection's or a parent's), the script refuses the rename, even where the
  renamed parameter would come first; the tab renames, and its prompt can't rebind the renamed parameter's bindings to
  the new name there, so it removes them or reverts.
- **Removing a parameter in the Variables tab leaves its access behind.** The tab's removal keeps the access level under
  the removed name, which a parameter added later under that name takes. `remove_parameter` clears it.
- **A script refuses a collection parameter named as an audio object or event of a loaded child.** The tab checks the
  edited collection only, and allows the name of an inherited audio object, which the parameter then hides.
- **A script edit drops stale bindings at once.** An access change in the tab leaves bindings it breaks until the next
  structural edit or reopening; `set_parameter_public` removes them in the same edit, and `override_inherited_event`
  removes the copied bindings the collection's own parameters can't drive.
- **A script can't bind a read-only property.** Binding paths must be editable in the Details panel, as for
  `set_action_property`; no standard action declares a read-only property the Inspector would still offer a binding on.
- **A script binding an entry's value while its sound is bound is refused.** The card offers no binding there; the
  Inspector offers one, and the action's next edit removes it.
- **A parameter edit runs no action's post-edit hook.** Through the editor's notify hook, an edit in the Variables tab
  also runs `OnPostEditChange` on the action the Inspector shows, whether it binds the parameter or not; a script
  parameter edit runs none, and a bound action's next edit applies what its hook would.
- **A binding that removing a parent leaves dangling lasts until something prunes stale bindings.** Validation reports
  it, but the next script action edit, a redo of the removal, or reloading the asset removes it.
- **A failed-to-load action doesn't say what its type was.** `TInstancedStruct` keeps no name for a struct it can't
  find; only the load log's warning names the asset.
- **A script can't list or remove a parent that doesn't load or that the user can't see.** `describe_event_collection`
  skips a reference that doesn't load, and `remove_parent` takes a readable collection; remove such a parent in the
  Event Collection Editor.
- **`get_children` sees only registered collections.** A transient collection, or one saved by another process since
  the registry last scanned, isn't listed.
- **Renaming an event leaves Blueprint nodes and child collections on the old name.** A child's override of
  it becomes a local event of its own.
- **Play Source sounds ignore Control Bus Mixes.** Generator sources bypass `FActiveSound`, so Activate Mix
  reaches Sound actions, MetaSound templates and game sounds only.
- **Deactivate Mix stops a mix asset for every activator.** Modulation does not reference count activations, so
  it also ends a mix that Blueprint, Sequencer or another executor activated, and they can end one Subsonic
  activated. An instanced mix is the exception: each executor runs its own copy, which nothing else can reach.
- **An instanced mix ends when its executor unregisters.** From Blueprint that happens at garbage collection: an
  untimed instanced mix on a destroyed actor lingers until the next GC, and a timed one ends early if GC comes first.
- **Instanced mixes on one bus stack across executors.** Two emitters running the same instanced mix apply it twice;
  on a volume bus two -6 dB ducks give -12 dB.
- **The Activate Mix card has no audition of its own.** An action cannot run outside its event, so audition
  the event; the card's active indicator shows the audition device's state.
- **The Activate Mix card marks a timed mix asset active after its Duration ends.** Modulation clears a mix's active
  state only on deactivation, so the indicator stays on until a Deactivate Mix runs or the audition stops. An
  instanced mix's indicator follows its Duration.
- **Editing an active mix on the card re-applies it.** Modulation pushes every edit to the active mix, which restarts
  a timed mix's Duration and, with Retrigger on, replays the attack, the same as editing the asset's Details.
- **A sound's own values reach it only while its source plays it.** Audition pushes a sound's window, fades and
  release, or a MetaSound's inputs, only while the action's source still plays that sound, so a selector's waves, whose
  own stop and decay are live and would be written over, and a sound that started under another setup, such as before
  a switch of mode, get only the shared values until the event plays again.
- **Only a Public collection parameter moves what plays.** A value an event passes, or a Private parameter, is read once
  as the action executes, and stays so. A write of a Public collection parameter reaches the sounds the action started
  that still play, but not their window, fades or release, which shaped only the start, nor a MetaSound input on a
  released Play Source sound, which keeps no transmitter.
- **A selector's waves are removed on the card or by script.** Bindings name entries by index, and only the card's
  Remove Wave and `remove_container_sound` move them with their entries, so the Details array adds waves at the end and keeps their order. A binding left naming an
  entry past the end, as after a switch to Single mode, goes with the next edit. Pasting a whole Waves array in another
  order leaves the bindings at their indices.
- **A collection's private parameter gives way to an inherited public one of its name.** A collection's private override
  of an inherited public parameter drives no binding the public one can drive: the public one plays, in the editor as in
  a cooked build, and the binding's knob names its level, since a cooked child gets its parent's events with the
  parent's bindings and seeded values. Validation warns of each such private parameter. Make the override public to have
  it play. An event's own private parameter shadows the collection's of its name.
- **Play Source can't play a MetaSound Patch yet.** Its MetaSound kind takes a patch that declares UE.Source and an
  output format, since Generator Sources take such patches, and its picker offers one, but MetasoundEngine builds a
  generator from a MetaSound Source only (`USubsonicGeneratorSourceDataStore::FindPlayableSound`). Validation warns of
  one, and a play of one plays nothing, with a warning. The parameter store offers no inputs of a patch either.
- **Play Source's MetaSound loads with the collection.** Its member is a hard reference, since CoreUObject has no soft
  interface pointer. Play Sound's is a soft reference, which each executor loads as it registers, as it loads a Load
  with Parent container's waves, and a MetaSound a binding supplies loads as it plays.
- **An old MetaSound reads as no source until its versioning finishes.** A MetaSound saved before UE.Source and the
  output format interfaces existed gets them from its versioning, which waits for the MetaSounds it softly references to
  load. Until then Play Source's MetaSound kind refuses it (`FGeneratorSourcePlayContext::CanTakeMetaSound`): the card
  and `set_meta_sound` don't set it, and validation reports it as an error, though a MetaSound Source the action holds
  already still plays. Resave such a MetaSound.
- **The bind button of Play Source's MetaSound names an interface type.** Its hint asks for a "MetaSound Document
  Interface" parameter, which the Variables tab has no type for; an Object parameter of class MetaSound Source drives
  it, as the tab offers no MetaSound Patch class, and a patch plays nothing yet.
- **A MetaSound can't take a sound container yet.** A MetaSound plays in place of a container, never with one; passing a
  container to a MetaSound input, to generate what plays from it, is a follow-up.
- **A live pitch fall can carry a wave past its window's end.** The resampler ramps to a new ratio over 64 frames, so in
  the block a Set Parameters pitch write lands in, a cut plays up to about 97 frames (2 ms at 48 kHz) past StopTime for
  a fall of two octaves, and up to 32 frames short of it for a rise.
- **Play Sound ends a window by a timer, and has no release.** A sound cannot end a wave at a point in it, so a timer
  fades it out over DecayTime to end at StopTime, timed along the wave at the sound's pitch times its wave's own pitch
  multiplier, held while the sound is paused and retimed as a live edit or a Subsonic pitch change reaches it. Pitch
  from elsewhere, such as a sound class, modulation or the game's time dilation, moves where it ends, and the timer
  starts with the play, so a wave whose first audio waits on streaming ends that much early. A sound has no release of
  its own, so the card leaves out Release.
- **A loop plays the whole wave.** Play Sound's (`FActiveSound::LoopOverride`) and Play Source's (the generator's loop
  window, set to the whole wave) loop a wave from its top: an entry's StartTime and fade in apply to the first pass
  only, and its StopTime and DecayTime do not apply. The card grays out Stop and Decay, and the lane draws the wave
  before the start desaturated, as the later passes play it, with a ghost at the level behind the fade in.
- **Sound and Source actions authored before the trigger and playback modes lose part of their setup.** Play Sound's
  Sound, its parameters and their bindings do not carry over, nor do Access, Reset Parameters, the Fade In and Fade Out
  actions, whose fades Play Sound's Attack and Stop Sound's release now take, or the Set Attenuation, Set Concurrency
  and Set Modulation Routing actions, whose values Play Sound's modifiers now hold: pick the sound again on the card,
  and add the routing to Play Sound's modifiers. Play Source's trigger mode and its Max Count do not carry over either,
  so it plays One Shot under Limit with a Max Count of 4: set them again. A Playback Mode set on the action itself, before
  it moved into the sound container, does not carry over either, so the container plays One Shot: set it again.
- **A Content Browser tile keeps or lacks its play button until the tile is made again.** The Content Browser
  asks a collection for its play button once, as it makes the tile, so a preview event set or cleared shows on
  the thumbnail after its folder is opened again. A button left over plays nothing, and its tooltip says why.
- **Pitch shift is sticky.** Once `PitchShift` engages, the resampling path stays on for the
  generator's life even when set back to zero.

## Feature index

Detail lives in the header that owns the feature. Paths relative to `Source/`.

| Feature | Header |
|---|---|
| Collections, events, actions, dispatch, an event as a cook saves it, the bindings its own Private parameters drive moved under the constant key (`FSubsonicEvent::MakeCookedCopy`), the action base contract, `ResolveParameter` overlaying nested bindings outermost first and leaving a nested binding that reads nothing the value seeding set, an action observing a bound value that changes after it executed (`ObservesBoundValue`, `OnBoundValuesChanged`), inheritance | `SubsonicCore/Public/SubsonicEventCollection.h` |
| The Content Browser's preview of a collection, saved with it as editor-only data: the preview event, a public event of the effective set, and an optional timeout; the asset tag that names the event only while the preview can play it, so the Content Browser shows its play button without loading the collection; the preview event cleared once its event is removed, made private, or taken away by an ancestor or a dropped parent, kept when removing an override leaves a public inherited event, and following its event's rename | `SubsonicCore/Public/SubsonicEventCollection.h`, `SubsonicCollectionTags.h` |
| Executor lifecycle, `FExecutorContext` and the binding read that passes over the collection's Private parameters in the editor, stops at an event's own Private parameter that can drive the value, and ends at the first parameter of a name in the collection's levels, as a cooked build reads, the bindings an action observes on Public collection parameters, which a collection's executors share, gathered once in a cooked build and again after an edit in the editor (`MarkCollectionsEdited`), and the changes of their values a write, a clear or an edit in the editor tells it of, each with the key the action gave its path, `FExecutorScopeKey`, handles | `SubsonicCore/Public/SubsonicExecutor.h`, `SubsonicHandles.h` |
| Parameter stores, access levels (a Private parameter a constant, which a Public collection parameter of its name replaces unless the event holds it), sanitization, cook-time serialization, which keeps the Public parameters and the audio handles (`IsKeptByCook`), and the Public levels of a store loaded without editor-only data | `SubsonicCore/Public/SubsonicParameterStore.h` |
| Binding paths, the resolver, the type gate and the runtime read that applies it at any depth (an object parameter driving a soft object field among them), the parameter a binding reads, the event's own first, Public or Private, then the collection's levels as a cooked build reads them, the first entry of a name a cook keeps (`FindBindingSource`, `FindEventBindingSource`), the key a cook moves a constant binding under (`GetConstantBindingName`) and seeding bound values outermost first, staleness, and the rename candidate that takes a renamed parameter's bindings, nested paths included | `SubsonicCore/Public/SubsonicBindingUtils.h` |
| The event registry interface and its device-matched fan-out | `SubsonicCore/Public/ISubsonicEventRegistry.h` |
| Data store entries keyed by executor and name | `SubsonicCore/Public/SubsonicDataStoreMap.h` |
| Validation findings, producers, consumers, the warning on a collection's private parameter an inherited public one of its name replaces | `SubsonicCore/Public/SubsonicValidation.h` |
| Audio handles (audio objects in the editor): the handle struct base, handles as Private entries that the cook keeps with their tags and no script writes, handle slots, the sync that declares and removes handles, the runtime query | `SubsonicCore/Public/SubsonicDataStoreHandle.h`, `SubsonicEventCollection.h` |
| The namespace events and collection parameters share: what holds a name, its validation | `SubsonicCore/Public/SubsonicCollectionUtilities.h` |
| The standard handle structs: Source, Sound, Control Bus Mix, with the plural names of their Variables tab categories | `SubsonicEngine/Public/StandardDataStores/SubsonicStandardDataStoreHandles.h` |
| Writing a data store | `SubsonicEngine/Public/StandardDataStores/SubsonicDataStoreBase.h` |
| Per-sound parameter surface, MetaSound interface opt-in, and the sweep of the parameters a sound no longer offers, which Play Source and Play Sound skip while their sound is set but not found | `SubsonicEngine/Public/SubsonicGeneratorSourceParameterStore.h` |
| Subsonic's layer of the sound container, whose data model, modes, rules and math the SoundContainer plugin holds (see the row below): what Play Source and Play Sound play, each from one of two kinds at `Context.Sound`: a container of exact Sound Waves, one in Single mode or several in a selector, or a MetaSound in the container's place, any MetaSound that declares UE.Source and an output format for Play Source, a MetaSound Patch included though it plays nothing yet, and only a MetaSound Source for Play Sound, a switch of kinds starting the new one empty, and the binding paths of an entry and its wave (`MakeEntryPropertyPath`, `MakeWavePropertyPath`); validation of an action's container copied into Subsonic's findings (`ValidateSounds`); each play of Play Source or Play Sound randomizing the values whose random offset is above zero; the store of built-in parameters a play applies (`MakeBuiltInParameterStore`); the play keeping what it resolved for the level, pitch and filters and the amounts it picked (`FSoundContainerPlay`), by which a value that a binding or an audition's live edit changes during the play moves again, held within the offset it has now, with no new pick; for an action that updates what it plays, the levels a binding path sets and the key that carries them (`FindBoundLevels`, `FLiveValueKey`), each play brought in line with only the bindings that changed, a binding on a holder supplying only the levels no nearer binding sets, and every level's random offset, which takes no binding, and its entry's only while the entry still holds the playing wave, so a value an event passed stays (`FPlayLevelUpdater`), and the parameters of a store that changed bindings set (`KeepChangedParameters`); Load on Execution and Load with Parent through executors, and gathering the Load with Parent waves of a collection's enabled actions, with each soft MetaSound they hold in a container's place (`GatherWavesToLoadWithParent`); the actions registered as consumers of the container they hold, with its path, the path of the MetaSound they play in its place, their rules, which values they apply among them, the switches between the two kinds, and the hook that sends an action's values to what it plays for an audition; a binding on the whole container, which supplies everything in it, the shared values included, leaving nothing inside it to bind (`IsContainerBound`, `CanBindInContainer`, `FindBindingsInContainer`); a loop leaving every entry's stop and decay out of binding (`IsBindingLeftOutByLoop`, `RemoveBindingsLeftOutByLoop`), and removes the bindings on its entries (`FindEntryBindings`, `RemoveBindingsUnderBoundContainer`), and a binding on an entry's wave alone, which holds the entry's values at their defaults, with no bindings (`FindEntryValueBindings`, `ResetValuesOfBoundWaves`); a parameter holding a whole container, since the container and its playback data are BlueprintTypes | `SubsonicEngine/Public/SubsonicSoundContainer.h` |
| The sound container itself, in the SoundContainer plugin, which Subsonic depends on: entries of exact Sound Waves with shared and per-entry playback values, the Single, Random and Shuffle modes, consumer rules, and the stacking, randomizing and window math (see `Engine/Plugins/Experimental/SoundContainer/README.md`) | `SoundContainer/Public/SoundContainer.h`, in the SoundContainer plugin |
| The sound container waves each executor loads, and Play Sound's soft MetaSound, while Play Source's loads with the collection: every Load with Parent wave its enabled actions hold, and each soft MetaSound they hold in a container's place, requested as an executor of the collection registers, a Load on Execution pick loaded as it plays, each pick that plays kept until the executor unregisters, and where each action's Shuffle stands for each executor | `SubsonicEngine/Private/StandardDataStores/SubsonicSoundContainerDataStore.h` |
| The GeneratorSource actions: Play Source (its sound one of two kinds at `Context.Sound`: a MetaSound (`FGeneratorSourcePlaySound_MetaSound`), a MetaSound Source with its own parameters, or a MetaSound Patch that declares UE.Source and an output format, accepted but played as nothing, with a warning, until a generator can be built from one (`USubsonicGeneratorSourceDataStore::FindPlayableSound`); or an `FSoundContainer` (`FGeneratorSourcePlaySound_SoundContainer`) of exact Sound Waves with the built-in DSP parameters, in Single mode its one wave and in Selector mode one of several, picked at random or shuffled, for each play, each with its own window, fades and release, and a level, pitch and filters that stack on the shared ones; a pick whose bound wave fails to load or is not exactly a SoundWave gives way to another entry; the container's Playback Mode loops the whole wave, its window start and fade in on the first pass only, or plays it once, and the action's Trigger Mode decides what a play does once the name has Max Count sounds playing, at least one, with earlier sounds left to play out below it: Steal stops the oldest, so a Max Count of 1 plays one sound at a time, and Limit stops the oldest down to Max Count, as after plays at a higher one, and ignores the play, which a container's pick meets before it loads, while a container with no wave to pick plays nothing and stops nothing, and the next play always stops a loop; a binding can supply an entry's wave, which holds the entry's values at their defaults, or the whole container, under which nothing takes a binding of its own, and while one supplies the sound the Inspector shows Trigger Mode and Max Count whatever its default plays; a MetaSound with the OneShot interface follows the Trigger Mode, and one without plays until the next play stops it; a Public collection parameter bound to the level, pitch or filters, shared or a selector wave's own, reaches every sound the action started that still plays, moved by its play's random amounts and sent to its generator as they are, and one bound to a MetaSound's input reaches the addressable sound), Set Parameters, Stop Source (with an optional release of its own) | `SubsonicEngine/Public/StandardActions/SubsonicAction_GeneratorSource.h` |
| The Control Bus Mix actions: Activate Mix and Deactivate Mix, fire-and-forget on the executor's device, with the mix asset's Duration as the lifetime; or an instanced mix authored on Activate Mix and addressed by name, of which each executor runs its own copy until its Duration, a Deactivate Mix of that name, or the executor unregistering | `SubsonicEngine/Public/StandardActions/SubsonicAction_ControlBusMix.h` |
| Each executor's copies of instanced mixes | `SubsonicEngine/Private/StandardDataStores/SubsonicControlBusMixDataStore.h` |
| The Mix action views: Activate Mix (mix picker, lifetime and active indicator in the row; a body with the mixer view of the mix's stages on Audio Widget Toolkit faders, or a slot to pick a mix) and Deactivate Mix (header only); an asset picker in Asset mode and a separate Asset or Instance source drop-down, a copy from an asset and creating a new asset from the mix; stage edits write the mix, one transaction per gesture; the asset-edit warning and read-only reasons. An instanced mix's name is a `ControlBusMix` handle type, picked in the row header's handle selector | `SubsonicEditor/Private/SubsonicControlBusMixActionEventViewCustomization.h`, `SSubsonicControlBusMixerView.h`, `SSubsonicMixFader.h` |
| The dashed slot that takes a picked or dropped asset, shared by the Play Source and Activate Mix cards | `SubsonicEditor/Private/SSubsonicAssetSlot.h` |
| The source drop-down, an input-styled button over a paged menu, shared by the Play Source and Mix rows | `SubsonicEditor/Private/SSubsonicSourceDropdown.h` |
| Generators, DSP chain, block reconciliation, thread ownership, the last value of each built-in name that arrives before a MetaSound graph is ready applied once it is, a built-in name a MetaSound input takes while the sound plays going to its graph instead, ready or not, a live update's level, pitch and filters sent as they are through the relay (`ApplyLevels`), a selector wave's own level, pitch and filters kept stacked under live writes, where the window's cut lands under a live pitch write | `SubsonicEngine/Private/StandardDataStores/SubsonicGenerator.h` |
| The Sound actions, played straight on the audio device under an audio component id of their own with no UAudioComponent behind them. Play Sound plays one of two kinds at `Context.Sound` (`FActiveSoundPlaySound_SoundContainer`, `FActiveSoundPlaySound_MetaSound`): an `FSoundContainer` under its own rules (the waves Play Source plays: an exact Sound Wave, alone or picked by a selector, with level, pitch and filters, its entry's own stacked on the shared ones in a selector, a window start and fade in, a window end a timer times, and no release), or a soft MetaSound Source with its own parameters in the container's place, starting a new sound under its Sound handle each play, with its Attenuation, Concurrency and Modulation Routing modifiers, of which the attenuation and modulation routing also reach a playing sound live; a Public collection parameter bound to the container's level, pitch or filters, a MetaSound's input or the attenuation reaches every sound the action started under the handle that still plays, addressable or released, moved by its play's random amounts, while the entry its play picked still holds its wave; its container's playback mode and its trigger mode work as Play Source's: Loop loops the wave whether or not it loops by itself, One Shot plays it once whether or not it loops by itself, once the name has Max Count sounds playing, Steal stops the oldest and Limit stops the oldest down to Max Count and ignores the play, while a container with no wave to pick plays nothing and stops nothing, and the next play always stops a loop; a MetaSound with the OneShot interface follows the Trigger Mode, and one without plays until the next play stops it. Stop Sound (with an optional release), Modify Sound and the one-modifier actions (Set Sound, Set Parameters) act on the last sound Play Sound started under the handle, never starting one, and Modify Sound's header names its first modifier with the value it sets, such as "Set Paused (true)"; Modify Sound's Fade In, Fade Out and Execute On Finished modifiers are hidden for now |  `SubsonicEngine/Private/StandardActions/ActiveSound/SubsonicAction_ActiveSound.h` |
| Each executor's sounds by Sound handle name, released when the executor unregisters; completions recorded where the device reports them and settled at the data store's tick, before OnFinished; the sounds under one name, for an action to update | `SubsonicEngine/Public/StandardDataStores/SubsonicActiveSoundDataStore.h` |
| One sound: the values actions authored, sent to the playing sound by id; restarts, fades, pause, parameters and triggers as UAudioComponent has them; looping a wave that ends by itself, or playing a looping one once (`SetLoopOverride`); the window end a timer ends it at, timed along its wave at its playback rate, held while paused, and ending it by then whatever other fade runs; the live playback count that tells a restart's completions apart; a start that an action run from its owner's actor sound parameters overtakes giving way, and a released sound never starting again | `SubsonicEngine/Public/StandardDataStores/SubsonicActiveSoundInstance.h` |
| The modifier pattern and one-modifier action shells | `SubsonicEngine/Private/StandardActions/ActiveSound/SubsonicActiveSoundModifierBase.h` |
| The MetaSound Template actions: Play MetaSound Template (a transient MetaSound built from any MetaSound document template, with values for its graph inputs), Stop MetaSound Template | `SubsonicEngine/Private/StandardActions/MetaSoundTemplate/SubsonicAction_MetaSoundTemplate.h` |
| Transient MetaSounds built per action and executor at executor registration, live edits to playing voices | `SubsonicEngine/Private/StandardDataStores/SubsonicMetaSoundTemplateDataStore.h` |
| The event dispatch actions, both listed under Event in the action type menu: Delay Event (an event of the executor's collection, after a delay or at once, keyed by its delay name, with parameter overrides forwarded as the event's Event Instance store; only an override naming a Public parameter of the event, of its type, reaches it, the rest dropped with a warning and flagged by validation), Cancel Delay Event | `SubsonicEngine/Private/StandardActions/SubsonicAction_EventDispatch.h` |
| Pending delayed events per executor and delay name, the parameters each forwards, their UObjects kept from GC until the delay ends, the cycle guard on immediate executions | `SubsonicEngine/Private/StandardDataStores/SubsonicEventDispatchDataStore.h` |
| The asset editor: tree, inspector, audition, clipboard, transactions, undo; a middle click on a local action's header deletes it, as its trash button does; an edit of a collection parameter's value reaching the sounds an audition started that a binding on it drives | `SubsonicEditor/Private/SubsonicEventCollectionEditor.h` |
| The Content Browser tab, in the left sidebar beside Variables and References, in List view until the user picks another, which on its first open shows only the asset types actions take, in a horizontal filter bar, and afterwards the filters the user left it with, shared by every Event Collection Editor | `SubsonicEditor/Private/SubsonicContentBrowserTab.h` |
| The action type menu (Add Action and an action row's type picker): groups by `Category`, search, keyboard picking | `SubsonicEditor/Private/SSubsonicSelectActionMenu.h` |
| The Content Browser's play button on a collection with a preview event, and its Space preview: the preview event played as a sound wave's preview plays, on the editor's audio device in a preview world of its own, so real-time audio does not mute it, until stopped or until the collection's timeout ends it; one at a time with the sound container preview and the editor's own preview of a sound, and stopped when its collection is deleted or reloaded | `SubsonicEditor/Private/SubsonicAssetDefinitions.h`, `SubsonicEventCollectionBrowserPreview.h`, `SubsonicEditorSubsystem.h` |
| The audition controls on the collection editor's toolbar: after the transport, the headphones drop-down of Auto-Audition Events, laid out as the level editor's Cinematics, blue while any public event auto-auditions, a searchable list of the public events with a check box each, which sets every selected row when one of them is checked, and a check box over the rows that sets every row the search shows; after a separator, the Content Browser preview's event drop-down, laid out as the level editor's mode drop-down with a speaker icon and the event picked as its label (Preview Event while none is), a searchable picker over None and the public events, and the Timeout check box and its seconds; each change one undoable edit, and one that changes the preview event the asset tag names updates the asset registry's tags | `SubsonicEditor/Private/SSubsonicAuditionControls.h` |
| Audio handles in the editor: handle struct members as slots, the handles an action offers (its collection's and its parents', per type), recency order, the handle selector on action rows and in the Inspector, refusing a name something else holds, renaming a handle where it is declared, tags and the tags in use, descriptions and the tooltips that show them, asking for a new action's handle on its card, and the default name a selector suggests while there is no name to choose | `SubsonicEditor/Private/SubsonicAudioHandleTypes.h`, `SSubsonicAudioHandleSelector.h`, `SubsonicEventCollectionEditor.h` |
| The Variables tab: a Parameters category, whose header holds the add and remove-all buttons (remove-all leaves the audio objects; both off while several collections are edited at once), listing the collection's own parameters and then those it inherits, then a category per handle type listing the audio objects its events use in name order, each row with inline rename (Rename in the drop-down beside the name or in the row's right-click menu, for a name the collection declares), uses, findings, and the name's description and tags in its tooltip; the tab's search matches names, tags and handle types; a click selects an audio object for the Details panel, which heads it with its name and handle type and edits its description and tags; the parameter types the tab offers, only those a binding takes: Boolean, Integer, Float and String and the object classes MetaSound registers or an action declares a binding member of, in its instanced modifiers too (Play Sound's Attenuation), as single values or arrays, the object classes also as sets, and the Sound Container as a single value (`USubsonicParameterBagSchema`); an undo or redo of a rename keeping each parameter's access level | `SubsonicEditor/Private/SubsonicEventCollectionViews.h`, `SSubsonicAudioObjectRow.h`, `SSubsonicAudioObjectTags.h`, `SubsonicParameterStoreCustomization.h`, `SubsonicParameterBagSchema.h` |
| Action row headers: the sentence `GetHeaderFormat` lays out, and the asset picker its object members show in | `SubsonicEditor/Private/SubsonicActionHeader.h`, `SSubsonicActionAssetPicker.h` |
| Inline action cards: the customization interface, scoped edits, mutation policy, registry | `SubsonicEditor/Private/SubsonicActionEventViewCustomization.h` |
| The audition preview world and its dedicated audio device | `SubsonicEditor/Private/SubsonicPreviewScene.h` |
| The editor collection registry (each collection's events, parameters, parents and name tags, read from the asset tag without loading it), action-type scan (the object classes actions declare as bindable and those of all their members, both through instanced UStructs such as Play Sound's modifiers), per-user event favorites, the notice an open editor gets of an edit made outside it, each open editor's selection, carried through such an edit, and the sound container preview the lanes and Python play: one wave of a container played as Play Sound plays it, from a collection of the preview's own on the editor's audio device, in a preview world of its own, so the engine plays it as a preview sound, as the Content Browser's, whether real-time audio is on or off; one at a time, stopping the editor's own preview as it starts, edits reaching it as it plays, and a stop fading it over the wave's release | `SubsonicEditor/Private/SubsonicEditorSubsystem.h`, `SubsonicSoundContainerPreview.h` |
| Python authoring of collections, events, actions, parameters, bindings, audio handles (their tags, descriptions and renames), Play Source and Play Sound sounds and selector modes, source parameters, instanced mixes, and the audition of an open Event Collection Editor, and the editor rules it follows | `SubsonicEditor/Private/SubsonicEventCollectionEditorSubsystem.h` |
| The collection edits the asset editor and the scripting subsystem share: a new action, adopting copied actions, moving an action, overriding an inherited event, event access, the preview event following a rename; and where a selection lands after an edit | `SubsonicEditor/Private/SubsonicEventCollectionEdits.h` |
| Blueprint K2 nodes: layouts, pin lifecycle, expansion | `SubsonicEditor/Private/K2Node_SubsonicParameterNodeBase.h` |
| The sound container card, Play Source's and Play Sound's (any action registered as a container consumer): exact-wave resolution, when the card shows, drop and pick rules (a wave picked in place of a wave, or of none, scaling the entry's window, fades and release to its length, from the 10 s the knobs span with no wave, except a value a binding drives; a wave dropped on a selector's row replacing that row's wave, and one dropped anywhere else on the card added), the row's Source drop-down of MetaSound, Single and Selector, whose MetaSound page lists only the MetaSounds the action plays (`FSoundContainerConsumer::IsMetaSoundAsset`) and whose Single page only exact SoundWaves, a pick from another kind switching the action to it in one undoable edit, and which gives way to "driven by '<Parameter>'" while a binding supplies all it would set (the whole container's, Single mode's wave's, or the MetaSound's; `FindSourceParameter`), with no card body in the MetaSound kind, whose MetaSound the bind button ending the action row's sentence binds, the selector's wave rows, each opening to its lane beside a bank of its own values and removed by its X button or a middle click, the shared and per-wave knobs and their limits (the window and both fades within the wave, unless a binding drives the value); Randomize in any knob's right-click menu, a shared value's or a wave's (turning it off sets the offset back to zero, as a play reads only the offset), a new wave scaling a time offset with its value, which draws the span a play picks the value within as a band as thick as the knob's arc, just outside it, and shows the random offset under its readout, on a line the knob keeps while the value does not randomize, both in the default text color, the offset typed into as the readout is and taking no binding; an Alt drag of the knob, which sets only the offset, the band's end following the mouse; and a Ctrl+click or Reset to Default, which stops randomizing as it resets the value, the offset back at none (the knob draws the band through `SAudioToolkitRangeKnobWidget`, a child of `SAudioToolkitKnobWidget`); and the binding button over each knob's top right, a broken chain, or a linked chain on the binding blue while the value is bound, shown while the knob's column is hovered, the readouts centered under the knob (a bound knob shows its parameter's default in the binding blue a lane draws a bound wave in, its tooltip naming the parameter and whether the Event or the Collection defines it, and takes no edit of its value, nor typing into its readout, but still randomizes, its offset set on its own; a value or offset typed past the knob's bounds clamping to them; with no parameter that could drive the value, every binding button on the card is disabled, its tooltip naming the parameter type to add); no knob, bar or box for a value the action never applies, and for one its Playback Mode leaves out (a loop's Stop and Decay) a grayed-out knob that takes no edit, and no bar or box to drag, a loop's Stop and Decay showing no bind button either; a browse-to-wave button beside it, and the Loop toggle in the top right corner of Single mode's lane, or of a selector's shared knobs, as every wave shares it, filled blue while the action loops and struck through while it plays once, which sets its container's Playback Mode in place of the Inspector's row while the card has a lane, unless the action's type is set to View in Details Panel; a chain bind button before the lane's Play button and the two, which binds the entry's wave, and one ending the action row's sentence, which binds the whole container after asking, when it would, to remove the bindings inside it, each shown, as a knob's, while its lane or row is hovered and always while it holds a binding of its own; a lane drawing a wave a binding supplies, and its envelope, in a desaturated binding blue, as inherited values, its header ending with "(Bound to '<Parameter>')", and an entry the binding's default leaves empty opening to an empty lane, "None (Bound to '<Parameter>')", with the same buttons; a binding on a wave alone holding its entry's values at their defaults, so its lane draws no envelope, bars or boxes and its knobs take no edit or binding; while the whole container is bound, the parameter's default on the card with every control disabled, the shared knobs' bindings included; a drag of sounds onto a lane or card a binding supplies refused, the drag saying why, a card whose MetaSound is bound included; and the card rebuilding itself in place, without the event tree, once a binding gives its entries other waves, as a parameter's new default does | `SubsonicEditor/Private/SubsonicPlayActionEventViewCustomization.h`, `SSubsonicPlayActionCard.h`, `SSubsonicPlayActionSourceButton.h` |
| The source the card's knob banks and lanes edit an action's container through, which offers the action's bindings on its knobs, lane boxes and lanes; and what SubsonicEditor registers with the sound container editors at startup: the rules of the container each consumer action holds, so a container inside an action plays under its action's rules there too, and the preview the lanes play a wave through, the subsystem's sound container preview | `SubsonicEditor/Private/SSubsonicPlayActionCard.h`, `SubsonicSoundContainerPreview.h` |
| The sound container editors the card and a container's details share: knob banks, lanes, the details layout and the model behind them, in the SoundContainer plugin's SoundContainerEditor module (see `Engine/Plugins/Experimental/SoundContainer/README.md`) | `SoundContainerEditor/Public/SSoundContainerWidgets.h`, `SoundContainerCardModel.h`, in the SoundContainer plugin |
| The Details of a sound and its parameter store: a GeneratorSource context's Sound picker; Play Source's and Play Sound's play context laid out in the Inspector as the action's own rows, with no row of its own unless a binding drives the whole context: its Load Behavior, its Waves groups, and, out of their instanced UStructs, its Sound picker, mode and playback values, which the Inspector leaves to the card's sound drop-down and knobs unless the action's type is set to View in Details Panel, or a binding drives the Sound; a play's handle row reads "Name" | `SubsonicEditor/Private/SubsonicGeneratorSourceContextCustomization.h`, `SubsonicEventCollectionViews.h` |
| The binding menu shared by the Inspector's binding buttons and the cards': the face every binding button opening it shows, a broken chain, or a linked chain on the binding blue while the value is bound (`MakeButtonFace`), which an Inspector row follows with the bound parameter's level and name, and which shows on an Inspector row while a parameter could drive its value or it is bound, as parameters are added and removed; the parameters an event sees, in two sections, Event Parameters and then Collection Parameters (a name the event's own parameter holds and can drive the value with under Event alone), and their precedence, the compatibility filter, which offers a property marked ExactClass, such as an entry's wave, only a parameter of exactly its class (`CanOfferParameter`), Remove Binding, seeding a bound value, and the level, Event or Collection, a binding reads its parameter from | `SubsonicEditor/Private/SubsonicBindingMenu.h`, `SubsonicPropertyBindingExtension.h` |
