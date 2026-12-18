// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Misc/EnumClassFlags.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/BitArray.h"
#include "Containers/UnrealString.h"
#include "Templates/Tuple.h"

namespace TraceServices
{

class FObjectReferenceGraph;
class IAnalysisSession;
class IObjectSnapshot;

/** Whether an object of a snapshot traced with references would be freed, and with what. */
enum class EObjectLiveness : uint8
{
	/** The slot holds no object. */
	None,
	/** In the permanent pool, which garbage collection never frees. */
	Permanent,
	/** Not reachable from any root: the next garbage collection frees it. */
	PendingGC,
	/** Reachable, with no content rule applied. */
	Reachable,
	/** Content, as FObjectContentRule decides. */
	Content,
	/** Reachable only through content, so freed with it. */
	HeldOnlyByContent,
	/** Still reachable without the content. */
	HeldAnyway,

	Count
};

TRACESERVICES_API const TCHAR* LexToString(EObjectLiveness Liveness);

/**
 * Whether liveness, the content rule and what-if apply to a session's snapshots. They model a cooked game, so they don't
 * for an editor capture: an editor keeps RF_Standalone objects and external packages alive, renames packages for Play
 * In Editor, and names spawned actors like placed ones. True when the session doesn't say what built it. Takes the
 * session's read lock, so don't call it while holding its write lock.
 */
TRACESERVICES_API bool IsLivenessSupported(const IAnalysisSession& Session);

/**
 * Actor provenance: the actors an actor spawned or owns point back to it through their Owner or Instigator member. A
 * spawned actor is held by its level, not by its spawner, so reachability alone can't attribute it.
 */
class FObjectOwnerChains
{
public:
	TRACESERVICES_API explicit FObjectOwnerChains(const IObjectSnapshot& Snapshot);

	/** Adds the actors whose Owner or Instigator chain reaches an object of Set, and everything outered to those actors. */
	TRACESERVICES_API void Expand(TBitArray<>& Set) const;

	/** Adds every object outered, directly or not, to an object of Set. */
	TRACESERVICES_API void AddInners(TBitArray<>& Set) const;

	bool IsActor(uint32 ObjectId) const { return ObjectId < uint32(Actors.Num()) && Actors[ObjectId]; }

	/** The actor that spawned or owns ActorId, as its Owner or Instigator member names it, or uint32(-1). */
	TRACESERVICES_API uint32 FindOwner(uint32 ActorId) const;

private:
	TArray<uint32> OuterIds; // per object slot; InvalidId when the slot holds no object or the outer isn't in the snapshot
	TBitArray<> Actors;
	// (Actor, Referenced object) for each reference labelled Owner or Instigator from an actor.
	TArray<TPair<uint32, uint32>> OwnershipReferences;
};

/**
 * Which objects are a project's content, and so would go away without it. A heuristic based on engine conventions:
 * - objects in the project's packages that hold no level;
 * - the project's placed actors: actors directly in a level of a project package whose name has _UAID_ (World
 *   Partition) or no runtime number suffix (in a cooked game, spawned actors get a 9 digit or longer one), except the
 *   level's WorldSettings, level script actor and WorldDataLayers;
 * - objects whose class belongs to the project (Verse objects, actors of the project's classes), wherever they live;
 * - everything outered to these;
 * - optionally, the actors whose Owner or Instigator chain reaches the content (FObjectOwnerChains), as devices own
 *   what they spawn.
 * The world, its levels and the actors the game spawns into them are not content, as a project without content has
 * them too.
 */
class FObjectContentRule
{
public:
	/**
	 * OwnedObjects: per object slot, whether the object's outermost package belongs to the project. OwnerChains, if
	 * given, adds the actors the content spawned or owns.
	 */
	TRACESERVICES_API FObjectContentRule(const IObjectSnapshot& Snapshot, const TBitArray<>& OwnedObjects, const FObjectOwnerChains* OwnerChains);

	/** Whether any object is owned; without that, there is no content to tell apart. */
	bool IsResolved() const { return bIsResolved; }
	/** Per object slot. */
	const TBitArray<>& GetContent() const { return Content; }
	/** Content objects that only the owner chains added. */
	uint32 GetNumAddedByOwnerChains() const { return NumAddedByOwnerChains; }

	/**
	 * Owned objects for package-name prefixes, such as a project's mount point (/<Guid>/ in UEFN). A package is matched by
	 * its source package name where it has one, as Object Insights classifies it, else by its runtime name.
	 */
	TRACESERVICES_API static TBitArray<> MakeOwnedObjectsFromPackagePrefixes(const IObjectSnapshot& Snapshot, TConstArrayView<FString> Prefixes);

private:
	TBitArray<> Content;
	uint32 NumAddedByOwnerChains = 0;
	bool bIsResolved = false;
};

/** Every object's liveness, and per-liveness totals of the objects' exclusive sizes. */
struct FObjectLivenessResult
{
	struct FTotal
	{
		uint32 NumObjects = 0;
		uint64 SystemMemoryBytes = 0;
		uint64 VideoMemoryBytes = 0;
	};

	/** Per object slot. */
	TArray<EObjectLiveness> Liveness;
	FTotal Totals[uint32(EObjectLiveness::Count)];
	bool bHasContentRule = false;

	const FTotal& GetTotal(EObjectLiveness InLiveness) const { return Totals[uint32(InLiveness)]; }

	/** Permanent, PendingGC or Reachable, from the graph's roots. */
	TRACESERVICES_API static FObjectLivenessResult ComputeReachability(const FObjectReferenceGraph& Graph);

	/** Splits the reachable objects into Content, HeldOnlyByContent and HeldAnyway. Does nothing for an unresolved rule. */
	TRACESERVICES_API void ApplyContentRule(const FObjectReferenceGraph& Graph, const FObjectContentRule& Rule);

private:
	void ComputeTotals(const FObjectReferenceGraph& Graph);
};

/** What removing a set of objects would free, as garbage collection would see it in the snapshot. */
struct FObjectWhatIfResult
{
	/** Per object slot: the objects removed (the selection, with what the options add) and the objects freed. */
	TBitArray<> Removed;
	TBitArray<> Freed;
	uint32 NumSelectedObjects = 0;
	uint32 NumRemovedObjects = 0;
	uint32 NumFreedObjects = 0;
	uint64 FreedSystemMemoryBytes = 0;
	uint64 FreedVideoMemoryBytes = 0;
	/** (Object the removed set references, a referencer outside the removed set that keeps it loaded), for up to MaxStillHeld of the objects that stay loaded. */
	TArray<TPair<uint32, uint32>> StillHeld;
	static constexpr int32 MaxStillHeld = 100;
};

/** What ComputeObjectWhatIf removes besides the selected objects. */
enum class EObjectWhatIfFlags : uint8
{
	None = 0,
	/** The objects outered to the selection, as deleting an actor or asset does. */
	IncludeInners = 1 << 0,
	/** The actors the selection spawned or owns (FObjectOwnerChains). */
	IncludeOwned = 1 << 1,
};
ENUM_CLASS_FLAGS(EObjectWhatIfFlags);

/** Removes the selected objects from the graph and reports what is no longer reachable. */
TRACESERVICES_API FObjectWhatIfResult ComputeObjectWhatIf(const FObjectReferenceGraph& Graph, const FObjectOwnerChains& OwnerChains, TConstArrayView<uint32> SelectedObjectIds, EObjectWhatIfFlags Flags);

} // namespace TraceServices
