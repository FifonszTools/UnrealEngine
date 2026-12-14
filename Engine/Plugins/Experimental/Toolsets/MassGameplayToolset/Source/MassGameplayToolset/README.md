---
name: MassGameplayToolset
purpose: 'Editor-only AI-callable toolset for authoring and validating Mass entity configs (config assets and the configs Mass agent components embed: trait add/override/remove, parent chain, trait targets, pre-PIE validation) through the Toolset Registry.'
status: experimental
status_remark: 'plugin is EditorOnly, IsExperimentalVersion=true, EnabledByDefault=false'
---

## Purpose

Exposes one `UToolsetDefinition` subclass, `UMassEntityConfigTools`, whose static `meta=(AICallable)` UFUNCTIONs let an agent build up a `UMassEntityConfigAsset`, or the `FMassEntityConfig` a `UMassAgentComponent` embeds: read own vs. parent-resolved traits, add/override/remove traits, set or clear the parent config, read and set a trait's Valid Target Config, and run a pre-PIE template validation (`ValidateConfig` for the problems, `GetConfigValidationMessages` for every message with its severity). It is a thin, agent-facing wrapper over `FMassEntityConfig` editing; it is not a general Mass authoring API for C++ callers.

## Usage Notes

- The module is consumed by registration, not by linking: `StartupModule` registers `UMassEntityConfigTools` with `UToolsetRegistry`. There is no exported symbol to call and no `Public/` headers; nothing should `#include` from this module.
- Tools deliberately split mutation from persistence. They transact and dirty the package, but trait *property* editing goes through the generic `ObjectTools` and saving/creation through `AssetTools`/`DataAssetTools`. Do not add property setters or save logic here; that duplicates the generic toolsets.
- A resolved/inherited trait is owned by the parent config, not the queried one. `GetCombinedTraits` reports the owner via `FMassConfigTraitRef::OwningConfig`; edits must be saved against that owner, or they are written to the wrong package.
- Argument validation reports failures via `UKismetSystemLibrary::RaiseScriptError` (surfaced to the agent as a tool exception by the registry's exception handler), not by returning error codes or asserting. A null-config call returns an empty result and raises; do not treat the empty result as success.
- `ValidateConfig` and `GetConfigValidationMessages` build the entity template in the editor world once per validation target selected in `UMassGameplaySettings`, merging a problem common to several targets into one entry prefixed with those targets. `GetConfigValidationMessages` attributes a line a trait build logs to the target whose build logged it, through the `FMassEntityConfig::ValidateEntityTemplate` overload that reports each target's build as it starts. `ValidateConfig` is a cheap pre-PIE smoke check: duplicate-element entries are notes (warnings only with `mass.template.DuplicateElementsAsWarnings`), an empty result is not a guarantee, and the structured per-trait detail needs `WITH_MASSENTITY_DEBUG` (the template registry broadcasts it only under `WITH_UNREAL_DEVELOPER_TOOLS && WITH_EDITOR && WITH_EDITORONLY_DATA && WITH_MASSENTITY_DEBUG`, with `GEditor` set). Structural edits (`AddTrait`, `RemoveTrait`, `SetParentConfig`) raise if a PIE session is active - the entity template is cached per config and won't pick up the change until PIE restarts, so the edit is rejected up front rather than silently applied.

## Testing

- One Automation Spec, `Private/Tests/MassEntityConfigToolsTest.cpp`, registered under `AIAssistant.Toolsets.MassGameplayToolset` (EditorContext, `WITH_DEV_AUTOMATION_TESTS`). It drives the static tools directly and asserts the raise-on-bad-argument paths via `FToolCallExceptionHandler`. `Private/Tests/MassEntityConfigToolsRemoveTraitTest.cpp` adds two plain automation tests under the same prefix: `RemoveTrait` missing on an agent component, and undo of a removal on a component and on an asset.
- The `ValidateConfig` template-building specs fail when no editor world is available (they run under EditorContext, where one always exists); the raise paths need no world. Test traits (`UMassConfigToolsTestTraitA/B`) override `BuildTemplate` as empty no-ops because the base is `PURE_VIRTUAL`.
- The PIE-active raise on `AddTrait`/`RemoveTrait`/`SetParentConfig` is untested: `IsPlayingSessionInEditor` depends on private editor session state that a spec can't fake without a real PIE session. Same gap exists for the equivalent guard in `MVVMToolset`.

## Dependencies

- Editor-only by construction: the module Type is `Editor` with `TargetAllowList: ["Editor"]`, gated on `Target.bBuildEditor`. Do not add a runtime code path or a non-editor dependency; a tool that must run in cooked builds belongs in a runtime toolset and uses `AIRuntimeCallable`.
- Depends on the sibling `ToolsetRegistry` plugin for `UToolsetDefinition`, the `AICallable` metadata, and the registry. New AICallable surfaces over other Mass asset types belong in their own toolset module registered the same way, not bolted onto this one.

## Adding new code

- Is the new function an agent-callable operation on a Mass config? Add a `static` `UFUNCTION(meta=(AICallable))` on `UMassEntityConfigTools`, validating every object argument up front via the `...OrRaise` helpers (which call `RaiseScriptError`) so a bad call surfaces as a recoverable tool exception, not a crash.
- Does the operation mutate the asset? Wrap it in an `FScopedTransaction` and `Modify()` the config, matching `SetParentConfig`, so the agent's edit participates in undo and dirties the package.
- Is it trait *property* editing, asset saving, or asset creation? It does not belong here - route the agent to the generic `ObjectTools`/`AssetTools`/`DataAssetTools` toolsets. This module is Mass-config-structure only. The exception is `ValidTargetConfig` (`Get/SetTraitValidTargetConfig`): it is a bitflag enum, and Python cannot read a combination of its flags (such as the default, all net modes) through `get_editor_property`.
- Does it need to run in a cooked/runtime build? Then it is out of scope for this editor-only module.
- All headers live in `Private/`; keep them there. Consumers reach this module through the registry, never through includes.

## Deviations

- No `Public/` or `Internal/` folder; the sole `UCLASS` header sits in `Private/`. Reason: the toolset is reached only via `UToolsetRegistry` reflection at startup, so no header is part of a public link surface.
- `UMassEntityConfigTools` is declared `UCLASS(... Hidden)` and is entirely static methods. Reason: it is a stateless function namespace surfaced to the AI tool layer, never instantiated or shown in editor pickers.

## See also

- `Engine/Plugins/Experimental/ToolsetRegistry/Source/ToolsetRegistry` - defines `UToolsetDefinition`, the `AICallable`/`AIRuntimeCallable` metadata, and the registry this module plugs into.
