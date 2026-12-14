---
name: sequencer-import-export
description: "Use this skill for FBX import/export of Sequencer animation, exporting Sequencer animation to AnimSequence assets, and querying AnimSequence <-> LevelSequence links."
---

## Sequencer Import / Export

Tool names below are Provider.Method; arguments are camelCase in JSON (read
the schema for exact parameter names).
Restricted editors (e.g. UEFN) do not offer FBX export (ExportLevelSequenceFBX,
and the Control Rig FBX export), since it writes an arbitrary disk path. FBX
import, AnimSequence export and link lookup stay available. Respect method and
asset policy refusals.

### FBX [SequencerToolsFunctionLibrary]

ExportLevelSequenceFBX(params) exports the animation on the selected bindings.
params is FSequencerExportFBXParams: world, sequence, rootSequence, bindings,
tracks, overrideOptions (an FBX export option object), fBXFileName
(the FBXFileName property keeps its capitals after the first letter). Only
animation is exported, not new objects. Read the native schema for option types.

ImportLevelSequenceFBX(world, sequence, bindings, importFBXSettings,
importFilename, actorContext) imports onto existing bindings; it does not
create new ones. Property mapping comes from project settings.
importFBXSettings is a MovieSceneUserImportFBXSettings object (defaults work
for typical use). Pass actorContext (a LevelSequenceActor) when the import must
resolve bindings against that actor. Camera import can reuse an existing bound
camera even when camera creation is enabled; verify actor count and binding
identity to detect unintended duplicate cameras. The file must be readable, and
the sequence and bindings must be permitted by the editor's asset policy.

The DCC frame rate must match the sequence display rate or timing distorts.
Inspect the resulting keys after import.

### Control Rig FBX [ControlRigSequencerEditorLibrary]

ExportFBXFromControlRigSection(sequence, section, exportFBXControlRigSettings)
writes the Control Rig section's animation (only the selected controls when the
track has a selection). The settings object is
MovieSceneUserExportFBXControlRigSettings with exportFileName; leave bASCII
false (binary) unless ASCII is required.

ImportFBXToControlRigTrack(world, inSequence, inTrack, inSection,
selectedControlRigNames, importFBXControlRigSettings, importFilename) imports
onto a Control Rig track; inSection may be null to use the track's section to
key. The settings object is MovieSceneUserImportFBXControlRigSettings;
selectedControlRigNames is used when bImportOntoSelectedControls is true.

Find the track and section with ControlRigSequencerEditorLibrary.FindControlRigTracks
(see the Control Rig skill). Control Rig FBX uses these tools, NOT the
binding-targeted ExportLevelSequenceFBX / ImportLevelSequenceFBX.

### AnimSequence export

SequencerToolsFunctionLibrary.ExportAnimSequence(world, sequence, animSequence,
exportOptions, binding, bCreateLink) bakes Sequencer animation into the
AnimSequence; bCreateLink=true also links it for auto-update, false only bakes.

Preconditions (the call fails on violation):
- animSequence has a non-null Skeleton, matching the bound skeletal mesh's
  Skeleton (a mismatch produces empty motion).
- The sequence has a bounded, non-empty playback range, unless exportOptions
  uses a custom time range.
- binding.sequence == sequence (no cross-sequence bindings).

LinkAnimSequence(sequence, animSequence, exportOptions, binding) links an
existing AnimSequence so future Sequencer edits auto-update it; it configures
later updates without performing the initial bake.

ImportAnimSequenceTransforms(transformTrack, animSequence, startFrame) keys an
AnimSequence's root bone animation on a new additive section of a Transform
track, first key at startFrame (the Transform track's Import Anim Sequence menu),
and returns the section.

You cannot create a blank AnimSequence from MCP. Populate one by either:
- AssetToolset.Duplicate an existing AnimSequence on the right Skeleton, then
  ExportAnimSequence over it (the standard path), or
- importing an FBX through the editor importer to produce the AnimSequence
  first, then exporting over it.

### Link lookup

GetAnimSequenceLinkFromLevelSequence(levelSequence) returns the link object
whose properties identify the AnimSequences baked from this cinematic.
GetLevelSequenceLinkFromAnimSequence(animSequence) returns the link object
identifying the source sequence. A null link means no link was found; it does
not indicate a failed bake.

Verify the baked skeleton, sampled keys, duration, reciprocal links, and
idempotence of repeated linking. Await evaluation
(LevelSequenceEditorSubsystem.WaitForEvaluationAsync) before any subsequent
pose inspection.

### Rendering - out of scope

Movie Render Queue / Graph is not wrapped here. Use the Sequencer toolbar
Render button or unreal.MoviePipelineQueueSubsystem /
MoviePipelineExecutorBase directly.

### GOTCHAS

1. FBX import is animation-only; bindings must exist.
2. UE display rate must match DCC fps or timing distorts.
3. Control Rig FBX uses ImportFBXToControlRigTrack / ExportFBXFromControlRigSection.
4. EDL and Final Cut Pro XML have no direct import or export call. Export
   happens only as a by-product of a render: the Movie Render Queue "Final Cut
   Pro XML" output setting (MoviePipelineFCPXMLExporter, DataSource
   SequenceData), or the deprecated unreal.SequencerTools.render_movie with an
   AutomatedLevelSequenceCapture whose bWriteEditDecisionList or
   bWriteFinalCutProXML is set. EDL import has no scripted path.
5. ExportAnimSequence with bCreateLink=true bakes AND links; false just bakes.
