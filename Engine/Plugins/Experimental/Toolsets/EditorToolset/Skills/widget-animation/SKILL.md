---
name: widget-animation
description: "Create, list, or edit animations on a UMG Widget Blueprint -- fades, color, render transform, margin, or material parameters driven by a Sequencer track."
---

## UMG Widget Animation Workflows

A UMG Widget Animation is a `UWidgetAnimation` asset stored inside a `UWidgetBlueprint`. It inherits `UMovieSceneSequence`, so every Sequencer tool that accepts a `UMovieSceneSequence`, `UMovieSceneTrack`, `UMovieSceneSection`, or `UMovieSceneChannel` works on it unmodified. Use WidgetBlueprintEditorSubsystem for the widget tree and for the UMG-specific animation lifecycle, binding and track operations (from Python, call them on `unreal.get_editor_subsystem(unreal.WidgetBlueprintEditorSubsystem)`), and the generic SequencerScripting providers (MovieSceneBindingExtensions, MovieSceneTrackExtensions, MovieSceneSectionExtensions, MovieScenePropertyTrackExtensions, MovieSceneSequenceExtensions) for tracks, sections, and keyframes.

### Core workflow

1. Get the widget blueprint via AssetTools / asset path: `/Game/UI/WBP_MyWidget` (no `_C` suffix).
2. Discover its widgets: `WidgetBlueprintEditorSubsystem.GetWidgets(widget_blueprint)` returns an `FUMGWidgetTreeInfo` with every `UWidget*` in the tree.
3. Create the animation: `WidgetBlueprintEditorSubsystem.CreateWidgetAnimation(widget_blueprint, "FadeIn", length_seconds=0.5)` returns `FWidgetAnimationInfo{Animation, AnimationName, DisplayLabel, LengthSeconds, BindingCount}`.
4. Bind the widget(s) you want to animate: `WidgetBlueprintEditorSubsystem.AddWidgetToAnimation(widget_blueprint, animation, target_widget)` returns an `FMovieSceneBindingProxy`. Pass that proxy to every SequencerScripting method that takes a `binding` parameter.
5. Add a track: `MovieSceneBindingExtensions.AddTrack(binding, trackType)` then `MovieSceneTrackExtensions.AddSection(track)` and `MovieSceneSectionExtensions.SetRange(section, startFrame, endFrame)`.
6. Key the section: `MovieSceneSectionExtensions.GetNumericChannels(section)` returns one descriptor per float/double channel (channel name, precision); pass the descriptor matching the channel name from the cheat sheet below to `AddFloatKey(channel, inTime, newValue)` (or `AddDoubleKey` when the descriptor is double precision). Bool, integer and string channels use `AddBoolKey` / `AddIntegerKey` / `AddStringKey(section, channelName, frame, value)` (string channels back the Text track). Byte channels (the Visibility track) have no MCP key tool: from Python, take the section's byte channel with `unreal.MovieSceneSectionExtensions.get_channels_by_type(section, unreal.MovieSceneScriptingByteChannel)` and call `add_key(unreal.FrameNumber(frame), value)` or `set_default_by_name(enumValueName)`; without Python, drive fades with RenderOpacity instead.
7. Compile the blueprint: `WidgetBlueprintEditorSubsystem.CompileWidgetBlueprint(widget_blueprint)`. Save via `AssetTools.save_asset`.

### Widget property -> track type cheat sheet

This is the single most important section. Widget animation tracks are authored as standard property tracks that target the widget's UPROPERTY path. Pick the track class by property type, then use `MovieScenePropertyTrackExtensions.SetPropertyNameAndPath(track, propertyName, propertyPath)` to bind it to the specific property.

| Property | Widget types | Track class | Channel names | Extra setup |
|---|---|---|---|---|
| Visibility | Any UWidget | `MovieSceneByteTrack` | Byte channel | `MovieScenePropertyTrackExtensions.SetByteTrackEnum(track, "/Script/UMG.ESlateVisibility")` |
| RenderOpacity | Any UWidget | `MovieSceneFloatTrack` | `RenderOpacity` | `SetPropertyNameAndPath(track, "RenderOpacity", "RenderOpacity")` |
| ColorAndOpacity (TextBlock/Image/Border/Button) | TextBlock, Image, Border, Button | `MovieSceneColorTrack` | `R`, `G`, `B`, `A` | `SetPropertyNameAndPath(track, "ColorAndOpacity", "ColorAndOpacity")` |
| RenderTransform (Translation/Rotation/Scale/Shear) | Any UWidget | `MovieScene2DTransformTrack` | `Translation.X/Y`, `Rotation`, `Scale.X/Y`, `Shear.X/Y` | `SetPropertyNameAndPath(track, "Render Transform", "RenderTransform")` |
| Padding / Margin | Anything with FMargin property (Border, overlay slots) | `MovieSceneMarginTrack` | `Left`, `Top`, `Right`, `Bottom` | `SetPropertyNameAndPath(track, "Padding", "Padding")` |
| Scalar / Vector material parameters | Image with dynamic material, Border, ProgressBar | `MovieSceneWidgetMaterialTrack` | Per-parameter | Not a property track, so do not use `SetPropertyNameAndPath`. Name the brush property that holds the material with `WidgetBlueprintEditorSubsystem.SetWidgetMaterialTrackBrushPropertyPath(track, ["Brush"])` (`["Brush"]` on an Image); a track with no path animates nothing. This sets only the path: it does not create the parameter channels. |
| Text (simple string) | TextBlock | `MovieSceneStringTrack` | String channel | `SetPropertyNameAndPath(track, "Text", "Text")` (works only if `Text` is a UPROPERTY on the widget class variant you're using). |

Slot properties (padding/anchors inside panels) need a SLOT binding, not a widget binding. Pass the UPanelSlot directly to `AddWidgetToAnimation`:
  `WidgetBlueprintEditorSubsystem.AddWidgetToAnimation(widget_blueprint, animation, widget_info.Slot)`
then add a `MovieSceneMarginTrack` on the resulting binding targeting the slot's Padding property.

### Binding resolution — how it works at runtime

At runtime, `UWidgetAnimation::LocateBoundObjects` walks the `AnimationBindings` array (one `FWidgetAnimationBinding` per bound widget or slot) and resolves each by **name** against the live `UUserWidget`'s WidgetTree. That means:
- Renaming a widget in the tree **will** rebind the animation correctly (the variable-name-to-GUID map on the Widget Blueprint keeps things consistent).
- Renaming a widget outside the tool flow (e.g. raw UObject::Rename) breaks the binding silently — use `WidgetBlueprintEditorSubsystem.RenameWidget` which handles the remap.
- An `FWidgetAnimationBinding` with `bIsRootWidget=true` resolves to the `UUserWidget` itself. Non-root entries resolve to a named child in the `WidgetTree`. Slot entries store both `WidgetName` (the child) and `SlotWidgetName` (the slot's FName).

### Creating, listing, renaming, removing animations

All on WidgetBlueprintEditorSubsystem. Rename, remove, duplicate and move are not supported during PIE, as in the Animations tab:
- `CreateWidgetAnimation(widget_blueprint, name, length_seconds=1.0)` -> FWidgetAnimationInfo
- `ListWidgetAnimations(widget_blueprint)` -> TArray<FWidgetAnimationInfo>
- `FindWidgetAnimation(widget_blueprint, name)` -> FWidgetAnimationInfo (Animation is null if not found)
- `RenameWidgetAnimation(widget_blueprint, animation, new_name)` -> bool
- `SetWidgetAnimationDisplayLabel(animation, display_label)` -> bool (the friendly label in the Animations panel)
- `SetWidgetAnimationLength(animation, length_seconds)` -> bool (updates the playback range)
- `RemoveWidgetAnimation(widget_blueprint, animation)` -> bool
- `DuplicateWidgetAnimation(widget_blueprint, animation)` -> the copy, with a unique name, at the end of the list
- `MoveWidgetAnimation(widget_blueprint, animation, new_index)` -> bool (the order of the Animations tab)

### Binding management

- `AddWidgetToAnimation(widget_blueprint, animation, widget_or_slot)` -> FMovieSceneBindingProxy
- `GetWidgetAnimationBindings(animation)` -> TArray<FMovieSceneBindingProxy>
- `GetWidgetAnimationBindingInfos(widget_blueprint, animation)` -> TArray<FWidgetAnimationBindingInfo> (each binding's BindingID, every widget it animates in WidgetNames, and bWidgetExists=false for a binding left behind by a deleted or renamed widget)
- `RemoveWidgetBinding(animation, binding_guid)` -> bool
- `AddWidgetsToAnimationBinding(widget_blueprint, animation, binding_id, widgets)` -> bool: more widgets share the binding's tracks (Add Selected in the Sequencer)
- `RemoveWidgetsFromAnimationBinding(widget_blueprint, animation, binding_id, widgets)` -> bool: the binding and its tracks stay (Remove Selected)
- `ReplaceAnimationBindingWidgets(widget_blueprint, animation, binding_id, widgets)` -> the new BindingID: the tracks move to the widgets (Replace with)

### Track settings

- `GetTransformMask2D(section)` / `SetTransformMask2D(section, channels)`: the active channels of a `MovieScene2DTransformSection` (the Active Channels menu). Inactive channels keep their keys.
- `GetWidgetMaterialTrackBrushPropertyPath(track)` / `SetWidgetMaterialTrackBrushPropertyPath(track, path)`: the brush property a `MovieSceneWidgetMaterialTrack` animates.

### What transfers from the SequencerScripting providers unchanged

Every tool whose signature takes a `UMovieSceneSequence`, `UMovieSceneTrack`, `UMovieSceneSection`, or `FMovieSceneBindingProxy` is usable against a widget animation: `MovieSceneBindingExtensions.AddTrack` / `FindTracksByType`, `MovieSceneSequenceExtensions.AddTrack` / `SetDisplayRate` / `SetPlaybackRange` / `AddMarkedFrameRangeToSequence`, `MovieSceneTrackExtensions.AddSection` / `GetSections`, `MovieSceneSectionExtensions.SetRange` / `SetBlendType` / `GetNumericChannels` / `AddFloatKey` / `AddDoubleKey` / `AddBoolKey` / `AddIntegerKey`, `MovieSceneSectionEasingExtensions.SetEaseInDuration` / `SetEaseOutDuration`, `MovieScenePropertyTrackExtensions.SetPropertyNameAndPath` / `SetByteTrackEnum`, all binding-tag tools (`MovieSceneBindingTagExtensions`), all condition tools (`MovieSceneConditionExtensions`).

### What does NOT transfer (for widget animations)

- `LevelSequenceEditorSubsystem` / `LevelSequenceEditorBlueprintLibrary` operations: `PlayAsync`, `PauseAsync`, `SetPlayheadFrameAsync`, `GetCurrentLevelSequence`, `FocusLevelSequenceAsync`, outliner state, curve editor state, selection, and track filters. The UMG sequencer tab is a separate UI host; these require an open Level Sequence.
- `AddActors`, `AddActorsByName`, `AddSpawnable*`, `CreateCameraBinding`, `BakeTransformWithSettings`, binding-class conversion - all actor/camera/Control-Rig-specific. For UMG, use `AddWidgetToAnimation` instead of `AddActors`.

### GOTCHAS

1. The widget blueprint must have a compiled GeneratedClass before `AddWidgetToAnimation` is called. The tool auto-compiles if needed, but this is slow - prefer explicit `WidgetBlueprintEditorSubsystem.CompileWidgetBlueprint` when authoring many animations in sequence.
2. `UPanelSlot` bindings require the slot's `Content` to be non-null. Empty slots cannot be bound.
3. The generic Python API `unreal.MovieSceneSequenceExtensions.add_possessable(widget_anim, widget)` returns an empty FGuid for widget animations because `UWidgetAnimation` does not override `CreatePossessable`. Use `WidgetBlueprintEditorSubsystem.AddWidgetToAnimation` instead — it is the only supported Python path for UMG binding creation.
4. Animation names share the Widget Blueprint's variable namespace, so creating an animation that collides with a widget or function name is rejected up front. Always use `RenameWidgetAnimation` rather than raw `UObject::Rename` so the variable-name-to-GUID map stays in sync.
5. After structurally modifying animations (create/remove/rename binding), compile the blueprint before invoking the animation at runtime or playing PIE.
6. `UWidgetAnimation::IsTrackSupportedImpl` explicitly supports MovieSceneAudioTrack, MovieSceneEventTrack, MovieSceneMaterialParameterCollectionTrack, MovieSceneTimeWarpTrack. Other tracks fall through to the base sequence's implementation - property tracks (float/bool/byte/color/margin/2d-transform/widget-material) work, but exotic track types (skeletal animation, Control Rig) are not meaningful for widgets.
