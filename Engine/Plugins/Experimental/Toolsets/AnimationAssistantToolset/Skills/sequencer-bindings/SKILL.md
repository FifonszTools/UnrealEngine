---
name: sequencer-bindings
description: "Sequencer binding types - possessable, spawnable, custom, replaceable: converting, tagging, finding, runtime rebinding of preview actors to gameplay, and Dynamic Binding."
---

## Sequencer Bindings

A binding connects a sequence track to a runtime UObject. Tool names below are
Provider.Method; arguments are camelCase in JSON.

### Binding types

- POSSESSABLE: references an actor already in the level. Common for in-level
  cinematics and gameplay-triggered sequences.
- SPAWNABLE: actor template owned by the sequence, spawned on play and
  destroyed on stop. For self-contained cinematics and templates.
- CUSTOM: pluggable type. Replaceable variants are the registered ones;
  projects can register more in C++.
- REPLACEABLE: a custom binding with a preview actor for authoring plus a
  runtime resolution strategy that swaps the preview for the real target.

### Availability in restricted editors (e.g. UEFN)

Possessables always work. Spawnable, replaceable and other custom binding types
are subject to the editor's class rules: in UEFN they are refused ("... is not
allowed in this editor") unless the project's experience enables them. Treat a
refusal as final for the project and fall back to possessables; do not retry
the same operation through another provider. UEFN has no Director Blueprints,
so the DirectorBlueprintBinding variant and Dynamic Binding below do not apply
there, and ChangeActorTemplateClass is not offered.

### Preview actor placement - do not float

The preview actor for a Replaceable binding (and spawnables that need a
real-world frame of reference) must touch the ground. If you spawn one with
LevelToolset.AddToSceneFromAsset at an arbitrary Z, the actor floats for the
whole cinematic and any camera framed on it shows the feet hanging mid-air.
Pass bSnapToGround=true (it defaults to false - set it explicitly every time)
or trace down to find ground height before spawning. Verify after placement:
capture the viewport with the actor in frame and confirm feet contact.

### Creating bindings

Possessable: LevelSequenceEditorSubsystem.AddActors(actors) (default transform
track is auto-added); AddActorsByName(actorNames).
Spawnable: AddSpawnableFromClass(sequence, class) and
AddSpawnableFromInstance(sequence, object). The sequence must be the focused
(open) sequence. Camera creation returns a binding: CreateCameraBinding
(see the Camera skill).
Bake a spawnable's edited state back into its template with
LevelSequenceEditorSubsystem.SaveDefaultSpawnableState(binding).

### Spawnable asset assignment (mesh, sound, sub-component content)

A spawnable's real content lives on SUB-COMPONENTS, not the actor:
  1. LevelSequenceEditorSubsystem.GetBoundObjectsForBinding(binding) -> the
     actor (resolve a binding in the focused sequence context).
  2. ActorToolset.GetComponents(actor, componentClass) -> the component.
  3. ObjectToolset.SetProperties(component, {"<propertyName>": ...}).
  4. LevelSequenceEditorSubsystem.SaveDefaultSpawnableState(binding) - bakes
     the change into the template.

Use ObjectToolset.ListProperties(component) to discover exact property names;
they are canonical camelCase (`skeletalMeshAsset`, `sound`), not Python
snake_case.

### Skeleton compatibility check

Before driving a skeletal binding with an AnimSequence, confirm the animation's
target Skeleton matches the bound mesh's Skeleton. Cross-skeleton animation
silently produces empty motion at runtime. Compare
AssetToolset.GetAssetTags(animPath)["Skeleton"] against the bound mesh's
Skeleton path. Do this once per animation before adding it to a mixer layer,
an animation section, or an AnimSequence export target.

### Finding and editing bindings

MovieSceneSequenceExtensions.FindBindingByName, GetBindings; GetBindingID
(FMovieSceneObjectBindingID for Dynamic Binding and camera cuts);
GetPortableBindingID for nested-sequence contexts.
MovieSceneBindingExtensions.GetDisplayName / SetDisplayName, GetTracks,
FindTracksByType, GetChildPossessables (component-level sub-bindings under an
actor binding), Remove.
LevelSequenceEditorSubsystem.GetBoundObjectsForBinding (runtime objects),
AddActorsToBinding, ReplaceBindingWithActors, RemoveActorsFromBinding,
RemoveAllBindings, RemoveInvalidBindings, RebindComponent.
Removing a track or binding restores the object's pre-animated state. To keep
the object at its current animated values instead, as the outliner's Delete and
Keep State does, call LevelSequenceEditorSubsystem.DiscardPreAnimatedState(bindings)
first, then MovieSceneBindingExtensions.RemoveTrack or Remove. The discard covers
every track type on the bound object and its components.

A binding GUID alone does not identify the right instance of a nested sequence.
Use a binding proxy or a portable binding ID with the appropriate root and
destination sequence contexts.

### Converting types

LevelSequenceEditorSubsystem.ConvertToSpawnable, ConvertToPossessable,
ConvertToCustomBinding(binding, bindingType). Inspect with GetCustomBindingType,
GetCustomBindingObjects, GetCustomBindingsOfType; edit permitted properties on
the returned custom binding object. ChangeActorTemplateClass(binding, actorClass)
switches a spawnable or replaceable template class. When converting, verify
both the resulting type and the resolved objects; a successful conversion does
not supply runtime resolver logic.

### Binding tags

Sequencer-only string labels, distinct from gameplay tags (MovieSceneBindingTagExtensions):
TagBinding(binding, tagName), UntagBinding(binding, tagName),
RemoveBindingTag(sequence, tagName) removes the tag from the whole sequence,
GetBindingTags(binding), GetAllBindingTags(sequence). Look up with
MovieSceneSequenceExtensions.FindBindingByTag / FindBindingsByTag. Tags register
on first TagBinding; removing an absent tag is a no-op.

### Replaceable bindings - variants

Two registered variants share the same preview template and differ in runtime
resolution:

- MovieSceneReplaceableDirectorBlueprintBinding (default for player-targeted
  shots): a Director Blueprint function returns the runtime actor (for example
  GetPlayerPawn). Self-contained - gameplay does not need to know about the
  sequence. Author the resolver with the Director skill. Requires an editor
  that permits Director Blueprints.
- MovieSceneReplaceableActorBinding: gameplay calls
  LevelSequenceActor.SetBinding(guid, [actor]) at runtime. Use when the target
  is decided elsewhere (enemy spawner, quest Blueprint). The change affects
  that live LevelSequenceActor instance only, not the sequence asset.

DirectorBlueprintBinding workflow:
  1. Add a possessable whose preview template is an actor
     (LevelSequenceEditorSubsystem.AddActors).
  2. LevelSequenceEditorSubsystem.ConvertToCustomBinding(binding,
     "/Script/MovieSceneTracks.MovieSceneReplaceableDirectorBlueprintBinding").
  3. Author the animation against the preview.
  4. Load the Director skill: SequencerDirectorToolset.CreateDynamicBindingResolver
     makes and binds the resolver function; author its body via
     BlueprintToolset and compile.

ActorBinding workflow: steps 1 and 2 with
"/Script/MovieSceneTracks.MovieSceneReplaceableActorBinding", tag the binding
(tagName "Player") so gameplay can find it, then gameplay calls SetBinding at
runtime.

Inspect with GetCustomBindingType. Custom Replaceable subclasses require C++ and
are out of scope for skill-driven authoring.

### Dynamic Binding (Director Blueprint)

Tells the sequence to ask a function for the target on every evaluation. It is
authored on the Director Blueprint and works with any binding kind (see the
Director skill). Keep resolver functions cheap: no asset loading or spawning.

### Player proxy pattern

1. Add a placeholder pawn as a possessable and author against it.
2. TagBinding(binding, "Player").
3. Resolve the real player through Dynamic Binding (declarative, preferred) or
   a runtime SetBinding.

### GOTCHAS

1. AddActors auto-creates the default transform track. Do not add a second.
2. Modifying spawnable template state needs SaveDefaultSpawnableState to
   resync the template.
3. ConvertToCustomBinding requires the class to be registered and allowed by
   the editor's class rules.
4. Dynamic Binding resolvers run every evaluation - keep them cheap.
5. Runtime SetBinding affects the live LevelSequenceActor only, not the asset.
