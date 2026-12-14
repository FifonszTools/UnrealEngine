---
name: sequencer-director
description: "Use this skill for authoring a LevelSequence's Director Blueprint: event endpoints (Event tracks) so events fire, resolver functions for Replaceable/Spawnable DirectorBlueprintBinding so bindings resolve to a runtime actor (e.g. player pawn), or driving low-level node graph authoring on the Director Blueprint."
---

## Sequencer Director Blueprint

Every LevelSequence can own a Director Blueprint (UBlueprint owned by
the sequence, not a standalone asset). It holds event endpoints (Event
tracks) and resolver functions (DirectorBlueprintBinding dynamic
bindings).

Pick the entry point by complexity:

### One-call: AddEventKey

For "fire MyFunc on this actor at frame N":

Use AddEventKey with the sequence, trigger section, an actor resolved from
its binding, reflected UFUNCTION name, and display-rate frame (e.g. 120).
Enable call_in_editor when the event should also fire during editor scrub.

Creates the endpoint, builds the FMovieSceneEvent, plants the channel
key - one atomic transaction. Returns True on success. Failures log a
Kismet error (usually: bound_object has no method matching
function_name); called directly from Python that error surfaces as a
raised exception rather than a False return.

Preconditions: the Event Track + trigger section must exist (create them
through sequence editing first); bound_object should be a real UObject
(typically from LevelSequenceEditorSubsystem.GetBoundObjectsForBinding on a binding).

Payload parameters are NOT set by this call - any arguments the target
function takes default-construct at runtime (a warning naming them is
logged). For explicit argument values use the low-level path below.

### One-call: CreateDynamicBindingResolver

For "make this Replaceable binding resolve to GetPlayerPawn at runtime":

CreateDynamicBindingResolver takes the sequence, a Replaceable or
Spawnable DirectorBlueprintBinding, and a resolver function name such as
"ResolvePlayer".

Creates a function graph on the Director BP that returns
FMovieSceneDynamicBindingResolveResult, wires it into the binding's
dynamic-binding slot, and returns the function-entry node. The entry node
also carries a ResolveParams output pin
(FMovieSceneDynamicBindingResolveParams) already bound for you, so you can
pull the runtime resolve params into your graph if you need them. **The function body is empty by design** - author it via
Blueprint graph editing (drop a GetPlayerPawn node + MakeStruct +
BlueprintToolset.ConnectPins). Then compile the Director Blueprint -
that's what stamps CompiledFunctionName onto the binding; without it
the resolver fails silently.

### One-call: CreateConditionEndpoint

For "only evaluate this section/track/row when my Blueprint logic says so":

CreateConditionEndpoint takes the sequence, a MovieSceneSection or
MovieSceneTrack host, and a function name such as "EvaluateGate". For a
track host, row_index=-1 gates the whole track; another index gates one row.

Ensures a Director Blueprint Condition on the host (creates one if absent,
reuses an existing one) and creates a function graph with the condition
signature (takes FMovieSceneConditionContext, returns bool), wired into the
condition. Returns the function-entry node. **The function body is empty by
design** - author the bool logic in the Blueprint graph, then
compile the Director Blueprint; that stamps the compiled
function name onto the condition, without it the condition is skipped.

Rejects a host that already carries a non-director condition - clear it via
MovieSceneConditionExtensions.ClearSectionCondition /
ClearTrackCondition / ClearTrackRowCondition first.

Attaching/clearing conditions and the other condition classes (platform,
group) are handled by MovieSceneConditionExtensions (Set*/Get*/Clear*Condition). Scope, CheckFrequency,
b_editor_force_true and payload variables are EditAnywhere on the condition:
set them via set_editor_property on the condition UObject, which you get
from the native accessor section.get_section_condition() (or the track /
row equivalents). Retrieve the condition object before editing its
properties; a class-path string is not an object reference.

### Low-level: Director Blueprint graph authoring

For anything beyond the three one-call cases above (custom payloads,
multi-node graphs, conditionally-gated resolvers):

GetOrCreateDirectorBlueprint returns the sequence-owned UBlueprint. Add a
function graph, create and connect its nodes (or author the graph as text
with BlueprintDslToolset.Write, reading BlueprintDslToolset.Docs first), then
compile the Blueprint. The graph editing calls accept the returned UBlueprint;
the DSL tools take its path.

### Verification

- Always compile the Director Blueprint after structural edits -
  compile errors surface at compile, not runtime.
- Event keys: re-read the section's keys; every entry
  should have a non-empty value at the expected frame.
- Dynamic bindings: open the sequence and confirm the binding's Dynamic
  Binding panel shows the resolver function name.

### GOTCHAS

1. AddEventKey needs the event section to exist first.
2. function_name is the reflected UFUNCTION name - the C++ spelling
   ("SetActorHiddenInGame"). CreateQuickBinding resolves it with
   FindFunctionByName, so neither the spaced BP-editor display name
   ("Set Actor Hidden In Game") nor the Python snake_case identifier
   ("set_actor_hidden_in_game") will resolve.
3. CreateDynamicBindingResolver only works on DirectorBlueprintBinding
   variants - verify with LevelSequenceEditorSubsystem.GetCustomBindingType.
4. Resolver function body is empty by default; without authoring +
   compile the binding falls back to the editor preview.
5. Director BP edits don't auto-compile - always BlueprintToolset.CompileBlueprint.
6. Director BP isn't a content-browser asset; only acquire it via
   GetOrCreateDirectorBlueprint, never as a standalone asset.
