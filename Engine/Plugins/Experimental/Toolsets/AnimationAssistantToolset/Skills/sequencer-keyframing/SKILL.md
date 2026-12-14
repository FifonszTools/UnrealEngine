---
name: sequencer-keyframing
description: "Keyframing on any Sequencer section (Level Sequence, UMG Widget Animation, or other UMovieSceneSequence): keys, defaults, interpolation, and the Curve Editor."
---

## Keyframing

Tool names below are Provider.Method; arguments are camelCase in JSON.

### Channels

Discover channels first. MovieSceneSectionExtensions.GetNumericChannels(section)
returns one descriptor per float or double channel (section, precision, index,
channel name); GetChannelNames(section) lists names for every channel type.
- Transform: Location.X/Y/Z, Rotation.X/Y/Z, Scale.X/Y/Z
- Control Rig: controlName.Location.X, controlName.Rotation.Y, ...
- Property tracks: the property name directly (for example "Intensity")

The channel set depends on the section type: transform has 9, a float track 1.
A stock single-channel section can have an unnamed channel; an empty name is
valid when it identifies a unique match. Not every channel supports numeric
keys (bool, integer, string and event channels have their own operations).

### Adding numeric keys (descriptor flow)

1. descriptors = MovieSceneSectionExtensions.GetNumericChannels(section);
   pick the descriptor whose channel name matches.
2. Pass that descriptor to AddFloatKey(channel, inTime, newValue, subFrame,
   timeUnit, interpolation) or AddDoubleKey(...), choosing the one that matches
   the descriptor's precision. inTime is a frame in the declared timeUnit
   (display rate by default). Each call returns a key descriptor.
3. Interpolation is per key: SmartAuto (default), Auto, User, Break (independent
   in/out tangents), Linear, Constant (step/hold). Read and change it later with
   GetKeyInterpolation(channel, key) / SetKeyInterpolation(channel, keys,
   interpolation). IsKeyTangentWeighted(channel, key) /
   SetKeyTangentWeighted(channel, keys, bWeighted) turn weighted tangents on or
   off (on makes Auto and SmartAuto keys User; keys that were unweighted get
   default weights). FlattenKeyTangents(channel, keys) zeroes the tangents of
   cubic keys and leaves Linear and Constant keys alone.
4. Edit existing keys with the key descriptor: GetKeys(channel), GetKeyTime /
   SetKeyTime, GetFloatKeyValue / SetFloatKeyValue (and Double variants),
   RemoveKey(channel, key).

Key descriptors belong to their channel and sequence; do not reuse them after
deleting keys, undoing, or changing the owning sequence. Index-based queries
are positions in the current key array, not stable identities.

Typed channels use the section and channel name directly:
AddBoolKey(section, channelName, frame, value), AddIntegerKey, AddStringKey.
There is no interpolation argument.

### Querying

GetChannelKeys(section, channelName) returns mixed-type JSON
[{frame, value, interpolation?}, ...]; interpolation is omitted for
bool/byte/string/event channels. GetChannelKeysByIndex(section, channelName,
indices) selects by 0-based index. RemoveChannelKeyAtFrame(section, channelName,
frame) removes at a display frame. EvaluateChannelKeys(section, channelName,
startFrame, endFrame) returns sampled values across a range from the existing
curve (it does not author keys), using the section's owning sequence; no open
editor is needed. Filter by range on the client:
[k for k in keys if start <= k["frame"] <= end].

### Defaults

A channel's default is the value used where no keys provide one; absence of a
default is distinct from numeric zero. HasDefault(channel), GetFloatDefault /
GetDoubleDefault, SetFloatDefault / SetDoubleDefault, RemoveDefault.

### Curve Editor

LevelSequenceEditorSubsystem: OpenCurveEditor, CloseCurveEditor,
IsCurveEditorOpen, GetCurveEditorChannelsWithSelectedKeys,
GetCurveEditorSelectedKeys(channel) (indices), SelectCurveEditorKeys(channel,
indices), EmptyCurveEditorSelection, ShowCurve(channel, bShowCurve),
IsCurveShown(channel). Obtain channels and selected-key indices from the
current editor context, and verify both selection and curve visibility when
presenting an edit. After changing time or keys, await skeletal evaluation
(LevelSequenceEditorSubsystem.WaitForEvaluationAsync) before reading a pose or
capturing a viewport.

Buffered curves, also on LevelSequenceEditorSubsystem: GetNumBufferedCurves
counts them. The rest need the Curve Editor open. BufferCurves stores a copy
of the curves selected in its tree or with selected keys, ApplyBufferedCurves
writes the buffer onto the selected curves, and SwapBufferedCurves does the
same and puts the replaced keys back in the buffer. When several selected
curves match one buffered curve, a swap keeps the keys of just one of them
there, and which one is not defined. Curves pair by full name, which is made
of the binding, track and channel names, so a curve under a differently named
binding or track pairs by name only if the two full names still match,
ignoring case. With no name in common they pair by position in no defined
order, and only when the buffer and the selection hold the same number of
curves. The buffer is not emptied until its Sequencer closes, and can still
hold curves buffered or swapped in earlier, so read GetNumBufferedCurves
before pairing by position: one curve at a time needs it to read 1. A buffer
that holds more cannot pair one curve by position, and a reopened Sequencer
starts with an empty one. BufferCurves raises on an empty selection, a curve
that cannot be buffered, such as an event channel, or two selected curves
sharing a name, as two sections on one track give. Apply and Swap raise on an
empty selection or buffer, a curve that cannot be buffered, a locked or
read-only owner, and a match that covers none of the selected curves. Selected
curves sharing a name all take the buffered curve of that name when the buffer
holds only one. A partial match is applied and then raises, naming the curves
left out. Applying keys past the end of a bounded section grows the section
when its track expands sections to their keys. An applied cubic key, or a
constant key that follows one, takes the buffered tangents as set by hand, so
an automatic one becomes a user key. A constant key is applied without the
weight of its arrive tangent. Undo restores the curves but not the buffer.
BlendToBuffer in the control rig skill blends toward this buffer. A curve
stays selected after an apply replaces its selected keys.
ShowCurve(channel, false) deselects its tree row and EmptyCurveEditorSelection
clears every key selection. A curve is out of these calls once neither selects
it. When BlendToBuffer is meant for every shown curve, call
EmptyCurveEditorSelection first, since a curve left in the key selection would
otherwise be the only one blended.

Selected keys, also on LevelSequenceEditorSubsystem:
SetSelectedKeysInterpolation(interpolation),
SetSelectedKeysTangentWeighted(bWeighted) and FlattenSelectedKeyTangents act on
the Curve Editor's selected keys when it is open and has some, otherwise on
Sequencer's selected float and double keys, and raise when nothing is selected.
They change keys as SetKeyInterpolation, SetKeyTangentWeighted and
FlattenKeyTangents do. A Sequencer selection with a key on a locked section
raises and changes no key.

### Ease curves

EaseCurveToolSubsystem eases each selected key toward the key after it, in the
Curve Editor selection when it has one and the Sequencer selection otherwise.
ApplyPresetToSelectedKeys(sequence, library, category, name, operation) takes a
preset from an EaseCurveLibrary asset by its category and name.
ApplyTangentsToSelectedKeys(sequence, tangents, operation) takes an
EaseCurveTangents normalized to run from (0, 0) to (1, 1). The operation is
InOut, In (only the arrive tangent of the next key) or Out (only the leave
tangent of the selected key). GetSelectedKeyTangents(sequence) reads the
average ease back and GetSelectedKeyError(sequence) says why the selection
shows none. Only float and double keys with a key after them are eased.

### Section blending

MovieSceneSectionExtensions.SetBlendType(section, type):
- Absolute (default): replaces the prior value
- Additive: added to the prior value
- Relative: added relative to the default
Choose the section blend mode independently of per-key interpolation.
