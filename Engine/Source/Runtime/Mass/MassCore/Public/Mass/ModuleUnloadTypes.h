// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Set.h"
#include "HAL/Platform.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectKey.h"

class UClass;
class UScriptStruct;

namespace UE::Mass
{

class FModuleElementLedger;
struct FModuleUnloadContext;

/**
 * Stages of a module-unload sweep, executed in declaration order. Stages are global barriers: every registered
 * participant completes stage N before any participant starts stage N+1. Within a single stage the invocation
 * order is unspecified and no participant may depend on another participant's same-stage completion; anything
 * order-sensitive belongs in a later stage.
 */
enum class EModuleUnloadStage : uint8
{
	/**
	 * Validation point before any state is touched; runs on the game thread before any participant mutates
	 * anything. The phase coordinator defers the staged event here while a phase is in flight, and each entity manager
	 * while it cannot mutate synchronously or is flushing commands.
	 */
	SafePoint,
	/**
	 * Per-entity and per-archetype instance data of the dying types gets purged while the types are still valid.
	 * FMassEntityManager participates here (see MigrateEntitiesOffUnloadingTypes): entities are migrated to
	 * archetypes stripped of the dying element types, the dying types' shared-fragment values and sparse pools are
	 * destroyed, and dying compositions leave the archetype lookup.
	 * Obligations on any participant of this stage: the purge must raise no notifications for the dying types themselves
	 * (discharged by the observer manager's manifest pass, which clears their observed bits before any stage runs),
	 * and must not assume notification quiescence at broadcast time.
	 * The SafePoint deferrals cover only the conditions their participants check.
	 * A quarantined index's classification bits deliberately stay set: they are the revival gate's record of what
	 * the index meant, and clearing them would let a reload rebind the index across categories unchallenged.
	 */
	InstanceData,
	/** Registration-level state (processor lists, phase configs, observer pipelines) gets swept. */
	ProcessorSweep,
	/** Process-global type bookkeeping gets invalidated, only after all participants completed the earlier stages. */
	TypeInvalidation,

	MAX
};

/** A manifest participant's answer: whether it swept its state during the broadcast or parked the manifest. */
enum class EModuleUnloadDisposition : uint8
{
	/** The participant mutated everything it needed to; it holds no reference to the manifest. */
	Applied,
	/**
	 * The participant retained the manifest and will apply it at its own safe point. Before returning this it
	 * must already have mutated every piece of state its readers key on - only state nothing can reach through a
	 * reader may wait. GC-visible references are the exception, bounded by the PreGarbageCollect deadline.
	 */
	Parked
};

/** Why a parked-work deadline is being broadcast. */
enum class EModuleUnloadDeadline : uint8
{
	/** A garbage collection is about to run; parked work holding GC-visible references must apply now. */
	PreGarbageCollect,
	/** The ledger is retiring and is about to forget who parked; apply now or log the loss. */
	LedgerRetiring
};

/**
 * The durable product of a module-unload broadcast: the identities that died, keyed to stay meaningful after the
 * objects are destroyed (TObjectKey compares by index and serial, so a key never aliases a later object reusing
 * the index).
 *
 * Manifests record facts - which identities died - never consequences derived from participant state.
 * Application must be idempotent and order-independent: the same manifest may be applied more than once, and
 * parked manifests may be unioned before applying. Bitset indices derived from these keys are valid for
 * bit-clearing only, never for index-to-type resolution.
 */
struct FModuleUnloadManifest
{
	/**
	 * Names of the unloaded packages. An unseen package contributes only here: on an all-unseen broadcast the
	 * dead-key sets are empty and this is the sole removal key.
	 */
	TSet<FName> UnloadedPackageNames;

	/** Mass element structs (fragments, tags, chunk/shared/const-shared fragments) defined by the unloaded packages. */
	TSet<TObjectKey<const UScriptStruct>> DeadElementStructs;

	/** FMassSystem-derived subsystem wrapper structs defined by the unloaded packages. */
	TSet<TObjectKey<const UScriptStruct>> DeadSystemStructs;

	/** UMassProcessor subclasses defined by the unloaded packages. */
	TSet<TObjectKey<const UClass>> DeadProcessorClasses;

	/**
	 * Tracked base classes and their subclasses defined by the unloaded packages (see RegisterTrackedBaseClass).
	 * A subclass that is also a UMassProcessor is surfaced through DeadProcessorClasses instead.
	 */
	TSet<TObjectKey<const UClass>> DeadExtensionClasses;

	/** Same contract as FModuleUnloadContext::bAffectedSetsComplete, whose doc is the owner. */
	bool bAffectedSetsComplete = false;

	/** Monotonic per-ledger-instance identifier of the unload event this manifest describes, for diagnostics. */
	uint64 EventSerial = 0;

	/**
	 * @return whether the given class died with this event. The dead-key sets are the primary answer; the
	 * package-name backstop keeps the conservative path correct. Null-tolerant, returning false. Participants
	 * test identities they hold, never resolve manifest keys; the backstop reads the package from the live
	 * object, so a registry keyed by bare TObjectKeys must key its removals on the dead-key sets alone.
	 */
	MASSCORE_API bool IsAffected(const UClass* Class) const;

	/** UScriptStruct counterpart of IsAffected(const UClass*), keyed on both dead-struct sets. */
	MASSCORE_API bool IsAffected(const UScriptStruct* Struct) const;

	/**
	 * Merges InOther into this manifest, for a participant parking across more than one broadcast.
	 * bAffectedSetsComplete survives only if both events were complete; EventSerial becomes the newer of the two.
	 */
	MASSCORE_API void Merge(const FModuleUnloadManifest& InOther);
};

/**
 * Identifies a registered unload participant. Carries the ledger generation it was registered under: a
 * retirement clears every registration and bumps the generation, so a handle surviving a retire/revive cycle
 * stops passing ModuleElementLedger::IsParticipantRegistrationCurrent. IsValid() only distinguishes never-set
 * from set.
 */
struct FModuleUnloadParticipantHandle
{
	bool IsValid() const
	{
		return Id != 0;
	}

	void Reset()
	{
		Id = 0;
		Generation = 0;
	}

private:
	friend class FModuleElementLedger;
	uint64 Id = 0;
	uint32 Generation = 0;
};

/**
 * Identifies a registered load participant. Same generation semantics as FModuleUnloadParticipantHandle: a handle
 * surviving a ledger retire/revive cycle stops passing ModuleElementLedger::IsLoadParticipantRegistrationCurrent.
 */
struct FModuleLoadParticipantHandle
{
	bool IsValid() const
	{
		return Id != 0;
	}

	void Reset()
	{
		Id = 0;
		Generation = 0;
	}

private:
	friend class FModuleElementLedger;
	uint64 Id = 0;
	uint32 Generation = 0;
};

/** Identifies a single raw-callable provenance registration, made via ModuleElementLedger::RegisterCallableProvenance. */
struct FCallableProvenanceHandle
{
	bool IsValid() const
	{
		return Id != 0;
	}

	void Reset()
	{
		Id = 0;
		PackageName = FName();
	}

private:
	friend class FModuleElementLedger;
	uint64 Id = 0;
	FName PackageName;
};

} // namespace UE::Mass
