---
name: ml-deformer
description: "Use when authoring, training, evaluating or saving ML Deformer assets. Covers Neural Morph, Detail Pose, masks, pose generation, cloth caches and legacy Nearest Neighbor workflows."
---

Authoring and training
Check capabilities for the current build and enabled model plugins. Prefer
workflow tools for common sequences and native tools for specialized
operations. Preserve unspecified settings and establish animated bone/curve
inputs before dependent Local groups. Training animation and cache pairs must
be synchronized. Validation can initialize Local masks, so readiness
inspection can change assets.

Neural Morph network settings apply only to their matching Local or Global
mode. Local bone/curve groups and regional bone masks have no effect in Global
mode. Shared inputs and training settings still apply to both. Inactive values
remain stored for future mode changes. Check effective settings after a mode
change rather than assuming every exported value participates in training.
Detail Pose always uses Global mode. Choosing Local mode is unsupported and
must be rejected before saving. Inactive network values can remain stored.
Its synchronized animation/cache frames author the detail poses and generate
additional corrective morphs during training. Runtime pose data is generated,
not an editable pose list. Blend speed affects both blending paths; RBF range
affects only RBF blending.

Inspect warnings and errors, including missing input names, invalid groups and
animation/cache mismatches. Diagnostics identify affected property paths.
Visualization warnings describe preview problems independently of training
readiness. Bone and curve existence follows the editor's mesh and metadata
checks, so a curve missing metadata is not automatically absent from animation.

Reach the model through accessors, such as asset.get_model() or
mld.get_model(asset), never by reading the asset's model property directly.
ML Deformer Framework classes keep many properties private, so prefer the
exposed getters and setters and use get_editor_property only as a fallback.

Runtime input info belongs to the stored payload; editable model inputs belong
to the current authoring configuration. Compare their ordered bones, curves,
mesh counts and model-specific input data before claiming what was trained.
An untrained model can still have input info. Input info alone is not a full
history of training animation/cache datasets, frame ranges or hyperparameters.

Asset training readiness and live component health are separate checks.
Inspect the component's actual binding, trained payload, compatibility, current
LOD, effective weight, tick state and source pose. Component diagnostics do not
execute inference or prove rendered output, so use numerical readback when
verifying deformation. Refresh after changing meshes or PIE sources.

Choose whether cancellation discards new output or keeps usable results before
starting training. Scheduling is not completion. Training can occupy the game
thread, so use the returned progress and cancellation files for external
control while editor dispatch is busy. Verify terminal status, committed
output and the disposition of the prior trained payload. Cancellation alone
does not establish whether a usable model remains.

Save, close asset editors, reload on a later tick and compare settings and
trained state. Reload invalidates earlier object references. Reacquire assets
by path.

Evaluation and compression
Compare models on the same mesh, frames, LOD, animation sampling mode and
weights against synchronized, preferably held-out, ground truth and
zero-weight skinning. Raw animation matches editor preview; compressed
animation matches ordinary runtime playback. Keep that choice consistent.
Verify finite output and complete vertex coverage before interpreting mean,
RMS and maximum error in centimeters.

For lighting, prefer recomputing normals and tangents from the final deformed
surface. Morph normal inclusion can trade lower lighting quality and more
memory for speed. Check material morph-target usage, effective LOD section
recompute settings and skin-cache configuration. A graph declaring tangent
output does not prove geometric recomputation. Inspect its kernels and function
references, then verify fresh finite unit vectors numerically.

Final GPU surface evaluation requires rendering. Training-space CPU deltas
cannot measure GPU morph compression loss. Rebuild compression without neural
training, then compare final GPU output, memory and performance. For older
resources, establish an unchanged-settings rebuild baseline first.

Measure fresh CPU component tick samples after warmup. Report microseconds and
sample count, and distinguish component cost from animation evaluation and GPU
work. Memory figures are estimates in bytes. Release evaluation scenes and
restore preview state. Do not interpret stale preview buffers as fresh
results. For normal/tangent recomputation, verify finite unit vectors, changed
directions and preserved positions.

Masks and generated data
Compare masks numerically with skin influences or vertex attributes, including
hierarchy depth and inversion, and verify persistence. For pose reduction,
record source frames and budgets and compare reference transforms. For
remixing, use reproducible seeds, coherent group permutations and unchanged
ungrouped bones. Detail Pose selection and contribution weights are separate
evidence.

For cloth caches, verify synchronized frame ranges, vertex coverage,
generation settings, normal/debug modes and reload. Legacy neighbor dataset
updates are separate from neural training. Verify mandatory extracted frames
and synchronized cache outputs. Include zero-use neighbors in usage reports
and establish what the reported similarity measure means.

External morph set IDs belong to runtime instances and can change after
reinitialization or PIE restart. Discover sets per mesh and LOD, and distinguish
resource registration from current CPU weights and rendered results. Read
active counts with their actual thresholds without assuming weights stay
between zero and one.

Keep scratch data in a dedicated temporary directory, clean it after
verification and use supported cache lifecycle operations where available.
Preserve requested generated assets. Historical workaround recipes may not
apply to the current API.

For exact Python recipes, read the relevant sections of
Animation/MLDeformer/MLDeformerFramework/Content/Python/ml_deformer_toolset/MLDeformerPythonGuide.md
relative to unreal.Paths.engine_plugins_dir(). Convert that directory to an
absolute path with unreal.Paths.convert_relative_path_to_full() before reading.
The guide ships with the plugin content, so installed builds include it, and
it needs no documentation service.
Search its headings and read only the sections needed for the current operation.
