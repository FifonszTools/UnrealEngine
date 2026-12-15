// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Mass/Requirements.h"
#include "MassArchetypeData.h"
#include "Mass/EntityUtils.h"
#include "Mass/ProcessorDependencySolver.h"
#include "Mass/TypeManager.h"
#include "Mass/EntityManager.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

#if WITH_MASSENTITY_DEBUG
#include "Mass/RequirementAccessDetector.h"
#endif // WITH_MASSENTITY_DEBUG

namespace UE::Mass::Private
{
	template<typename TContainer>
	void ExportRequirements(TConstArrayView<FMassFragmentRequirementDescription> Requirements, TMassExecutionAccess<TContainer>& Out)
	{
		for (const FMassFragmentRequirementDescription& Requirement : Requirements)
		{
			if (Requirement.Presence != EMassFragmentPresence::None)
			{
				check(Requirement.StructType);
				if (Requirement.AccessMode == EMassFragmentAccess::ReadOnly)
				{
					Out.Read.Add(Requirement.StructType);
				}
				else if (Requirement.AccessMode == EMassFragmentAccess::ReadWrite)
				{
					Out.Write.Add(Requirement.StructType);
				}
			}
		}
	}

	template<>
	void ExportRequirements<FMassConstSharedFragmentBitSet>(TConstArrayView<FMassFragmentRequirementDescription> Requirements
		, TMassExecutionAccess<FMassConstSharedFragmentBitSet>& Out)
	{
		for (const FMassFragmentRequirementDescription& Requirement : Requirements)
		{
			if (Requirement.Presence != EMassFragmentPresence::None)
			{
				check(Requirement.StructType);
				if (ensureMsgf(Requirement.AccessMode == EMassFragmentAccess::ReadOnly, TEXT("ReadOnly is the only supported AccessMode for ConstSharedFragments")))
				{
					Out.Read.Add(Requirement.StructType);
				}
			}
		}
	}
} // namespace UE::Mass::Private

//-----------------------------------------------------------------------------
// FMassSubsystemRequirements
//-----------------------------------------------------------------------------
FMassSubsystemRequirements& FMassSubsystemRequirements::AddSubsystemRequirement(UClass* SubsystemClass, const EMassFragmentAccess AccessMode, const TSharedRef<FMassEntityManager>& EntityManager)
{
	check(AccessMode != EMassFragmentAccess::None && AccessMode != EMassFragmentAccess::MAX);
	check(SubsystemClass);

	UE::Mass::FTypeManager& TypeManager = EntityManager->GetTypeManager();
	const UE::Mass::FTypeInfo* TypeInfo = TypeManager.GetTypeInfo(SubsystemClass);
	const UE::Mass::FSystemTypeTraits* SystemTraits = TypeInfo ? TypeInfo->GetAsSystemTraits() : nullptr;
	if (SystemTraits == nullptr)
	{
		// The subsystem has neither a static FMassSystem wrapper nor an auto-registration (it doesn't derive from
		// UMassSubsystemBase). Register it on demand: Make(UClass) leaves SystemStruct null, so the registration's
		// FixUpAndRegisterTraits creates a generic FMassSystem wrapper for it. This keeps the legacy / deferred
		// AddSubsystemRequirement<T>() path working at runtime for any subsystem type (just on the slower dynamic
		// path) - declaring UE_DECLARE_MASS_SUBSYSTEM_WRAPPER for it is still preferred.
		TypeManager.RegisterType(SubsystemClass, UE::Mass::FSystemTypeTraits::Make(SubsystemClass));
		const UE::Mass::FTypeInfo* NewTypeInfo = TypeManager.GetTypeInfo(SubsystemClass);
		SystemTraits = NewTypeInfo ? NewTypeInfo->GetAsSystemTraits() : nullptr;
	}
	checkf(SystemTraits, TEXT("Type information for %s doesn't represent subsystem traits"), *GetNameSafe(SubsystemClass));
	checkf(SystemTraits->SystemStruct, TEXT("Type information for %s missing UE::Mass::FSystem type indication"), *GetNameSafe(SubsystemClass));

	switch (AccessMode)
	{
	case EMassFragmentAccess::ReadOnly:
		RequiredConstSystems.Add(TNotNull<const UScriptStruct*>(SystemTraits->SystemStruct));
		bRequiresGameThreadExecution |= SystemTraits->bGameThreadOnly;
		break;
	case EMassFragmentAccess::ReadWrite:
		RequiredMutableSystems.Add(TNotNull<const UScriptStruct*>(SystemTraits->SystemStruct));
		bRequiresGameThreadExecution |= SystemTraits->bGameThreadOnly;
		break;
	default:
		check(false);
	}

	return *this;
}

PRAGMA_DISABLE_DEPRECATION_WARNINGS
FMassSubsystemRequirements::FMassSubsystemRequirements(const FMassSubsystemRequirements& Other)
	: RequiredConstSystems(Other.RequiredConstSystems)
	, RequiredMutableSystems(Other.RequiredMutableSystems)
	, PendingSubsystemRequirements(Other.PendingSubsystemRequirements)
	, bRequiresGameThreadExecution(Other.bRequiresGameThreadExecution)
{
}

FMassSubsystemRequirements::FMassSubsystemRequirements(FMassSubsystemRequirements&& Other)
	: RequiredConstSystems(MoveTemp(Other.RequiredConstSystems))
	, RequiredMutableSystems(MoveTemp(Other.RequiredMutableSystems))
	, PendingSubsystemRequirements(MoveTemp(Other.PendingSubsystemRequirements))
	, bRequiresGameThreadExecution(Other.bRequiresGameThreadExecution)
{
}

FMassSubsystemRequirements& FMassSubsystemRequirements::operator=(const FMassSubsystemRequirements& Other)
{
	if (this != &Other)
	{
		RequiredConstSystems = Other.RequiredConstSystems;
		RequiredMutableSystems = Other.RequiredMutableSystems;
		PendingSubsystemRequirements = Other.PendingSubsystemRequirements;
		bRequiresGameThreadExecution = Other.bRequiresGameThreadExecution;
	}
	return *this;
}

FMassSubsystemRequirements& FMassSubsystemRequirements::operator=(FMassSubsystemRequirements&& Other)
{
	if (this != &Other)
	{
		RequiredConstSystems = MoveTemp(Other.RequiredConstSystems);
		RequiredMutableSystems = MoveTemp(Other.RequiredMutableSystems);
		PendingSubsystemRequirements = MoveTemp(Other.PendingSubsystemRequirements);
		bRequiresGameThreadExecution = Other.bRequiresGameThreadExecution;
	}
	return *this;
}

FMassSubsystemRequirements& FMassSubsystemRequirements::AddSubsystemRequirement(const TSubclassOf<USubsystem> SubsystemClass, const EMassFragmentAccess AccessMode, const bool bGameThreadOnly)
{
	// Deprecated path without EntityManager - can't look up SystemStruct. Set thread flag only.
	check(AccessMode != EMassFragmentAccess::None && AccessMode != EMassFragmentAccess::MAX);
	bRequiresGameThreadExecution |= bGameThreadOnly;
	return *this;
}
PRAGMA_ENABLE_DEPRECATION_WARNINGS

// Back-compat bridge for the wrapper-less AddSubsystemRequirement<T>() path; scheduled for removal after UE 6.0.
void FMassSubsystemRequirements::ResolveDeferredSystemRequirements(const TSharedRef<FMassEntityManager>& EntityManager)
{
	for (const FPendingSubsystemRequirement& Pending : PendingSubsystemRequirements)
	{
		if (Pending.SubsystemClass)
		{
			AddSubsystemRequirement(Pending.SubsystemClass, Pending.AccessMode, EntityManager);
		}
	}
	PendingSubsystemRequirements.Reset();
}

void FMassSubsystemRequirements::ExportRequirements(FMassExecutionRequirements& OutRequirements) const
{
	OutRequirements.RequiredSubsystems.Read += RequiredConstSystems;
	OutRequirements.RequiredSubsystems.Write += RequiredMutableSystems;
}

void FMassSubsystemRequirements::Reset()
{
	RequiredConstSystems.Reset();
	RequiredMutableSystems.Reset();
	PendingSubsystemRequirements.Reset();
	bRequiresGameThreadExecution = false;
}

// DEPRECATED
bool FMassSubsystemRequirements::IsGameThreadOnlySubsystem(const UClass* SubsystemClass, const TSharedRef<FMassEntityManager>& EntityManager)
{
	return true;
}

//-----------------------------------------------------------------------------
// FMassFragmentRequirements
//-----------------------------------------------------------------------------
FMassFragmentRequirements::FMassFragmentRequirements(const TSharedPtr<FMassEntityManager>& EntityManager)
{
	if (ensure(EntityManager))
	{
		Initialize(EntityManager.ToSharedRef());
	}
}

FMassFragmentRequirements::FMassFragmentRequirements(const TSharedRef<FMassEntityManager>& EntityManager)
{
	Initialize(EntityManager);
}

void FMassFragmentRequirements::Initialize(const TSharedRef<FMassEntityManager>& EntityManager)
{
	UE_CLOGF(CachedEntityManager && (CachedEntityManager != EntityManager), LogMass, Warning
		, "Trying to initialize FMassFragmentRequirements with another entity manager");
	if (bInitialized)
	{
		return;
	}

	CachedEntityManager = EntityManager;
	bInitialized = true;
}

FMassFragmentRequirements& FMassFragmentRequirements::ClearTagRequirements(const FMassTagBitSet& TagsToRemoveBitSet)
{
	RequiredAllTags.Remove(TagsToRemoveBitSet);
	RequiredAnyTags.Remove(TagsToRemoveBitSet);
	RequiredNoneTags.Remove(TagsToRemoveBitSet);
	RequiredOptionalTags.Remove(TagsToRemoveBitSet);

	IncrementChangeCounter();
	return *this;
}

uint32 GetTypeHash(const FMassFragmentRequirements& Instance)
{
	// @todo consider calculating hash only for non-empty elements, or any other optimization
	uint32 Hash = FCrc::MemCrc32(Instance.FragmentRequirements.GetData(), Instance.FragmentRequirements.Num() * sizeof(FMassFragmentRequirementDescription));
	Hash = HashCombine(Hash, FCrc::MemCrc32(Instance.ChunkFragmentRequirements.GetData(), Instance.ChunkFragmentRequirements.Num() * sizeof(FMassFragmentRequirementDescription)));
	Hash = HashCombine(Hash, FCrc::MemCrc32(Instance.ConstSharedFragmentRequirements.GetData(), Instance.ConstSharedFragmentRequirements.Num() * sizeof(FMassFragmentRequirementDescription)));
	Hash = HashCombine(Hash, FCrc::MemCrc32(Instance.SharedFragmentRequirements.GetData(), Instance.SharedFragmentRequirements.Num() * sizeof(FMassFragmentRequirementDescription)));
	Hash = HashCombine(Hash, GetTypeHash(Instance.RequiredAllTags));
	Hash = HashCombine(Hash, GetTypeHash(Instance.RequiredAnyTags));
	Hash = HashCombine(Hash, GetTypeHash(Instance.RequiredNoneTags));
	Hash = HashCombine(Hash, GetTypeHash(Instance.RequiredOptionalTags));
	Hash = HashCombine(Hash, GetTypeHash(Instance.RequiredAllFragments));
	Hash = HashCombine(Hash, GetTypeHash(Instance.RequiredAnyFragments));
	Hash = HashCombine(Hash, GetTypeHash(Instance.RequiredOptionalFragments));
	Hash = HashCombine(Hash, GetTypeHash(Instance.RequiredNoneFragments));
	Hash = HashCombine(Hash, GetTypeHash(Instance.RequiredAllSparseElements));
	Hash = HashCombine(Hash, GetTypeHash(Instance.RequiredAnySparseElements));
	Hash = HashCombine(Hash, GetTypeHash(Instance.RequiredOptionalSparseElements));
	Hash = HashCombine(Hash, GetTypeHash(Instance.RequiredNoneSparseElements));
	Hash = HashCombine(Hash, GetTypeHash(Instance.RequiredAllChunkFragments));
	Hash = HashCombine(Hash, GetTypeHash(Instance.RequiredOptionalChunkFragments));
	Hash = HashCombine(Hash, GetTypeHash(Instance.RequiredNoneChunkFragments));
	Hash = HashCombine(Hash, GetTypeHash(Instance.RequiredAllSharedFragments));
	Hash = HashCombine(Hash, GetTypeHash(Instance.RequiredOptionalSharedFragments));
	Hash = HashCombine(Hash, GetTypeHash(Instance.RequiredNoneSharedFragments));
	Hash = HashCombine(Hash, GetTypeHash(Instance.RequiredAllConstSharedFragments));
	Hash = HashCombine(Hash, GetTypeHash(Instance.RequiredOptionalConstSharedFragments));
	Hash = HashCombine(Hash, GetTypeHash(Instance.RequiredNoneConstSharedFragments));
	return HashCombine(Hash, PointerHash(Instance.CachedEntityManager.Get()));
}

void FMassFragmentRequirements::SortRequirements()
{
	// we're sorting the Requirements the same way ArchetypeData's FragmentConfig is sorted (see FMassArchetypeData::Initialize)
	// so that when we access ArchetypeData.FragmentConfigs in FMassArchetypeData::BindRequirementsWithMapping
	// (via GetFragmentData call) the access is sequential (i.e. not random) and there's a higher chance the memory
	// FragmentConfigs we want to access have already been fetched and are available in processor cache.
	FragmentRequirements.Sort(FScriptStructSortOperator());
	ChunkFragmentRequirements.Sort(FScriptStructSortOperator());
	ConstSharedFragmentRequirements.Sort(FScriptStructSortOperator());
	SharedFragmentRequirements.Sort(FScriptStructSortOperator());
}

bool FMassFragmentRequirements::IsGameThreadOnlySharedFragment(TNotNull<const UScriptStruct*> SharedFragmentType) const
{
	checkf(CachedEntityManager, TEXT("Not having a cached EntityManager at this point is not expected."));

	const UE::Mass::FTypeInfo* TypeInfo = CachedEntityManager->GetTypeManager().GetTypeInfo(SharedFragmentType);
	if (ensureMsgf(TypeInfo, TEXT("Failed to find type information for %s"), *SharedFragmentType->GetName()))
	{
		const UE::Mass::FSharedFragmentTypeTraits* SharedFragmentTraits = TypeInfo->GetAsSharedFragmentTraits();
		if (ensureMsgf(SharedFragmentTraits, TEXT("Type information for %s doesn't represent shared fragment traits"), *SharedFragmentType->GetName()))
		{
			return SharedFragmentTraits->bGameThreadOnly;
		}
	}
	// using `true` as default as the safer one of the options
	// since it's safer to run everything on GT rather than on an arbitrary thread
	return true;
}

FORCEINLINE void FMassFragmentRequirements::CacheProperties() const
{
	if (bPropertiesCached == false)
	{
		bHasPositiveRequirements = !(RequiredAllTags.IsEmpty()
			&& RequiredAnyTags.IsEmpty()
			&& RequiredAllFragments.IsEmpty()
			&& RequiredAnyFragments.IsEmpty()
			&& RequiredAllChunkFragments.IsEmpty()
			&& RequiredAllSharedFragments.IsEmpty()
			&& RequiredAllConstSharedFragments.IsEmpty());

		bHasNegativeRequirements = !(RequiredNoneTags.IsEmpty()
			&& RequiredNoneFragments.IsEmpty()
			&& RequiredNoneChunkFragments.IsEmpty()
			&& RequiredNoneSharedFragments.IsEmpty()
			&& RequiredNoneConstSharedFragments.IsEmpty());

		// note that we're not including RequiredOptionalSparseElements on purpose here
		// as that's just a way to signal that a given sparse element might get accessed
		// and does not affect archetype filtering
		bHasOptionalRequirements = !(RequiredOptionalFragments.IsEmpty()
			&& RequiredOptionalTags.IsEmpty()
			&& RequiredOptionalChunkFragments.IsEmpty()
			&& RequiredOptionalSharedFragments.IsEmpty()
			&& RequiredOptionalConstSharedFragments.IsEmpty());

		bHasSparseRequirements = !(RequiredAllSparseElements.IsEmpty()
			&& RequiredAnySparseElements.IsEmpty()
			&& RequiredNoneSparseElements.IsEmpty());

		bPropertiesCached = true;
	}
}

bool FMassFragmentRequirements::CheckValidity() const
{
	CacheProperties();
	// @todo we need to add more sophisticated testing somewhere to detect contradicting requirements - like having and not having a given tag.
	// note: bHasSparseRequirements not being tested on purpose - sparse-only requirements are not valid
	return bHasPositiveRequirements || bHasNegativeRequirements || bHasOptionalRequirements;
}

bool FMassFragmentRequirements::IsEmpty() const
{
	CacheProperties();
	return !bHasPositiveRequirements && !bHasNegativeRequirements && !bHasOptionalRequirements && !bHasSparseRequirements;
}

bool FMassFragmentRequirements::DoesMatchAnyOptionals(const FMassElementBitSet& ArchetypeCompositionBitSet) const
{
	return bHasOptionalRequirements
		&& ArchetypeCompositionBitSet.HasAny(RequiredOptionalFragments | RequiredOptionalTags | RequiredOptionalChunkFragments | RequiredOptionalSharedFragments | RequiredOptionalConstSharedFragments);
}

uint64 FMassFragmentRequirements::GetCompositionSignature() const
{
	if (bSignatureDirty)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Mass_ComputeRequirementSignature);

		// Only RequiredAll* participates in the signature. Including RequiredAny* would cause
		// false negatives (any-of semantics mean a match needs only one bit from the set, not all),
		// and RequiredNone* is irrelevant to fast-rejection (we prefilter on what must be present).
		// OR-fold is linear - fold(A | B) == fold(A) | fold(B) - so we fold each source bitset
		// separately and OR the 64-bit results, which avoids allocating intermediate merged bitsets.
		CompositionSignature =
			  RequiredAllFragments.ComputeFoldedSignature()
			| RequiredAllTags.ComputeFoldedSignature()
			| RequiredAllChunkFragments.ComputeFoldedSignature()
			| RequiredAllSharedFragments.ComputeFoldedSignature()
			| RequiredAllConstSharedFragments.ComputeFoldedSignature();
		bSignatureDirty = false;
	}
	return CompositionSignature;
}

bool FMassFragmentRequirements::DoesArchetypeMatchRequirements(const FMassArchetypeHandle& ArchetypeHandle) const
{
	check(ArchetypeHandle.IsValid());
	const FMassArchetypeData* Archetype = FMassArchetypeHelper::ArchetypeDataFromHandle(ArchetypeHandle);
	CA_ASSUME(Archetype);

	return DoesArchetypeMatchRequirements(Archetype->GetCompositionBitSet());
}

bool FMassFragmentRequirements::DoesArchetypeMatchRequirements(const FMassElementBitSet& ArchetypeCompositionBitSet) const
{
	CacheProperties();

	const bool bPassNegativeFilter = bHasNegativeRequirements == false
		|| ArchetypeCompositionBitSet.HasNone(RequiredNoneFragments | RequiredNoneTags | RequiredNoneChunkFragments | RequiredNoneSharedFragments | RequiredNoneConstSharedFragments);

	if (bPassNegativeFilter)
	{
		if (bHasPositiveRequirements)
		{
			return ArchetypeCompositionBitSet.HasAll(RequiredAllFragments)
				&& ArchetypeCompositionBitSet.HasAll(RequiredAllTags)
				&& ArchetypeCompositionBitSet.HasAll(RequiredAllChunkFragments | RequiredAllSharedFragments | RequiredAllConstSharedFragments)
				&& ((RequiredAnyFragments.IsEmpty() && RequiredAnyTags.IsEmpty())
					|| ArchetypeCompositionBitSet.HasAny(RequiredAnyFragments | RequiredAnyTags));
		}
		else if (bHasOptionalRequirements)
		{
			return DoesMatchAnyOptionals(ArchetypeCompositionBitSet);
		}
		// else - it's fine, we passed all the filters that have been set up
		return true;
	}
	return false;
}

void FMassFragmentRequirements::ExportRequirements(FMassExecutionRequirements& OutRequirements) const
{
	using UE::Mass::Private::ExportRequirements;
	ExportRequirements<FMassFragmentBitSet>(FragmentRequirements, OutRequirements.Fragments);
	ExportRequirements<FMassChunkFragmentBitSet>(ChunkFragmentRequirements, OutRequirements.ChunkFragments);
	ExportRequirements<FMassSharedFragmentBitSet>(SharedFragmentRequirements, OutRequirements.SharedFragments);
	ExportRequirements<FMassConstSharedFragmentBitSet>(ConstSharedFragmentRequirements, OutRequirements.ConstSharedFragments);

	//indirect fragment access doesn't support EMassFragmentPresence::None so we can just add them directly
	OutRequirements.IndirectFragments.Read += IndirectReadOnlyFragments;
	OutRequirements.IndirectFragments.Write += IndirectReadWriteFragments;

	OutRequirements.RequiredAllTags += RequiredAllTags;
	OutRequirements.RequiredAnyTags += RequiredAnyTags;
	OutRequirements.RequiredNoneTags += RequiredNoneTags;
	// not exporting optional tags by design

	// we treat all sparse elements access as ReadWrite, at the moment.
	OutRequirements.SparseElements.Write += RequiredAllSparseElements;
	OutRequirements.SparseElements.Write += RequiredAnySparseElements;
	OutRequirements.SparseElements.Write += RequiredOptionalSparseElements;
}

void FMassFragmentRequirements::Reset()
{
	FragmentRequirements.Reset();
	ChunkFragmentRequirements.Reset();
	ConstSharedFragmentRequirements.Reset();
	SharedFragmentRequirements.Reset();
	RequiredAllTags.Reset();
	RequiredAnyTags.Reset();
	RequiredNoneTags.Reset();
	RequiredOptionalTags.Reset();
	RequiredAllFragments.Reset();
	RequiredAnyFragments.Reset();
	RequiredOptionalFragments.Reset();
	RequiredNoneFragments.Reset();
	RequiredAllSparseElements.Reset();
	RequiredAnySparseElements.Reset();
	RequiredOptionalSparseElements.Reset();
	RequiredNoneSparseElements.Reset();
	RequiredAllChunkFragments.Reset();
	RequiredOptionalChunkFragments.Reset();
	RequiredNoneChunkFragments.Reset();
	RequiredAllSharedFragments.Reset();
	RequiredOptionalSharedFragments.Reset();
	RequiredNoneSharedFragments.Reset();
	RequiredAllConstSharedFragments.Reset();
	RequiredOptionalConstSharedFragments.Reset();
	RequiredNoneConstSharedFragments.Reset();
	IndirectReadOnlyFragments.Reset();
	IndirectReadWriteFragments.Reset();
	LinkedEntityFragmentRequirements.Reset();

	bRequiresGameThreadExecution = false;
	IncrementalChangesCount = 0;

	bPropertiesCached = false;
	bSignatureDirty = true;
	CompositionSignature = 0;

	// note that we're not resetting bInitialized nor CachedEntityManager, on purpose
	// the point of this function is to just reset the contents while still being able
	// to add elements to it. This "requirements" instance is now "empty" but still valid
}

//-----------------------------------------------------------------------------
// FMassEntityCreationRequirements
//-----------------------------------------------------------------------------
void FMassEntityCreationRequirements::ExportRequirements(FMassExecutionRequirements& Out) const
{
	FMassElementBitSet ElementsBitSet;
	for (const FMassElementBitSet& Composition : Compositions)
	{
		ElementsBitSet += Composition;
	}

	Out.Fragments.Write += ElementsBitSet.Get<FMassFragmentBitSet>();
	Out.ChunkFragments.Write += ElementsBitSet.Get<FMassChunkFragmentBitSet>();
	Out.SharedFragments.Write += ElementsBitSet.Get<FMassSharedFragmentBitSet>();

	// Note: ConstSharedFragments are "read-only" by nature; declaring write on them
	// would be misleading. We still need *archetype-level* exclusivity, which the solver
	// enforces via ValidArchetypes overlap. So no write on const shared here.
	Out.RequiredAllTags += ElementsBitSet.Get<FMassTagBitSet>();

	Out.ResourcesUsedCount = INDEX_NONE; // force recomputation
}

void FMassEntityCreationRequirements::ResolveArchetypes(const FMassEntityManager& EntityManager)
{
	ArchetypeHandles.Reset(Compositions.Num());

	for (const FMassElementBitSet& Composition : Compositions)
	{
		ArchetypeHandles.Add(const_cast<FMassEntityManager&>(EntityManager).CreateArchetype(FMassArchetypeCompositionDescriptor(Composition)));
	}
}
