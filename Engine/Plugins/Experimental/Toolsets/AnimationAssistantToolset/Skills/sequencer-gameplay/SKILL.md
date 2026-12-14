---
name: sequencer-gameplay
description: "Gameplay integration for Sequencer: event tracks that fire Blueprint logic, triggering sequences from gameplay, blending cinematic and AnimBP animation, and runtime conditions."
---

## Sequencer Gameplay Integration

For binding types, tags, Dynamic Binding and the player proxy pattern see the
Bindings skill. Tool names below are Provider.Method; arguments are camelCase
in JSON. UEFN does not permit Director Blueprint conditions, Director event
authoring, or experimental AnimMixer workflows.

### Event tracks

MovieSceneEventTrackExtensions.AddEventTriggerSection(eventTrack) fires keys as
the playhead crosses each. A section alone is inert: it needs an event KEY
referencing a Director Blueprint endpoint.
AddEventRepeaterSection(eventTrack) fires every frame in its range.

GetChannelNames on a trigger section returns ["None"]: that is the event
channel, not a numeric or string channel, so AddFloatKey will not add an event.

End-to-end event authoring (load the Director skill):

  SequencerDirectorToolset.AddEventKey(sequence, eventSection, boundObject,
  functionName, frame, bCallInEditor)

- boundObject: an actor resolved from the binding with
  LevelSequenceEditorSubsystem.GetBoundObjectsForBinding(binding).
- functionName: the reflected UFUNCTION name ("SetActorHiddenInGame"),
  resolved via FindFunctionByName. Neither the spaced Blueprint-editor display
  name nor a Python snake_case identifier resolves.
- frame: display-rate frame on the section. bCallInEditor also fires the event
  when scrubbing the editor.
Returns false and logs a Kismet error on failure (usually: boundObject has no
method matching functionName); called directly from Python that error surfaces
as a raised exception rather than a false return. Verify with
MovieSceneSectionExtensions.GetChannelKeys on the trigger section.

Payload arguments are not set by AddEventKey. For complex payloads or
multi-argument events, author and compile the Director Blueprint graph in an
editor that supports it (Director skill). If you only want to mark intent (no
actual fire), use a marked frame with a descriptive label instead
(MovieSceneSequenceExtensions.AddMarkedFrameRangeToSequence).

### Triggering sequences from gameplay

Place a LevelSequenceActor in the level referencing the sequence; call
Play/Stop/Pause from Blueprint. AutoPlay starts on level load.

When Finished is a per-section completion mode: Restore State (default), Keep
State, Don't Restore State. Set it with
MovieSceneSectionExtensions.SetCompletionMode(section, mode); Keep State
persists the final state after playback finishes.

### Gameplay and cinematic blending

To blend Sequencer animation with the character's AnimBP:
1. Reference the gameplay character as a possessable, not a spawnable.
2. Set the section's Animation Mode to UseAnimationBlueprint (NOT the default
   Custom Mode, which bypasses the AnimBP entirely).
3. Use Slots in the AnimBP to inject Sequencer animation.
4. Drive blend weights for transitions.
For proxy-actor-in-editor to real-player-at-runtime, see the Bindings skill
(Replaceable bindings).

To animate an AnimInstance variable from Sequencer, mark it "Expose to
Cinematics" on the AnimBP. Without that flag it does not appear as a track
target; this is the usual cause of "my variable is missing".

### Conditions

Runtime conditions control whether tracks or sections evaluate.
MovieSceneConditionExtensions:
  SetSectionCondition(section, conditionClass) / GetSectionCondition / ClearSectionCondition
  SetTrackCondition(track, conditionClass) / GetTrackCondition / ClearTrackCondition
  SetTrackRowCondition(track, rowIndex, conditionClass) / GetTrackRowCondition / ClearTrackRowCondition
The getters return the condition OBJECT, which you edit with
ObjectToolset.SetProperties; creating the condition is distinct from
configuring it.

Built-in condition classes (the class path splits modules):
- /Script/MovieSceneTracks.MovieScenePlatformCondition (PC/console/mobile)
- /Script/MovieSceneTracks.MovieSceneDirectorBlueprintCondition (custom)
- /Script/MovieScene.MovieSceneGroupCondition (AND/OR composition of the
  permitted child conditions)

For a DirectorBlueprintCondition, SetXCondition only attaches it. Create and wire
its bool evaluation function with SequencerDirectorToolset.CreateConditionEndpoint
(Director skill), then author the body and compile; an uncompiled condition is
skipped at runtime.

Scope guidance:
- Section condition: a single clip gated on state.
- Track row condition: alternate takes on the same track gated by state.
- Track condition: the whole track gated (rare).

Platform-gated alternate take (track-row conditions, NOT two section conditions
on row 0):
1. Row 0 = Windows take: SetTrackRowCondition(cameraCutTrack, 0,
   "/Script/MovieSceneTracks.MovieScenePlatformCondition"). Configure the
   condition object through ObjectToolset: validPlatforms=[WindowsClient,
   WindowsServer], bInvert=false.
2. Row 1 = console take: SetSectionRowIndex(altSection, 1), then
   SetTrackRowCondition(cameraCutTrack, 1, the same class) with
   bInvert=true.
Without SetSectionRowIndex both sections collide on row 0 and the later one
shadows the earlier regardless of condition.

Preview overrides can force a condition true in the editor
(bEditorForceTrue): read them back before concluding runtime platform logic is
wrong. Verify gameplay behavior as well as editor appearance.

### GOTCHAS

1. Condition class paths split modules: Platform/DirectorBlueprint in
   /Script/MovieSceneTracks; Group in /Script/MovieScene.
2. When Finished = Restore State is the default; set Keep State per section to
   persist.
3. Gameplay blending needs UseAnimationBlueprint mode, not Custom.
4. AnimBP variables without "Expose to Cinematics" never appear as track
   targets.
