---
name: 'SoundContainer'
purpose: 'A sound container: entries of soft waves with shared and per-entry playback values, the modes that pick one entry per play, and the stacking, randomizing and window math a consumer plays it with'
status: 'experimental'
status_remark: 'not enabled by default; API and on-disk layout are freely breakable and carry no deprecation weight'
---

# SoundContainer

A sound container is a set of sounds that plays one per play: one sound, or a pick among several, with playback values
shared by every sound and values of each sound's own. `FSoundContainer` is a plain UStruct, so any UObject, UStruct,
Blueprint variable or parameter can hold one. The container is data: what plays it, and how, is up to the code that
holds it, which this README calls the **consumer**.

**SoundContainer is Experimental. Features are incomplete, and APIs and data formats change without notice.** It is
not enabled by default; a plugin or project that uses it lists it as a dependency.

## What it is

- **Entries.** `SoundData` holds `FSoundContainerEntry` values: a soft `USoundWave` and the values that entry plays its
  wave with (`EntryData`).
- **Exact waves.** An entry holds a wave whose class is exactly `USoundWave` (`UE::SoundContainer::CanHoldWave`). A
  MetaSound Source, a procedural wave and a source bus derive from `USoundWave`, and a container holds none of them; a
  consumer that plays a MetaSound holds it apart from the container.
- **Shared values.** `ContainerData` holds the values every entry plays with.
- **Playback data.** The built-in data types, `FSoundContainerPlaybackData` (level, pitch and filters) and
  `FSoundContainerEntryPlaybackData` (an entry's level, pitch and filters, its window, fades and release). Every value
  has a random offset; a play moves a value by a random amount within its offset, either way.
- **Modes.** `Mode` picks the entry each play uses: Single mode plays its one entry, and the Random and Shuffle selection
  rules pick one of several. The modes are a hierarchy of their own (`FSoundContainerMode`) that takes the entries and
  the consumer's rules; they hold no playback data.
- **Rules.** `FSoundContainerRules` say which data types a consumer reads, and which of an entry's window end, fade out
  and release it applies.
- **Playback mode and loading.** `PlaybackMode` plays each wave once or loops the whole wave; `LoadBehavior` asks the
  consumer to load a wave as a play picks it, or every wave with what holds the container.
- **Math.** `UE::SoundContainer` holds the free functions: stacking an entry's values on the shared ones, randomizing
  them for a play and moving a changed value by the amounts a play picked, timing a window's end, a key of an entry's
  wave, and a reflection walk that finds every container a UStruct holds.
- **Editors.** A details panel shows every `FSoundContainer` whole, as banks of knobs over its values, a picker per wave,
  and each wave's lane in a window of its own. The knob banks and lanes are widgets a host can lay out on a card of its
  own, over an edit source that can offer bindings.

## Adopting it

A consumer:

1. Holds an `FSoundContainer`.
2. Conforms it under its rules as its editors change the mode or the entries (`Conform`, `SetMode`). Conforming keeps
   what the mode plays under the rules and gives the container and each entry the data types the rules name.
3. Picks with `PickIndex` on a copy of its shuffle (`FSoundContainerShuffle`), so only a pick that plays moves the
   shuffle's pass on.
4. Loads the pick, as `LoadBehavior` asks, and reads its wave through `LoadEntryWave`, which returns none for a wave the
   container does not hold.
5. Reads the data types its rules name, stacking an entry's level, pitch and filters on the shared ones where it plays
   them together (`StackDecibels` and its siblings), and randomizing them for the play (`RandomizeSharedValues`,
   `RandomizeEntryValues`).
6. Times a window's end with `TimeWindowEnd` if it can't end a wave at a point in it.

A container holds exact SoundWaves only. `ExactClass` on `FSoundContainerEntry::SoundWave` narrows the stock asset
picker, but C++, a Blueprint or a binding can still set a subclass there, so the container checks the class itself:
`Conform` clears such a wave and keeps its entry, `IsDataValid` reports it by its entry, and `LoadEntryWave` returns
none for it.

A consumer that drives values by property path, such as a binding system, leaves alone the members marked `NoBinding`:
the load behavior, the mode, the playback mode and every random offset.

In the editor, a consumer that holds containers in UStructs of its own:

- Registers the rules of the container each such UStruct holds, at its path (`RegisterRules`), at startup, and removes
  them at shutdown, so a details panel edits a container there under them. Any other container takes the default rules
  (`GetDefaultRules`): the built-in playback data types, and every value applied.
- Registers a preview (`ISoundContainerPreview`, `RegisterPreview`), through which a lane's Play button plays a wave.
  Without one, a lane has no Play button.
- Can lay the knob banks and lanes out on a card of its own (`SSoundContainerKnobBank`, `SSoundContainerLane`), over an
  edit source of its own (`FSoundContainerEditSource`) whose container view answers which parameter drives a value
  (`CardModel::FContainerBindings`).

## Architecture

| Module | Type | Role |
|---|---|---|
| `SoundContainer` | Runtime | The data model: the container, its entries and playback data, the modes, the rules, the shuffle, and the stacking, randomizing and window math. Depends on Core, CoreUObject and Engine only. |
| `SoundContainerTest` | UncookedOnly | CQTest coverage of the data model and the math. |
| `SoundContainerEditor` | Editor | The container's editors: the details layout of every `FSoundContainer`, the knob banks and lanes a host can lay out too, the edit sources they write through, the model behind them over a container view, the waveform lane and its peak cache, the Slate style set, and the hooks a host registers its rules and its preview with. Its tests live under `Private/Tests`. |

No module links a MetaSound module, since a container holds no MetaSound. The editor module draws its knobs with the
AudioWidgetToolkit plugin and its lanes' peaks with the AudioWidgets plugin.

The editor module knows no consumer. A host reaches it through its hooks (`SoundContainerEditorHooks.h`): the rules
registered for a holder UStruct and a container path, which a details panel looks up from the property it shows outward,
and the preview the lanes play through. A host's card passes its own container view, whose callbacks answer its bindings.

## Development conventions

Epic's engine-wide C++ standard applies. Everything below is specific to this plugin.

**Documentation.** One README, plus per-feature detail in the overview of the header that owns the feature, with
nothing in both. On a reflected declaration the comment is the editor tooltip: open with a sentence or two in plain
words, and put developer notes on `//~` lines, which UHT leaves out. A member's comment describes only what the member
does. A change updates its docs in the same changelist. Docs describe what is: no history, changelist or ticket
references. Where docs and code disagree, the code is right. Write "UObject" and "UStruct" for the Unreal types.

**No backward-compatibility code.** No `CoreRedirects`, `FCustomVersion` scaffolding, `PostSerialize` migration hooks,
deprecation shims, `UE_DEPRECATED` or legacy members. API-breaking changes are acceptable while the plugin is
experimental.

**Keep the exported API surface small.** Go a step further only when something forces it: a private header, then no
export, then `MinimalAPI` on reflected types, then `UE_INTERNAL` on anything exported that is not meant to be called
from outside the engine. `UE_INTERNAL` is not deprecation.

**Data is data.** Instanced data UStructs carry no virtual functions or behavior; a separate hierarchy, the modes, takes
them as arguments. Add no base, UStruct or field that nothing reads yet. "Metadata" means editor-only data; a UStruct a
runtime reads is named `...Data`; a flag only a UI reads, such as a Randomize toggle, is editor-only data.

**Exact waves.** A container holds waves whose class is exactly `USoundWave`, checked by `CanHoldWave` wherever a wave
is conformed, validated or read; `ExactClass` narrows only the stock asset picker. A MetaSound or another procedural
sound belongs to the consumer, never to an entry.

**API shape.** Overload an existing entry point and pass the step that differs as a `TFunctionRef`, rather than adding
functions. Type names are nouns.

**Comments.** Plain sentences, "If <condition>, then <action>, since <cause>", naming the real values and functions. No
history words such as "was", "now", "no longer" or "moved".

**Procedural sounds.** A MetaSound or other procedural sound is "one-shot" or "plays until stopped", never "looping";
"loop" is for waves.

**Editor.** New optional behavior on a shared widget goes in a child class that takes the base's arguments, as
`SAudioToolkitRangeKnobWidget` does, rather than more arguments on the base. When a change splits or repeats a UI
element, it keeps the element's shape, color and place, and changes only the count or the layout.

**Testing.** CQTest, with test names that read as sentences. Assert on behavior, not log text. Every fix gets a test
that fails without it. After a pointer assert, add `CA_ASSUME`, since the analyzer can't see that the assert returns.
No tests for editor chrome.

**Files.** CRLF line endings and ASCII. Log with `UE_LOGF` under `LogSoundContainer`.

## Testing

Coverage is CQTest editor automation in `SoundContainerTest`, for the runtime, and in `SoundContainerEditor` under
`Private/Tests`, for the editors, registered under `Audio.SoundContainer`:

| Category | Module | Covers |
|---|---|---|
| `Audio.SoundContainer.Runtime` | `SoundContainerTest` | What each mode picks among the entries that hold a wave; Shuffle playing every entry once per pass and never beginning a pass with the wave that played last, even when entries share it, following the waves entries name rather than positions, going on past an entry taken away, and starting over when an entry names another wave, as an edit that moves or swaps waves makes it, though the count holds; conforming under a consumer's rules and data types, a new container and its entries starting with the built-in playback values, and rules naming no data types leaving the data as it is; how an entry's level, pitch and filters stack on the shared ones; when a window ends a wave at its pitch; each Randomize toggle being editor-only data and each offset reaching a cook; each play picking a randomized shared value within its offset, spread across it, a value with no offset staying put, a low-pass cutoff stopping at 20 Hz and a bypassed high-pass staying bypassed; an entry's randomized values, a fade in stopping at zero, the window's start staying before its moved end, an end of zero staying so, a loop's start moving past a StopTime it never reaches, which stays as it is, and values with no offset left as they are; a value that changes during a play moving by the amount the play picked, held within the offset it has now; finding a container an instanced struct holds; validation warning of the entries a mode will not play, of an empty Single mode only while no binding can supply its sound; and a container holding exact SoundWaves only: a procedural wave or a source bus read as none, cleared by conforming with its entry kept, and reported by its entry unless a binding can supply its wave |
| `Audio.SoundContainer.Editor` | `SoundContainerEditor` | Waveform lane peak binning, envelope gain (the wave before the start holding the level where a loop plays it), envelope outline (each fade its own line, crossing the other where they overlap, and none for a fade of no length) and its gain-to-height mapping, where a lane's boxes sit (none on an empty window, and no fade-out box on a lane without a fade out), which handle a press takes (a box before a window bar) and how far a drag moves it (a level above the knob's range dragging down from where it is), and clip rule; the selection rules a selector offers, the exact SoundWaves Single mode and a selector take, and a wave applied through a view without rules; knob arc mapping (pitch among them), bypass ends, readouts and their parsing in any culture, edited state, a typed value and offset clamping to the knob's bounds, a bypass staying one, the time knobs keeping the window and both fades within the wave, the lane envelope at the shared level and the lane handles' knobs, and the span a random offset draws around its value, kept within the arc and past a low-pass arc's top at its highest cutoff, none for a bypassed filter; a container no binding reaches taking none under the default rules, and the edits its details make through the property handle: a knob edit one ValueSet change, a drag one edit of Interactive steps, an offset drag, the Loop toggle (One Shot, the mode's zero value, included), and a mode change, a Single mode wave and a selector wave picked, conformed and scaled as a card does them; rules registered for a holder applying to it and what derives from it until removed, a derived type's own coming first; the default rules; and a lane having a Play button only while a preview is registered, which its toggle plays the lane's entry through |

No test needs an audio device or a rendering context; the editor tests build their widgets offscreen. Filter on `Audio.SoundContainer` to run everything.

## Deviations

- **Entries are an array addressed by position.** Reason: a consumer can address an entry by a path such as
  `SoundData[2]`, and a Single mode container always has its one entry at index 0. The cost is that removing an entry
  moves every later one, so editors keep the order fixed (`EditFixedOrder`) and a consumer that keys anything by
  index, such as bindings, moves it along.
- **The modes are a hierarchy apart from the container's data.** Reason: instanced data carries no behavior, so a mode
  takes the entries and the consumer's rules as arguments rather than holding them.

## Known issues and limitations

- **Conforming and validating load the waves they check.** `FSoundContainer::Conform` and `IsDataValid` load each
  entry's wave synchronously to check its class, in every mode, so conforming a large container can hitch.
- **Only the pickers keep a derived wave out.** `ExactClass` on `FSoundContainerEntry::SoundWave` limits the property
  editor's picker to exact SoundWaves, and the container's own pickers filter the same way, but C++, a Blueprint or a
  binding can still set a MetaSound Source, a procedural wave or a source bus there, since each derives from
  `USoundWave`. Conforming clears such a wave, validation reports it, and a consumer's play sets it aside.
- **A details panel finds rules only through the UStruct that declares the path.** `GetRules` asks the registry about
  the UStruct that declares each property on the path, from the container outward, and stops at an instanced struct,
  so rules registered for a UStruct that inherits the path's first property, rather than declaring it, do not reach a
  details panel. Register the rules for the declaring UStruct, or for the instanced UStruct that holds the container.

- **A lane's boxes meet when its fades fill the window.** The fade-in, level and fade-out boxes then sit on one point,
  and only the fade-in box takes a press there; shorten a fade or widen the window to reach the others.
- **A lane has no Play button while no preview is registered.** The lanes play a wave only through a host's preview
  (`RegisterPreview`), so a lane built while none is registered, as in an editor with no host plugin enabled, has no
  Play button, and keeps none once one registers.
- **The lane's Play tooltip and the Release knob's tooltip name Play Sound and Stop Source.** They describe how the host
  that registers the preview and the rules plays the wave.

## Feature index

Detail lives in the header that owns the feature. Paths relative to `Source/`.

| Feature | Header |
|---|---|
| Sound containers: entries of soft waves, each an exact SoundWave (`CanHoldWave`, read through `LoadEntryWave`) with values of its own beside the container's; the modes that pick an entry (Single, which always holds its one entry, and the Random and Shuffle selection rules, Shuffle following the waves its entries name), conformed and validated under a consumer's rules (`FSoundContainerRules`), validation writing to `FDataValidationContext`; the built-in playback values, which a new container and its entries start with, and how an entry's stack on the shared ones (`StackDecibels` and its siblings); a value with a random offset above zero, which each play moves by a random amount within that offset, either way (`RandomizeSharedValues`, `RandomizeEntryValues`), a bypassed filter staying bypassed, a time at zero or above, and the window keeping a length within the wave; a value that changes during a play moving by the amounts the play picked (`FSoundContainerRandomDeltas`, `ApplyRandomDeltas`); when a window ends a wave for a consumer that times the end itself (`TimeWindowEnd`); the Playback Mode, which loops the whole wave or plays it once; Load on Execution or Load with Parent; finding the containers a UStruct holds (`ForEachContainer`); the container and its playback data as BlueprintTypes | `SoundContainer/Public/SoundContainer.h` |
| The sound container editors a host's card and a container's details share: banks of knobs over its playback values (Single mode's three by three, a selector's shared two by two, one wave's own, and one wave's level, pitch and filters alone), each drag one undo entry, with the Randomize menu, the random offset readout and Alt drag, and a bind button where the source offers bindings; the full lane of one entry's wave, its bars and boxes dragging as the knobs turn, with a Play button after its bind button while a preview is registered, shown while the lane is hovered and kept in view while the wave plays, with a play icon and a stop square of its size, which previews the wave, Browse To, which finds the wave in the Content Browser last used, the drawer included, and the Loop toggle; and the source they edit through, a host's, which can offer its bindings, or a property's, which takes none and sets each object's own value through the handle, one transaction per edit and a drag's steps as Interactive changes, so a Blueprint default's change reaches the instances that kept the old one; every edit weighs each container on its own, its window included | `SoundContainerEditor/Public/SSoundContainerWidgets.h`, `SoundContainerEditSource.h` |
| The model behind the editors, over a container view (`FContainerView`): the container, its rules, its path and the callbacks that answer its bindings; the knob specs and their clamping, formatting and parsing; arc mapping; lane envelopes; knob reads and writes; the mode switch and entry writes, a new wave scaling its entry's times; and the asset filters, which pass exact SoundWaves only (`IsWaveAsset`, `FindWavesToAdd`, `FindNewWaves`) | `SoundContainerEditor/Public/SoundContainerCardModel.h` |
| What a host registers with the editors: the rules of the container a UStruct holds at a path, which a UStruct derived from it takes too, the default rules of every other container, and the preview the lanes play through | `SoundContainerEditor/Public/SoundContainerEditorHooks.h` |
| A sound container shown whole in a details panel, as a parameter's value or a Blueprint variable, laid out as a host's card is but with no lane: Mode, Playback Mode, Single mode's Sound picker or a selector's Waves, each listing exact SoundWaves, a group per wave, banks of the level, pitch and filters, and Load Behavior; a wave's window, fades and release show only on its lane, which the lane button beside each wave picker opens beside every knob of the wave, and the Loop toggle in either mode, while every object shown names that wave: one window at a time, a child of the panel's window that stays above it, closing when the panel no longer shows the container, the space bar playing and stopping its wave, whose edits apply as the user works; a mode change conforms the entries under the rules registered for the UStruct around it, or the default ones, and a new wave scales its entry's window, fades and release, as on a card | `SoundContainerEditor/Private/SoundContainerCustomization.h` |
| The waveform lane widget, envelope outline (the fade in, level and fade out each a line of its own, so overlapping fades cross), its handles (window bars, and boxes for the fades and the level, each offering a binding button on hover, its chain broken, or linked while the box is bound (`GetBindButtonIcon`)) and their drags, the wave before the start drawn desaturated where a loop plays it, with a desaturated ghost at the level behind the first pass's fade in, the end bar grayed where the container never ends the window there, peak binning, and reimport-aware cache | `SoundContainerEditor/Public/SWaveformLane.h`, `WaveformLaneData.h`, `SoundWaveLaneDataCache.h` |