---
name: sequencer-core
description: "Starting point for any Sequencer-backed animation - Level Sequences, UMG Widget Animations, other UMovieSceneSequences. For UMG Widget Animation also use UMG animation guidance."
---

## Sequencer Core

Sequence, track, section, channel, folder, condition, and tag operations work
on generic MovieScene sequences, including UMG widget animations. Editor
playback, selection, outliner, and focus operations require an open Level
Sequence. Tool names below are Provider.Method; arguments are camelCase in
JSON (a leading `b` on bool names stays: `bSpawnable`).

### Other skills (load on demand)

Bindings (custom/replaceable, tags); Keyframing (keys, interpolation, curve
editor); Camera (cameras, cuts, DoF, shake); ControlRig (CR tracks, controls,
layers, space switching); Gameplay (events, conditions, gameplay blending);
ImportExport (FBX, AnimSequence link/export); Director (Director BP - event
endpoints, resolver functions); AnimMixer (Mixer layers, transitions,
decorations - separate plugin); WidgetAnimation (UMG). A skill missing from
ListSkills isn't offered in this editor - see "Restricted editors".

### Lifecycle

LevelSequenceEditorBlueprintLibrary.CreateLevelSequence(packagePath, assetName);
GetCurrentLevelSequence / GetFocusedLevelSequence. Open, close and refresh are
asynchronous: LevelSequenceEditorSubsystem.OpenLevelSequenceAsync,
CloseLevelSequenceAsync, RefreshCurrentLevelSequenceAsync (refresh after bulk
modifications). MovieSceneSequenceExtensions.SetDisplayRate(sequence, rate),
SetPlaybackRange(sequence, start, end), GetBindings, FindBindingByName.

### Playback and evaluation

LevelSequenceEditorSubsystem.PlayAsync, PauseAsync, SetPlayheadFrameAsync(frame),
PlayToFrameAsync(frame), ForceUpdateAsync (re-evaluate at the current frame),
RestorePreAnimatedStateAsync, WaitForEvaluationAsync.
LevelSequenceEditorBlueprintLibrary: IsPlaying, GetGlobalPosition,
SetPlaybackSpeed / GetPlaybackSpeed, SetLoopMode / GetLoopMode,
SetSelectionRangeStart/End and GetSelectionRangeStart/End (focused-sequence
state, no sequence argument), GetTrackFilterNames / SetTrackFilterActive.

Opening, closing, scrubbing, playing, pausing, changing focus, and restoring
pre-animated state can require a later editor world tick. Await the Async
operation before reading the evaluated skeletal pose or capturing the
viewport. A synchronous setter returning does not establish that the pose is
ready.

### Time and sections

Use each operation's declared time units. Display frames and tick-resolution
frames are different; frames are integers in display rate (30 at 30 fps is one
second), not seconds. End frames are exclusive. Sections may be unbounded:
check MovieSceneSectionExtensions.HasStartFrame / HasEndFrame before reading
GetStartFrame / GetEndFrame. Set ranges with SetRange(section, start, end).
Split a section in two at a frame with SplitSection(section, frame), which
returns the new section starting there, and cut one side off with
TrimSection(section, frame, bTrimLeft). Both keep skeletal animation and
sub-sequence source offsets in step, unlike setting the bounds directly.

Stacking alternate takes in the same time range REQUIRES explicit rows:
MovieSceneSectionExtensions.SetSectionRowIndex(section, rowIndex). Without it
the sections share row 0 and the later one shadows the earlier.

Pre-roll evaluates a section before it starts without rendering, which warms up
cloth and physics: SetPreRollFrames / SetPostRollFrames (>= 0). Section
configuration: SetBlendType (Absolute, Additive, Relative), SetEaseInDuration /
SetEaseOutDuration (MovieSceneSectionEasingExtensions), SetCompletionMode,
MovieSceneTrackExtensions.GetSectionToKey.

Shot and camera cut sections draw thumbnails in Sequencer.
LevelSequenceEditorSubsystem.RefreshThumbnails(sections) redraws the given
sections' thumbnails, as a section's Refresh thumbnails action does. It raises
when no Level Sequence is open, for a section the Sequencer does not show and
for one without thumbnails. Refresh All is
MovieSceneUserThumbnailSettings.RedrawThumbnails on the class default object.

MovieSceneSlomoTrack multiplies world time dilation and affects gameplay.
MovieSceneTimeWarpTrack remaps the sequence's internal time through an
animatable curve; add the track and a section, find its channel with
MovieSceneSectionExtensions.GetNumericChannels, and key it (see the Keyframing
skill). Sub-sequence sections control hierarchy navigation:
LevelSequenceEditorSubsystem.FocusLevelSequenceAsync(subSection) takes a
MovieSceneSubSection from a sub-track's GetSections, NOT a LevelSequence;
FocusParentSequenceAsync; LevelSequenceEditorBlueprintLibrary.GetSubSequenceHierarchy.

### Tracks and properties

MovieSceneBindingExtensions.AddTrack(binding, trackType) and
MovieSceneSequenceExtensions.AddTrack(sequence, trackType) take a track class;
MovieSceneTrackExtensions.AddSection(track). Adding an actor binding can also
add its default transform track. Find that track (FindTracksByType) before
creating another.

Common track classes:
- Transform (binding): MovieScene3DTransformTrack, *AttachTrack, *PathTrack,
  *ConstraintTrack.
- Animation (binding): MovieSceneSkeletalAnimationTrack (assign the clip with
  MovieSceneSectionExtensions.SetSkeletalAnimation(section, assetPath)),
  *ControlRigParameterTrack (ControlRig skill), *AnimationMixerTrack (AnimMixer
  skill).
- Camera: MovieSceneCameraCutTrack (sequence, one per sequence),
  *CameraShakeTrack (binding), *CinematicShotTrack.
- Property (binding): MovieSceneFloatTrack / Bool / Integer / Double / Byte
  (call MovieScenePropertyTrackExtensions.SetByteTrackEnum first) / Color /
  Vector / Rotator / String / Text / ObjectProperty / ActorReference.
- Audio/FX (binding): MovieSceneAudioTrack, *FadeTrack, *SlomoTrack,
  *ParticleTrack, *MaterialTrack.
- Structure (sequence): MovieSceneSubTrack, *EventTrack (Gameplay and Director
  skills; needs Director Blueprints), *SpawnTrack (auto), *DataLayerTrack,
  *LevelVisibilityTrack, *CVarTrack, *VisibilityTrack, *TimeWarpTrack.

A property track drives nothing until it is bound to a reflected property:
MovieScenePropertyTrackExtensions.SetPropertyNameAndPath(track, propertyName,
propertyPath). propertyName is the Sequencer UI label; propertyPath is the
engine property path on the bound object - CamelCase, dot notation for nested
fields (for example "Intensity", "FocusSettings.ManualFocusDistance").
Without this call keys land but the bound object's property does not move.

Skeletal-animation sections need an animation asset whose skeleton matches the
bound mesh. Content such as meshes and sound belongs to a component, not the
actor (see the Bindings skill).

### Folders, marked frames, section groups, clipboard

Folders carry structure, not contents: MovieSceneSequenceExtensions.AddRootFolderToSequence,
MovieSceneFolderExtensions.AddChildTrack / AddChildObjectBinding / AddChildFolder,
GetChildTracks / GetChildObjectBindings / GetChildFolders.
Marked frames: MovieSceneSequenceExtensions.AddMarkedFrameRangeToSequence,
GetMarkedFramesFromSequence, FindMarkedFrameByLabel, DeleteMarkedFrame.
SetMarkedFramesShownGlobally / AreMarkedFramesShownGlobally control whether a
sequence's marks are also drawn while another sequence in the hierarchy is focused.
ClearMarkedFramesShownGlobally hides them for a sequence and every sub-sequence beneath it.
Section groups move together when one member is dragged: MovieSceneSequenceExtensions.GroupSections(sequence, sections),
UngroupSection, GetSectionGroup (the members of one group), GetSectionGroups (one section per group, expand with GetSectionGroup).

Clipboard: LevelSequenceEditorSubsystem.Copy{Bindings,Tracks,Sections,Folders}ToText
return reusable payloads (CopyFoldersToText returns separate folder, binding
and track payloads); use each with its matching Paste*FromText. PasteTracksFromText
takes target bindings (none for sequence-level); PasteSectionsFromText takes
target tracks and a paste frame.

### Property discovery - do not guess names

For ObjectToolset.SetProperties the keys must exactly match the engine's
canonical name (camelCase, for example `skeletalMeshAsset`, NOT Python
snake_case):
  1. ObjectToolset.ListProperties(instance) -> canonical top-level names.
  2. For struct properties, ObjectToolset.GetProperties(instance, [name])
     reveals the inner field shape.
  3. ObjectToolset.SetProperties with the matching nested dict, exact names.

Component-owned properties (mesh, sound, ...) live on sub-components: find them
with ActorToolset.GetComponents, set them on the component, then
LevelSequenceEditorSubsystem.SaveDefaultSpawnableState(binding) for spawnables.
UObject references are path strings across MCP boundaries.

### Outliner and selection

Native outliner tools return transportable handles with editor-session and
sequence identity. Re-query after closing or reopening Sequencer or changing
focus. Use transportable handles when passing outliner nodes between tool calls.
Path-based forms avoid handles entirely: GetOutlinerPaths (every path, in tree
order), SetNodesExpandedByPath(paths, bExpanded), IsNodeExpandedByPath(path),
ExpandAllOutlinerNodes; GetOutlinerTree returns a typed hierarchy snapshot with
parent indices. Expanding a track reveals its channel rows (Volume, Pitch);
leaves hold no expansion state, so expand the parent. Mute, solo, deactivate,
lock and pin are SetNodeMuted / SetNodeSolo / SetNodeDeactivated / SetNodeLocked /
SetNodePinned with matching Get*Nodes queries. Sequencer Groups (the Group
Manager's groups) are GetNodeGroups, CreateNodeGroup(name, nodes), GetNodeGroupName /
SetNodeGroupName, GetNodeGroupNodes, AddNodesToNodeGroup / RemoveNodesFromNodeGroup
and DeleteNodeGroup. GetNodeGroupPaths / RemoveNodePathsFromNodeGroup read and clear
stored paths, including those of deleted nodes that GetNodeGroupNodes omits.
SetNodeGroupFilterEnabled / IsNodeGroupFilterEnabled filter the outliner to a
group's members. SortAllNodes restores the default order (type, then label) and
clears stored sorting orders. SortNodesByStartTime(nodes, bDescending) and
ReorderNodes(nodes) order the given nodes among their siblings and store the result
as sorting orders. A binding orders its children by type and label, so sorting nodes
under a binding raises.

Selection: LevelSequenceEditorBlueprintLibrary Get/Select{Tracks,Sections,Bindings,
Folders,Channels} and EmptySelection. Selection can include a track's parent
folder; GetDirectlySelectedFolders returns only folders the user selected
directly. Section queries (GetSectionsForNodes) do not change selection.

### Restricted editors (e.g. UEFN)

UEFN permits approved native providers with further method, class, property,
and asset restrictions. A restricted editor only allows the track, binding and
condition classes its class rules permit, and refuses the rest with "... is not
allowed in this editor". A refusal is final for that class in this project:
do not retry it or look for another route; switch to an allowed alternative
(a possessable instead of a spawnable).

In UEFN, Director Blueprint authoring is unavailable (so event tracks,
Director Blueprint conditions and dynamic bindings are refused and the Gameplay
and Director skills are not offered), spawnables and template changes are
unavailable, experimental AnimMixer is unavailable, and Sequencer FBX export
is not offered; FBX import is.

### Verify what you wrote

A tool result that reports success means the call succeeded, NOT that the
visible outcome matches your intent. For any change that affects what the user
sees - cameras, animation, keyframes, transitions, shakes, character
placement - verify visually:

1. Lock the viewport to the cinematic camera with
   LevelSequenceEditorSubsystem.SetLockCameraCutToViewportAsync(true).
   Otherwise you capture the free editor camera, not what the sequence renders.
2. Scrub (SetPlayheadFrameAsync, awaited) to multiple points across each shot:
   start, middle, end of each section, both sides of every cut, key event
   frames. One screenshot at one frame is not coverage.
3. SceneCaptureToolset.CaptureEditorViewport(...) at each, and analyze the returned
   image: subject framed, nothing floating or clipping, motion happens when it
   should.

After every non-trivial write, read back numerically: ObjectToolset.GetProperties
after SetProperties; GetStartFrame / GetEndFrame after SetRange; GetKeys or
GetChannelKeys after adding keys; GetBindings count after AddActors. Numeric
matching is necessary but not sufficient. Report any verification that could
not be performed.

Visual defects to scan for:
- Character floating above the ground (bSnapToGround left off on
  LevelToolset.AddToSceneFromAsset - see the Bindings skill).
- Feet sliding through a transition (root-motion clips without
  KeepState/AccumulatedOffset chaining - see the AnimMixer skill).
- Limbs clipping into the body (Control Rig axis conventions guessed from
  channel names instead of verified - see the ControlRig skill).
- Subject out of frame (camera never animated, or a transform track fighting
  world-space root motion).
- Camera not moving when it should (cuts between cameras at identical poses -
  CreateCameraBinding spawns at the viewport pose; key a 3D transform track -
  see the Camera skill).
- Conditional content invisible (sections gated by a condition need
  bEditorForceTrue=true on the condition to preview in the editor - see the
  Gameplay skill).
- Event keys that look armed but do nothing at runtime (payload variables left
  unset on AddEventKey - see the Director skill).
