---
name: MassEQS
purpose: "Bridges Unreal's Environment Query System (EQS) to Mass: EQS generators and tests dispatch their work as async requests serviced by Mass processors, returning Mass entities as query items."
status: experimental
status_remark: 'lives in the experimental MassGameplay plugin (IsExperimentalVersion=true, EnabledByDefault=false)'
---

## Purpose

EQS runs synchronously on the game thread and cannot address Mass entity data. This module closes the gap with one async round-trip: a `UMassEnvQueryGenerator`/`UMassEnvQueryTest` node pushes a request into `UMassEQSSubsystem`, returns without blocking, and polls for the result on later query ticks; a paired `UMassEnvQueryProcessorBase` subclass drains the request during Mass execution and submits results. The shipped pair generates entities by radius (`UMassEnvQueryGenerator_MassEntityHandles`) and filters them by Mass tags (`UMassEnvQueryTest_MassEntityTags`); both are templates for licensee-authored pairs.

## Usage Notes

- Every async EQS node is one half of a pair: an `IMassEQSRequestInterface` node and a `UMassEnvQueryProcessorBase` subclass whose constructor sets `CorrespondingRequestClass` to that node's `UClass`. Requests are routed to processors by per-class queue; a node with no matching processor enqueues requests that never drain and cancel on timeout.
- The handshake lives in `IMassEQSRequestInterface::FMassEQSRequestHandler::SendOrReceiveRequest`, called on each query-update tick: the first call pushes the request, later calls try to acquire results or cancel after `MaxRequestTime` (default 5s). EQS sees the node as still-running via `IsCurrentlyRunningAsync` until results land; the handler's destructor cancels any in-flight request.
- Async requests are inert in a non-PIE editor world (`SendOrReceiveRequest` warns and no-ops under `WITH_EDITOR`); these nodes only do work while the game is simulating.
- `UEnvQueryItemType_MassEntityHandle` carries a transform cached at generation time so it satisfies `UEnvQueryItemType_VectorBase`; downstream tests/scoring see that snapshot, not the entity's live position. Use `UMassEQSBlueprintLibrary::GetCurrentEntityPosition` when the live value is needed.
- `UMassEnvQueryProcessorBase` overrides `ShouldAllowQueryBasedPruning` to false so every request-consuming processor stays scheduled and drains `UMassEQSSubsystem` even when zero archetypes match its queries.

## Testing

Automation tests live in `Private/MassEQSScriptAccessTest.cpp` (`System.AI.Mass.EQS.ScriptAccess`) and `MassGameplayTestSuite/Private/MassEQSISMExclusionTests.cpp` (`System.AI.Mass.EQS.Generator.*`). Do not mistake the `Public/Tests/` and `Private/Tests/` folders for test code: they hold EQS *test nodes* (`UMassEnvQueryTest*`), a runtime gameplay feature, not a harness.

## Dependencies

- Depends on both `AIModule` (the EQS node/item base classes) and the Mass stack (`MassEntity`, `MassCore`, `MassCommon`, `MassSignals`). This deliberate coupling is the module's reason to exist; it is the only sanctioned place for EQS<->Mass adapters, and gameplay code wanting Mass-aware EQS should depend here rather than reach across the boundary itself.
- `MassSignals` is pulled in solely for `UMassEQSBlueprintLibrary::SendSignalToEntity`; if that helper moves, the dependency should follow.

## Adding new code

- Adding a new async query? Author the triad: the EQS node (`UMassEnvQueryGenerator`/`UMassEnvQueryTest` subclass implementing `IMassEQSRequestInterface`), a paired request-data and result-data struct (both derive `FMassEQSRequestData`), and a `UMassEnvQueryProcessorBase` subclass wiring `CorrespondingRequestClass`. Follow the `_MassEntityHandles`/`_MassEntityTags` pairs as templates.
- A new item type representing a Mass entity? Derive from `UEnvQueryItemType_VectorBase` (like `UEnvQueryItemType_MassEntityHandle`) and cache the positional data the base needs, since the live entity is not reachable from the EQS item.
- Touching the subsystem's storage? Preserve the access-detector contract: `RequestAccessDetector` guards only growth of the `RequestQueues` array, never per-element access (the `TQueue`s are independently thread-safe), while `ResultAccessDetector` is held in WRITE across per-element mutation of the plain `Results` `TMap` (`Add`/`RemoveAndCopyValue`/`Remove`). The subsystem is declared `ThreadSafeWrite = true` so processors can reach it off the game thread; do not add game-thread-only state that would break that.
- Node/item/type classes are `Public/` (referenced by content and EQS); request-data structs live in the producing node's header. There is no `Internal/` surface.

## Deviations

- `FMassEQSRequestData` and its subclasses are a hand-rolled `static_cast` hierarchy (downcast via `FMassEQSUtils::TryAndEnsureCast`), not `USTRUCT`s or `FInstancedStruct`s. Reason: request payloads are transient C++-only data moved by `TUniquePtr` through a `TQueue`; reflection would add cost and serialization semantics they never use. Each cast's correctness rests on the node/processor class pairing being consistent.

## See also

- `../MassSignals/README.md` - `UMassSignalSubsystem`, used by the one non-query operation this module exposes to Blueprint (`SendSignalToEntity`).
- `Engine/Source/Runtime/AIModule` - owns EQS (`UEnvQueryGenerator`, `UEnvQueryTest`); the synchronous-node contract these nodes fit into.
