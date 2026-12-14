---
name: sequencer-anim-tools
description: "Use this skill for motion trails (show, pin actors/controls/sockets, trail space and offset, display settings), Time Posing (offset animation over a window with falloff) and transforming actors about a pivot in Sequencer."
---

## Sequencer animation tools: motion trails, Time Posing, Edit Pivot

Tool names below are Provider.Method; arguments are camelCase in JSON (read the
schema for exact parameter names). Every tool here is on
SequencerAnimToolsEditorLibrary (Python: unreal.SequencerAnimToolsLibrary,
snake_case arguments). Failures raise with the reason; read it before retrying.
Functions that take levelSequence need it open and focused in Sequencer
(LevelSequenceEditorBlueprintLibrary.OpenLevelSequence). Frames are
display-rate frames unless timeUnit is TickResolution.

### Motion trails

1. SetMotionTrailsVisible(true) shows actor and Control Rig trails, like the
   Animation Mode "Motion Paths" button. With nothing pinned it pins the
   current selection. AreMotionTrailsVisible reports the state.
2. Pin without changing the actor or control selection:
   - PinActorMotionTrail(levelSequence, actor): the actor needs a Transform track.
     When its trail is not drawn yet, selected trail keys are deselected.
   - PinControlRigMotionTrail(levelSequence, controlRig, controlName): only
     Transform, TransformNoScale and EulerTransform controls have trails.
   - PinSocketMotionTrail(levelSequence, component, socketName): a socket or
     bone; the component or its actor needs a Control Rig, skeletal animation
     or Transform track. Socket trails have no keys.
   Each returns a trailId. PinSelectedMotionTrails pins whatever is shown for
   the selection.
3. GetPinnedMotionTrails lists {trailId, name, color, bHasOffset, spaceName}.
   Trail ids change whenever trails are rebuilt (hidden and shown again, a
   Sequencer opened or closed), so read them again instead of caching.
4. UnpinMotionTrail(trailId), UnpinSelectedMotionTrails, UnpinAllMotionTrails.
5. Pinned trails only: SetMotionTrailSpace(trailId, spaceActor,
   componentOrSocketName) draws the trail relative to another actor (None uses
   its root); ClearMotionTrailSpace returns to world. SetMotionTrailOffset
   (trailId, offset) draws it moved without changing keys; ClearMotionTrailOffset.
6. GetMotionTrailSettings / SetMotionTrailSettings: style, range (playback,
   selection, or framesBefore/framesAfter), thickness, keys, marks, colors,
   maxNumberPinned (5 to 100). Read, edit, pass the whole struct back; saved
   to the editor preferences except keyColor, which lasts the session.
7. Editing the path the trail draws is keying: move keyed world transforms with
   ControlRigSequencerLibrary Get/SetActorWorldTransforms or
   Get/SetControlRigWorldTransforms at the key frames. A socket or bone path is
   ControlRigSequencerLibrary.GetSkeletalMeshComponentWorldTransforms with
   referenceName.

### Time Posing (offset animation over a window with falloff)

1. SetTimePosingActive(levelSequence, true). The window opens by link mode:
   CurrentFrame (around the current time, follows it), AroundRange (fars on
   the selection or playback range), Fixed (on the selected keys).
2. GetTimePosingRange / SetTimePosingRange(levelSequence, {farLeft,
   middleLeft, middleRight, farRight}): full weight inside the middles,
   falloff out to the fars, nothing at or outside the fars. Needs
   farLeft < middleLeft <= middleRight < farRight, one display frame between
   a far and its middle. Not available in AroundRange.
   FrameTimePosingRangeOnSelectedKeys fits the middles to the selected keys.
3. GetTimePosingWeight(levelSequence, frame) returns 0 to 1.
4. TimePoseActorWorldTransform / TimePoseControlRigWorldTransform(..., frame,
   worldTransform) key the transform at a frame strictly inside the fars and
   spread the change to the other keys in the window by weight (one undo).
   Control keys go to the control's section to key, so Anim Layers apply.
   With Time Posing on, other keyed edits at the current time also spread.
5. GetTimePosingSettings / SetTimePosingSettings: centerWidth and
   falloffWidth (seconds, used when Time Posing first turns on for a
   Sequencer), falloff curve, linkMode, bSetKeyOnBoundaries, colors.
   The band opacity is the console variable TimePosing.BandOpacity.

### Edit Pivot

TransformActorsAboutPivot(levelSequence, actors, frames, delta,
pivotTransform, bKeepOrientation) keys World * Pivot^-1 * Delta * Pivot at
each frame; bKeepOrientation orbits the actors and keeps their rotation.
It is one undo step. Actors that cannot be keyed (not bound, or no Absolute
Transform section) are skipped with an error in the log instead of raising,
unless no actor can be keyed.
For Control Rig controls use ControlRigSequencerLibrary.TransformControlsAboutPivot.
SetEditPivotToolActive(true/false) turns the interactive Edit Pivot tool on or off
in the viewport (select the actors or controls first; it turns itself off when
the selection changes). IsEditPivotToolActive reports it.

### Turning the tools on and off

Motion trails: SetMotionTrailsVisible / AreMotionTrailsVisible. Time Posing:
SetTimePosingActive / IsTimePosingActive (per sequence). Edit Pivot:
SetEditPivotToolActive / IsEditPivotToolActive. Motion trails and the Edit
Pivot tool share the level editor's tool slot, so only one of them runs at a
time; Time Posing runs alongside either.

### GOTCHAS

1. Motion trail pin, space and offset tools raise while trails are hidden.
2. Turning the Edit Pivot tool on stops motion trails; call
   SetMotionTrailsVisible(true) again afterwards, which turns the pivot tool off.
3. Trails evaluate over several editor ticks; viewport captures right after
   pinning may not show the whole path yet.
4. Time Posing state belongs to the open Sequencer and is lost when it closes.
