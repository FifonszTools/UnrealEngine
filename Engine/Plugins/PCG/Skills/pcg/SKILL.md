---
name: pcg
description: Guide PCG runtime generation setup, validation, performance and debugging, and handle requests to edit generated output.
---

# PCG

PCG runtime generation is currently not supported in UEFN. In UEFN, skip the runtime setup and validation links below.

Preserve the user's intended generation mode. Do not switch an editor-time setup to runtime generation to fit a recipe. If the mode is unclear and affects the task, ask before choosing a workflow.

For editor-time generation, use profiling and inspection techniques where applicable and skip runtime scheduling and generation sources. A runtime graph can also be tested in the editor, so the preview alone does not tell you which mode the user wants.

Identify the target level, graph and execution source, then select the relevant area. One graph can have multiple components, runtime cells and parameter overrides.

- [Runtime generation setup](../pcg-runtime-generation-setup/SKILL.md): inspect the level, identify the intended targets and choose a recipe for a new setup.
- [Runtime generation validation](../pcg-runtime-generation-validation/SKILL.md): validate an existing runtime PCG setup, whether created manually or through these skills; identify issues and recommend configuration fixes.
- [Performance and optimization](../pcg-performance/SKILL.md): profile execution costs and identify repeated work and CPU/GPU transfers.
- [Debug and inspection](../pcg-debug-inspection/SKILL.md): inspect execution data and diagnose unexpected results with targeted queries or log dumps.
- [Manual edits](../pcg-manual-edit/SKILL.md): recognize generated output and make changes to it that survive regeneration. Read this before moving, deleting or editing any PCG-generated actor or instance.

Use the available editor tools and their live schemas. For graph authoring and inspection in Python, start with `unreal.PCGEditorSubsystem`. Keep changes within the requested scope and preserve unrelated assets and graph design. A request to validate a setup does not authorize persistent edits.

Prefer verification in the current editor world and viewport. Runtime generation can be exercised there using editor generation sources; entering Play In Editor (PIE) is not required for initial setup or validation and can be expensive in large projects. Treat PIE as a later step for a specific question that editor checks cannot answer, or when the user requests it. Do not launch PIE just to complete a generic verification checklist. Report the environment actually tested.

For all modifications, follow the project's source-control workflow. Check out edited assets and add new saved assets, including external actor packages, to the task changelist. Preserve unrelated pending changes and leave the result unsubmitted.

These Markdown files are the maintained instructions. The editor exposes them through ListSkills and GetSkills; linked skills can be loaded individually. Read only the sections needed for the task.
