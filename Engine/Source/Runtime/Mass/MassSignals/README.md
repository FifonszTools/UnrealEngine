---
name: MassSignals
purpose: 'Named, frame-coalesced event signalling to Mass entities: senders raise a named signal at a set of entities; subscribed processors batch-react once per frame.'
status: production
---

## Usage Notes

- Two roles. Producers use `UMassSignalSubsystem`: `SignalEntit(y|ies)` broadcast immediately, `DelaySignal*` fire from the subsystem `Tick` after a delay, and the `*Deferred` variants enqueue onto the Mass command buffer for raising from inside processor execution or off the game thread. Consumers derive `UMassSignalProcessorBase`, call `SubscribeToSignal` per name of interest, and implement `SignalEntities`.
- A raised signal is buffered and handled in the subscribing processor's next `Execute`, not synchronously at the raise site; the processor double-buffers so producers may raise while it is processing.
- `UMassSignalSubsystem` declares `TMassExternalSubsystemTraits::ThreadSafeWrite = false`, which blocks parallelizing processors that raise signals. From a worker thread use the `*Deferred` entry points; the delayed-signal path is guarded by an MT access detector that fires if a sender races the subsystem `Tick`.
- `FMassSignalNameLookup` packs each entity's raised signals into a `uint64`, capping distinct names at `MaxSignalNames = 64` per pass. `UMassSignalProcessorBase::Execute` loops to drain overflow across passes, so this is a per-pass batching limit, not a global cap.
- Signal names are plain `FName`s with no central registry; producer and consumer must agree on the string. A signal raised at an entity whose archetype matches no subscribed processor is silently dropped.

## Testing

`System.Engine.Mass.MassSignals.NameLookup.Flags` covers the `FMassSignalNameLookup` flag accessors, up to a full lookup. `System.Engine.Mass.MassSignals.Deferred` covers a deferred signal raised through a subsystem outside the entity manager's world, and deferred signals dropped because their subsystem is destroyed or not initialized when the command is flushed, and a deferred delayed signal raised by a ticked subsystem of a game world. The double-buffered receive path and the drain of a 64-name overflow across passes are exercised only end-to-end by downstream consumers (notably MassAI behavior/StateTree processors); validate changes against such a consumer.

## Dependencies

- Public dependencies are limited to `Core`, `CoreUObject`, `Engine`, `MassCore`, `MassEntity`. This is a low-level Mass building block consumed widely; a new public dependency is effectively a public-API change. Keep gameplay-layer concepts in consuming modules.
- The editor-only `UnrealEd`/`EditorFramework` private dependencies are not used by any source file in the module. Do not treat them as a sanctioned home for editor-only signal code; that belongs in a sibling editor module.

## Adding new code

- Adding a new way to raise signals? It belongs on `UMassSignalSubsystem`; mirror the existing immediate / `Delay` / `*Deferred` set so callers on the game thread, off-thread, and inside the command buffer are all covered.
- Adding signal-reaction logic? Derive a processor from `UMassSignalProcessorBase` in the consuming module and override `SignalEntities`; this module owns only the dispatch mechanism, not concrete signals.
- Need more than 64 distinct names in one pass? You cannot widen the `uint64` mask casually - the multi-pass drain is the supported mechanism; changing `MaxSignalNames` changes per-entity storage cost for every consumer and the bit-scan in `MassSignalTypes.cpp`.
- Touching the receive path? Preserve the received-signal write-lock and buffer swap so signals raised mid-processing land in the other buffer.

## Deviations

- `UMassSignalProcessorBase` overrides `ShouldAllowQueryBasedPruning` to return false. Reason: pruning a signal processor right after creation can drop signals raised before its queries are seen as matching.
- `UMassSignalSubsystem::Tick` detects an active AutoRTFM transaction and reschedules its work via `AutoRTFM::OnCommit` to run outside the transaction. Reason: delayed-signal dispatch broadcasts to arbitrary subscribers and mutates the delayed-signal list, which is not safe to run speculatively inside a transaction.
