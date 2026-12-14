---
name: sequencer-camera
description: "Use this skill for Sequencer cameras: creating cameras, camera cuts, locking a viewport to a camera, animating camera movement, depth of field, and camera shakes."
---

## Sequencer Cameras

Tool names below are Provider.Method; arguments are camelCase in JSON.

### Creating a camera

LevelSequenceEditorSubsystem.CreateCameraBinding(bSpawnable) returns the
CineCameraActor's binding and adds a Camera Cut Track if absent. Spawnable is
the sequence-owned form. bSpawnable=false places a CineCameraActor in the
level and binds it as a plain possessable, never a Replaceable binding, so it
renders in Movie Render Queue and PIE without a binding override. Where the
editor does not allow spawnables (for example UEFN) request the possessable
form. Choose the creation mode the editor permits rather than expecting a
spawnable request to fall back. Resolve the binding with
GetBoundObjectsForBinding to reach the live camera actor.

### Position a camera by keying its transform track, NOT by a spawn pose

CreateCameraBinding spawns the camera at the editor viewport's current pose
and auto-adds a MovieScene3DTransformTrack whose section holds default
(zeroed) values. That defaulted section overrides any spawn-time pose, so
setting the spawnable template transform (or the actor transform) does NOT
move the evaluated camera: the transform track always wins. The only reliable
way to place a camera is to key that transform track.

For each camera:
1. Get the auto-added MovieScene3DTransformTrack with
   MovieSceneBindingExtensions.FindTracksByType(binding, trackType) (add one
   with MovieSceneBindingExtensions.AddTrack if absent), then take or add a
   section (MovieSceneTrackExtensions.GetSections / AddSection) and set its
   range across the cut with MovieSceneSectionExtensions.SetRange.
2. MovieSceneSectionExtensions.GetNumericChannels(section) lists the channels:
   Location.X/Y/Z, Rotation.X/Y/Z (Rotation.Z is yaw) and Scale.X/Y/Z. Pass the
   descriptor to AddFloatKey or AddDoubleKey (match the descriptor's channel
   precision), with the frame, value and interpolation.
3. One hold key per channel at the cut start pins a static pose (a lone key
   holds across the whole section, so interpolation is irrelevant); two or more
   keys animate it.

Creating several cameras without keying each one leaves them all at the same
default pose, so cuts between them look like one static shot. Key every
camera's transform track.

Static pose example: Location 500,0,150 and yaw 180 (facing back) = six hold
keys at the cut start. Push-in example: keep yaw 180 held, and key Location at
both cut endpoints (X 500 -> 250, Z 180 -> 175) with cubic-style interpolation
for an ease.

After authoring, lock the viewport and scrub to verify the camera actually
moves: LevelSequenceEditorSubsystem.SetLockCameraCutToViewportAsync(true), then
SetPlayheadFrameAsync to the cut start, midpoint and end, and
SceneCaptureToolset.CaptureEditorViewport at each. Two adjacent captures with identical
framing mean no motion: no transform track, wrong binding, or wrong keys.

Spline paths use MovieScene3DPathTrack; actor attachment uses
MovieScene3DAttachTrack. CineCameraActor settings groups (all animatable via
property tracks): Filmback (sensor size, defines aspect), Lens (focal length,
aperture f-stop, min/max), Focus (method Disabled/Manual/Tracking, distance).

### Camera Cut Track

One per sequence, sequence-level. Each section references a camera binding.
1. Add cameras (CreateCameraBinding, or AddActors for existing CineCameraActors).
2. Add a section to the Camera Cut Track for each cut
   (MovieSceneTrackExtensions.AddSection).
3. MovieSceneSectionExtensions.SetCameraCutBinding(section, cameraBinding,
   rootSequence) takes a binding proxy (what CreateCameraBinding and
   GetBindings return), NOT a raw GUID. The full object binding ID (guid,
   sequence ID, resolve-parent index) is resolved for you; pass rootSequence
   for nested-sequence contexts so the camera ID includes the hierarchy.
4. SetRange to cover the desired timeline. Camera creation adds a default cut
   section but does not extend it to the full playback range.

Verify the assignment took: ObjectToolset.GetProperties(section,
["cameraBindingId"]); the GUID must match the camera binding's. A dropped
binding falls back to the default camera.

Blending: a Camera Cut track blends only when its "Can Blend" option is on,
and that option is off by default and cannot be set from script. With it off,
the track supports no easing and removes overlaps between cut sections, so
overlapping cuts or setting ease durations has no effect. Blends between
cameras inside a Camera Cut track need that option enabled in the Sequencer UI.
When blending is on, blends interpolate location, rotation, and any keyed lens
or filmback properties.

### Per-cut verification (multi-cut sequences)

Lock the viewport (SetLockCameraCutToViewportAsync true), then for each cut:
SetPlayheadFrameAsync to its midpoint, ForceUpdateAsync, and
SceneCaptureToolset.CaptureEditorViewport. The capture's metadata.camera.location
reflects the rendered view, including camera modifiers, so it may differ from the
cut camera's keyed Location. Visually confirm hero framing; fix and
re-capture per cut. If headless or unable to verify, stop and report.
LevelSequenceEditorBlueprintLibrary.IsCameraCutLockedToViewport queries the
lock state. The lock is required to preview cuts during playback or scrub.

### Lock the viewport to one camera

LevelSequenceEditorSubsystem.SetLockCameraBindingToViewport(binding, true)
pilots the active level viewport to the binding's camera, as the camera lock
button on the binding's row does, and turns the camera cut lock off so the
Camera Cut track stops driving the viewports and this one stays on that camera
wherever the playhead is while the camera exists. Another Sequencer with its
own camera cut lock on can still take the viewport back where the viewport
shows that Sequencer's world and allows cinematic control. Outside playback,
locking can evaluate the sequence to release the viewports the Camera Cut
track holds, which re-fires Event Repeaters and puts back animated properties
changed without a key. A blend between cuts keeps overriding the view of every
viewport that allows cinematic control, this one included when it does, until
the Camera Cut track blending ends it or stops being evaluated. This
Sequencer's track ends a blend of its own once it next sets a cut, which it
does not while its cut's camera does not resolve. A spawnable camera does not
exist outside its spawn range, so leaving that range ends the lock, which then
has to be set again.
When no level viewport is active, or Play In Editor covers the active one or
it shows a world other than the camera's, locking pilots the first of the
level editor's viewports on screen that shows the camera's world and that Play
In Editor does not cover, or when none is on screen, the first of them that
does, and for a perspective camera the first such one that already shows a
perspective view, where there is one. When no level editor viewport shows the
camera's world, as while Play In Editor runs in its own window with Sequencer
bound to the play world, the active level viewport takes the lock whichever
world it shows, unless Play In Editor covers it, or the first one Play In
Editor does not cover where no level viewport is active, as while the Viewport
tab is behind another tab. That lock releases no other viewport and evaluates
nothing. A level editor viewport that a media capture or Media Profile output
of the active viewport captures counts as on screen while the capture runs.
Any other counts only if it has not ticked yet or has ticked in the last
quarter of a second, so once a script has run that long without letting the
editor tick only one that has not ticked yet counts, and while the editor is
in the background with Use Less CPU when in Background on, which slows it to
three frames a second, a viewport that has ticked can miss that window between
frames. A viewport another tool builds, such as the one a media capture of a
camera builds, is never picked this way.
Locking switches the viewport it locks to perspective for a perspective camera
unless that viewport already shows a perspective view, as an orthographic
viewport does while a Camera Cut lock shows it a perspective camera or it
pilots one with Exact Camera View on. Such a viewport keeps its orthographic
type, so unlocking gives it back its orthographic view. Unlocking never
switches a viewport back, so one the lock switched stays perspective. Locking
keeps the pilot of any other level viewport already piloting the camera. A
viewport Play In Editor covers never takes the lock, so locking raises while
Play In Editor covers the active level viewport and no other level editor
viewport shows the camera's world.
The binding must be in the focused sequence and resolve to an actor. To lock,
that actor must have a camera component that is active and gives the viewport
its view, which needs the actor's default preview on unless its camera
component is selected.
A lock on a camera spawned in the same engine tick takes effect only once the
editor next ticks.
CreateCameraBinding, or AddActors binding a camera actor, already pilots the
current level editing viewport to the camera and turns the camera cut lock
off.
IsCameraBindingLockedToViewport(binding) reports whether any level editor
viewport is piloted to the camera, even while a Camera Cut lock holds that
viewport, until a Camera Cut track with its camera cut lock on next sets a cut
on it and clears the pilot, or a Motion Design viewport can drop it soon after
it next draws. A lock on a camera spawned in the same engine tick as the query
or unlock counts only once the editor next ticks, so await a frame, for
example with WaitForEvaluationAsync, after creating a camera binding or
otherwise spawning a camera.
A Camera Cut track showing the camera is not a pilot and does not count.
SetLockCameraBindingToViewport(binding, false) releases every level editor
viewport piloted to the camera and leaves alone a viewport another tool
builds, such as a media capture's. While Play In Editor or Simulate runs, the
query and unlocking also cover a level editor viewport piloting the camera's
counterpart in the other world, where that world keeps the camera's level and
the camera is not transient, as a spawnable is. While Play In Editor runs
several play worlds, an editor world camera's counterpart is looked for only
in the last of them. VCam takes back a pilot it keeps on a viewport when it
next updates and no Camera Cut lock holds that viewport, after which
IsCameraBindingLockedToViewport returns true again. Call
SetLockCameraCutToViewportAsync(true) to have the level viewports that allow
cinematic control follow the Camera Cut track again. That call reaches only
the Level Sequence Editor's Sequencer, while SetLockCameraBindingToViewport
falls back to another editor's, such as Motion Design's, when the Level
Sequence Editor has no level sequence focused.

### Depth of Field

Property tracks (MovieSceneFloatTrack, then
MovieScenePropertyTrackExtensions.SetPropertyNameAndPath; discover the exact
path with ObjectToolset.ListProperties first):
- Focus method lives under FocusSettings. Disabled: sharp everywhere. Manual:
  animate "FocusSettings.ManualFocusDistance". Tracking: actor-tracked focus via
  FocusSettings.TrackingFocusSettings. Pick one; the inactive mode is ignored.
- Aperture: "CurrentAperture", a direct property on UCineCameraComponent, NOT
  under LensSettings. Lower f-stop gives a shallower depth of field.
- Focal length: "CurrentFocalLength", also direct. LensSettings is a separate
  struct holding min/max limits, not the live focal length.

### Camera Shake

MovieSceneCameraShakeTrack on the camera binding; sections reference a
UCameraShakeBase subclass. It is additive on the authored transform and
previews only when the viewport is camera-locked.

The shake class lives at nested `shakeData.shakeClass`, NOT a flat `shakeClass`
(deprecated). Add the track and section normally, then
ObjectToolset.SetProperties(section, {"shakeData": {"shakeClass": {"refPath":
"..."}}}) and verify with ObjectToolset.GetProperties(section, ["shakeData"]).
If the class is unregistered, query candidates with
ObjectToolset.SearchSubclasses(CameraShakeBase). For Blueprint shakes use the
asset content path (`/Game/.../CS_Foo.CS_Foo_C`).

### Aspect ratio

Filmback (sensor) defines camera aspect; the CameraComponent's Constrain Aspect
Ratio and the LevelSequence's aspect-ratio axis constraint interact:
- Constrained and filmback != viewport -> letterboxing.
- Unconstrained -> FOV stretches; can look wrong off-aspect.
- Cuts between cameras with different filmbacks -> FOV pops; match filmbacks or
  animate CurrentFocalLength across the blend.
Safe default: match filmback to the output aspect and leave Constrain on.

### Out of scope

- Lens distortion (LensComponent plugin) is not wrapped.
- Camera rigs (CineCameraRigs): animate the rig actor; the camera inherits.
- ISO and shutter speed: set via ObjectToolset.SetProperties on the component.

### GOTCHAS

1. One camera is active at a time (cut sections are exclusive).
2. The camera cut lock must be on (SetLockCameraCutToViewportAsync true) to
   preview cuts during playback or scrub. Locking a viewport to one camera
   with SetLockCameraBindingToViewport turns it off. While Sequencer is bound
   to a running game, as in Play In Editor outside Simulate, the game's own
   view stops following cuts as well.
3. Property path rule: struct properties use "Struct.Field" (for example
   FocusSettings.ManualFocusDistance, Filmback.SensorWidth); direct float/bool
   properties use the bare name (CurrentFocalLength, CurrentAperture). Verify
   with ObjectToolset.ListProperties before keying - a guessed path produces
   silent dead tracks.
4. A spawnable request in UEFN is refused; use a possessable camera.
5. CreateCameraBinding adds a camera cut section but does not extend it to the
   full playback range - call SetRange explicitly.
