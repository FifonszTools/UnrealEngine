// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TraceServices/Model/ObjectContentRule.h"

#include "Containers/Map.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/CString.h"
#include "TraceServices/Model/AnalysisSession.h"
#include "TraceServices/Model/Diagnostics.h"
#include "TraceServices/Model/ObjectProvider.h"
#include "TraceServices/Model/ObjectReferenceGraph.h"

namespace TraceServices
{

namespace ObjectContentRulePrivate
{

constexpr uint32 InvalidId = uint32(-1);
// Outer chains and super chains deeper than this are treated as broken.
constexpr int32 MaxChainDepth = 128;

bool IsValidObject(TConstArrayView<FObjectInfo> Objects, uint32 Id)
{
	return Id < uint32(Objects.Num()) && Objects[Id].Id == Id;
}

/** Whether the class is BaseClassName or derives from it, following the traced super structs. */
bool IsClassA(TConstArrayView<FObjectInfo> Objects, uint32 ClassId, const TCHAR* BaseClassName)
{
	int32 Depth = 0;
	for (uint32 Current = ClassId; IsValidObject(Objects, Current) && Depth < MaxChainDepth; Current = Objects[Current].SuperId, ++Depth)
	{
		if (Objects[Current].Name && FCString::Strcmp(Objects[Current].Name, BaseClassName) == 0)
		{
			return true;
		}
	}
	return false;
}

/** Caches IsClassA per class, as most objects share a few classes. */
class FClassTest
{
public:
	FClassTest(TConstArrayView<FObjectInfo> InObjects, const TCHAR* InBaseClassName)
		: Objects(InObjects)
		, BaseClassName(InBaseClassName)
	{
	}

	bool operator()(uint32 ClassId)
	{
		if (const bool* Found = Results.Find(ClassId))
		{
			return *Found;
		}
		return Results.Add(ClassId, IsClassA(Objects, ClassId, BaseClassName));
	}

private:
	TConstArrayView<FObjectInfo> Objects;
	const TCHAR* BaseClassName;
	TMap<uint32, bool> Results;
};

uint32 GetOutermost(TConstArrayView<FObjectInfo> Objects, uint32 Id)
{
	uint32 Current = Id;
	for (int32 Depth = 0; Depth < MaxChainDepth; ++Depth)
	{
		const uint32 Outer = Objects[Current].OuterId;
		if (!IsValidObject(Objects, Outer))
		{
			break;
		}
		Current = Outer;
	}
	return Current;
}

/**
 * In a cooked game, spawned objects get a large unique runtime number as their name suffix (fast-path names, e.g.
 * FortPlayerPawn_2147481203); placed ones don't. Builds with editor-only data don't use fast-path names.
 */
bool HasRuntimeNameSuffix(const TCHAR* Name)
{
	const TCHAR* Underscore = Name ? FCString::Strrchr(Name, TEXT('_')) : nullptr;
	if (!Underscore)
	{
		return false;
	}
	int32 NumDigits = 0;
	for (const TCHAR* Char = Underscore + 1; *Char; ++Char)
	{
		if (!FChar::IsDigit(*Char))
		{
			return false;
		}
		++NumDigits;
	}
	return NumDigits >= 9;
}

} // namespace ObjectContentRulePrivate

////////////////////////////////////////////////////////////////////////////////////////////////////

const TCHAR* LexToString(EObjectLiveness Liveness)
{
	switch (Liveness)
	{
	case EObjectLiveness::None: return TEXT("None");
	case EObjectLiveness::Permanent: return TEXT("Permanent");
	case EObjectLiveness::PendingGC: return TEXT("PendingGC");
	case EObjectLiveness::Reachable: return TEXT("Reachable");
	case EObjectLiveness::Content: return TEXT("Content");
	case EObjectLiveness::HeldOnlyByContent: return TEXT("HeldOnlyByContent");
	case EObjectLiveness::HeldAnyway: return TEXT("HeldAnyway");
	default: return TEXT("Unknown");
	}
}

bool IsLivenessSupported(const IAnalysisSession& Session)
{
	FAnalysisSessionReadScope SessionReadScope(Session);
	const IDiagnosticsProvider* DiagnosticsProvider = ReadDiagnosticsProvider(Session);
	return !DiagnosticsProvider || !DiagnosticsProvider->IsSessionInfoAvailable() || DiagnosticsProvider->GetSessionInfo().TargetType != EBuildTargetType::Editor;
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// FObjectOwnerChains
////////////////////////////////////////////////////////////////////////////////////////////////////

FObjectOwnerChains::FObjectOwnerChains(const IObjectSnapshot& Snapshot)
{
	using namespace ObjectContentRulePrivate;

	const TConstArrayView<FObjectInfo> Objects = Snapshot.GetObjectsArray();
	const uint32 NumObjects = uint32(Objects.Num());
	OuterIds.Init(InvalidId, NumObjects);
	Actors.Init(false, NumObjects);

	FClassTest IsActorClass(Objects, TEXT("Actor"));
	for (uint32 Id = 0; Id < NumObjects; ++Id)
	{
		if (!IsValidObject(Objects, Id))
		{
			continue;
		}
		const uint32 OuterId = Objects[Id].OuterId;
		OuterIds[Id] = IsValidObject(Objects, OuterId) ? OuterId : InvalidId;
		Actors[Id] = IsActorClass(Objects[Id].ClassId);
	}

	TArray<uint16> OwnershipLabels;
	const uint32 NumLabels = Snapshot.GetReferencesSummary().NumLabels;
	for (uint32 LabelId = 1; LabelId <= NumLabels && LabelId <= MAX_uint16; ++LabelId)
	{
		const TCHAR* Name = Snapshot.GetReferenceLabel(uint16(LabelId));
		if (Name && (FCString::Strcmp(Name, TEXT("Owner")) == 0 || FCString::Strcmp(Name, TEXT("Instigator")) == 0))
		{
			OwnershipLabels.Add(uint16(LabelId));
		}
	}
	if (OwnershipLabels.IsEmpty())
	{
		return;
	}

	for (const FObjectReferenceInfo& Reference : Snapshot.GetReferencesArray())
	{
		if (Reference.ReferencerId < NumObjects && Actors[Reference.ReferencerId] && Reference.ObjectId < NumObjects && OwnershipLabels.Contains(Reference.LabelId))
		{
			OwnershipReferences.Emplace(Reference.ReferencerId, Reference.ObjectId);
		}
	}
}

void FObjectOwnerChains::Expand(TBitArray<>& Set) const
{
	check(Set.Num() >= OuterIds.Num());

	// Each pass adds one more link of the chains; chains are a few actors long.
	TBitArray<> Added(false, Set.Num());
	bool bAddedAny = false;
	for (bool bChanged = true; bChanged;)
	{
		bChanged = false;
		for (const TPair<uint32, uint32>& Reference : OwnershipReferences)
		{
			if (!Set[Reference.Key] && Set[Reference.Value])
			{
				Set[Reference.Key] = true;
				Added[Reference.Key] = true;
				bChanged = true;
				bAddedAny = true;
			}
		}
	}
	if (bAddedAny)
	{
		AddInners(Added);
		Set.CombineWithBitwiseOR(Added, EBitwiseOperatorFlags::MaintainSize);
	}
}

uint32 FObjectOwnerChains::FindOwner(uint32 ActorId) const
{
	for (const TPair<uint32, uint32>& Reference : OwnershipReferences)
	{
		if (Reference.Key == ActorId && IsActor(Reference.Value))
		{
			return Reference.Value;
		}
	}
	return ObjectContentRulePrivate::InvalidId;
}

void FObjectOwnerChains::AddInners(TBitArray<>& Set) const
{
	using namespace ObjectContentRulePrivate;
	check(Set.Num() >= OuterIds.Num());

	const uint32 NumObjects = uint32(OuterIds.Num());
	for (uint32 Id = 0; Id < NumObjects; ++Id)
	{
		if (Set[Id])
		{
			continue;
		}
		int32 Depth = 0;
		for (uint32 Outer = OuterIds[Id]; Outer != InvalidId && Depth < MaxChainDepth; Outer = OuterIds[Outer], ++Depth)
		{
			if (Set[Outer])
			{
				Set[Id] = true;
				break;
			}
		}
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// FObjectContentRule
////////////////////////////////////////////////////////////////////////////////////////////////////

FObjectContentRule::FObjectContentRule(const IObjectSnapshot& Snapshot, const TBitArray<>& OwnedObjects, const FObjectOwnerChains* OwnerChains)
{
	using namespace ObjectContentRulePrivate;

	const TConstArrayView<FObjectInfo> Objects = Snapshot.GetObjectsArray();
	const uint32 NumObjects = uint32(Objects.Num());
	Content.Init(false, NumObjects);
	if (uint32(OwnedObjects.Num()) < NumObjects || OwnedObjects.Find(true) == INDEX_NONE)
	{
		return;
	}
	bIsResolved = true;

	FClassTest IsLevelClass(Objects, TEXT("Level"));
	FClassTest IsActorClass(Objects, TEXT("Actor"));
	FClassTest IsWorldSettingsClass(Objects, TEXT("WorldSettings"));
	FClassTest IsLevelScriptActorClass(Objects, TEXT("LevelScriptActor"));
	FClassTest IsWorldDataLayersClass(Objects, TEXT("WorldDataLayers"));

	TBitArray<> LevelPackages(false, NumObjects);
	for (uint32 Id = 0; Id < NumObjects; ++Id)
	{
		if (IsValidObject(Objects, Id) && IsLevelClass(Objects[Id].ClassId))
		{
			LevelPackages[GetOutermost(Objects, Id)] = true;
		}
	}

	const auto IsContentRoot = [&](uint32 Id)
	{
		const FObjectInfo& Object = Objects[Id];
		if (IsValidObject(Objects, Object.ClassId) && OwnedObjects[Object.ClassId])
		{
			return true;
		}
		if (!OwnedObjects[Id])
		{
			return false;
		}
		if (!LevelPackages[GetOutermost(Objects, Id)])
		{
			return true;
		}
		// In a level package, only placed actors directly in a level are content.
		if (!IsActorClass(Object.ClassId) || !IsValidObject(Objects, Object.OuterId) || !IsLevelClass(Objects[Object.OuterId].ClassId))
		{
			return false;
		}
		if (Object.Name && FCString::Strstr(Object.Name, TEXT("_UAID_")))
		{
			return true;
		}
		const bool bIsLevelInfrastructure = IsWorldSettingsClass(Object.ClassId) || IsLevelScriptActorClass(Object.ClassId) || IsWorldDataLayersClass(Object.ClassId);
		return !bIsLevelInfrastructure && !HasRuntimeNameSuffix(Object.Name);
	};

	// Content passes down the outer chain, so outers are resolved before their inners.
	TArray<int8> State; // -1 unresolved, 0 not content, 1 content
	State.Init(-1, NumObjects);
	TArray<uint32> Stack;
	for (uint32 Id = 0; Id < NumObjects; ++Id)
	{
		if (!IsValidObject(Objects, Id) || State[Id] >= 0)
		{
			continue;
		}
		Stack.Reset();
		for (uint32 Current = Id; IsValidObject(Objects, Current) && State[Current] < 0 && Stack.Num() < MaxChainDepth; Current = Objects[Current].OuterId)
		{
			Stack.Add(Current);
		}
		while (!Stack.IsEmpty())
		{
			const uint32 Current = Stack.Pop(EAllowShrinking::No);
			const uint32 Outer = Objects[Current].OuterId;
			const bool bIsContent = (IsValidObject(Objects, Outer) && State[Outer] > 0) || IsContentRoot(Current);
			State[Current] = bIsContent ? 1 : 0;
			Content[Current] = bIsContent;
		}
	}

	if (OwnerChains)
	{
		const uint32 NumBeforeOwnerChains = uint32(Content.CountSetBits());
		OwnerChains->Expand(Content);
		NumAddedByOwnerChains = uint32(Content.CountSetBits()) - NumBeforeOwnerChains;
	}
}

TBitArray<> FObjectContentRule::MakeOwnedObjectsFromPackagePrefixes(const IObjectSnapshot& Snapshot, TConstArrayView<FString> Prefixes)
{
	using namespace ObjectContentRulePrivate;

	const TConstArrayView<FObjectInfo> Objects = Snapshot.GetObjectsArray();
	const uint32 NumObjects = uint32(Objects.Num());
	TBitArray<> Owned(false, NumObjects);
	for (uint32 Id = 0; Id < NumObjects; ++Id)
	{
		if (!IsValidObject(Objects, Id))
		{
			continue;
		}
		const FObjectInfo& Package = Objects[GetOutermost(Objects, Id)];
		const TCHAR* PackageName = Package.SourcePackageName ? Package.SourcePackageName : Package.Name;
		if (!PackageName)
		{
			continue;
		}
		for (const FString& Prefix : Prefixes)
		{
			if (!Prefix.IsEmpty() && FCString::Strncmp(PackageName, *Prefix, Prefix.Len()) == 0)
			{
				Owned[Id] = true;
				break;
			}
		}
	}
	return Owned;
}

////////////////////////////////////////////////////////////////////////////////////////////////////
// FObjectLivenessResult
////////////////////////////////////////////////////////////////////////////////////////////////////

FObjectLivenessResult FObjectLivenessResult::ComputeReachability(const FObjectReferenceGraph& Graph)
{
	TBitArray<> Reachable;
	Graph.ComputeReachable(Reachable);

	FObjectLivenessResult Result;
	const uint32 NumObjects = Graph.GetNumObjectNodes();
	Result.Liveness.Init(EObjectLiveness::None, NumObjects);
	for (uint32 Id = 0; Id < NumObjects; ++Id)
	{
		if (!Graph.IsObject(Id))
		{
			continue;
		}
		if (Graph.IsPermanent(Id))
		{
			Result.Liveness[Id] = EObjectLiveness::Permanent;
		}
		else
		{
			Result.Liveness[Id] = Reachable[Id] ? EObjectLiveness::Reachable : EObjectLiveness::PendingGC;
		}
	}
	Result.ComputeTotals(Graph);
	return Result;
}

void FObjectLivenessResult::ApplyContentRule(const FObjectReferenceGraph& Graph, const FObjectContentRule& Rule)
{
	if (!Rule.IsResolved())
	{
		return;
	}

	const TBitArray<>& Content = Rule.GetContent();
	TBitArray<> Excluded(false, Graph.GetNumNodes());
	for (TConstSetBitIterator<> It(Content); It; ++It)
	{
		if (uint32(It.GetIndex()) < Graph.GetNumNodes())
		{
			Excluded[It.GetIndex()] = true;
		}
	}
	TBitArray<> ReachableWithoutContent;
	Graph.ComputeReachable(ReachableWithoutContent, &Excluded);

	const uint32 NumObjects = uint32(FMath::Min(Liveness.Num(), Content.Num()));
	for (uint32 Id = 0; Id < NumObjects; ++Id)
	{
		if (Liveness[Id] != EObjectLiveness::Reachable)
		{
			continue;
		}
		if (Content[Id])
		{
			Liveness[Id] = EObjectLiveness::Content;
		}
		else
		{
			Liveness[Id] = ReachableWithoutContent[Id] ? EObjectLiveness::HeldAnyway : EObjectLiveness::HeldOnlyByContent;
		}
	}
	bHasContentRule = true;
	ComputeTotals(Graph);
}

FObjectWhatIfResult ComputeObjectWhatIf(const FObjectReferenceGraph& Graph, const FObjectOwnerChains& OwnerChains, TConstArrayView<uint32> SelectedObjectIds, EObjectWhatIfFlags Flags)
{
	FObjectWhatIfResult Result;
	const uint32 NumObjects = Graph.GetNumObjectNodes();
	Result.Removed.Init(false, int32(Graph.GetNumNodes()));
	for (const uint32 ObjectId : SelectedObjectIds)
	{
		if (Graph.IsInGraph(ObjectId) && ObjectId < NumObjects && !Result.Removed[ObjectId])
		{
			Result.Removed[ObjectId] = true;
			++Result.NumSelectedObjects;
		}
	}
	if (EnumHasAnyFlags(Flags, EObjectWhatIfFlags::IncludeInners))
	{
		OwnerChains.AddInners(Result.Removed);
	}
	if (EnumHasAnyFlags(Flags, EObjectWhatIfFlags::IncludeOwned))
	{
		OwnerChains.Expand(Result.Removed);
	}
	Result.NumRemovedObjects = uint32(Result.Removed.CountSetBits());

	TBitArray<> Before;
	Graph.ComputeReachable(Before);
	TBitArray<> After;
	Graph.ComputeReachable(After, &Result.Removed);

	Result.Freed.Init(false, int32(NumObjects));
	for (uint32 ObjectId = 0; ObjectId < NumObjects; ++ObjectId)
	{
		if (Before[ObjectId] && !After[ObjectId])
		{
			Result.Freed[ObjectId] = true;
			++Result.NumFreedObjects;
			Result.FreedSystemMemoryBytes += Graph.GetSystemMemoryBytes(ObjectId);
			Result.FreedVideoMemoryBytes += Graph.GetVideoMemoryBytes(ObjectId);
		}
	}

	// What the removed objects use that stays loaded, such as an asset other actors share, and what keeps it.
	TBitArray<> Reported(false, int32(NumObjects));
	TArray<FObjectReferenceGraph::FLink> Links;
	TArray<FObjectReferenceGraph::FLink> Referencers;
	for (TConstSetBitIterator<> It(Result.Removed); It && Result.StillHeld.Num() < FObjectWhatIfResult::MaxStillHeld; ++It)
	{
		Graph.GetReferences(uint32(It.GetIndex()), Links);
		for (const FObjectReferenceGraph::FLink& Link : Links)
		{
			const uint32 Target = Link.NodeId;
			if (Link.LabelId == FObjectReferenceGraph::ClassLabel || Link.LabelId == FObjectReferenceGraph::OuterLabel
				|| Target >= NumObjects || Reported[Target] || !After[Target] || Result.Removed[Target])
			{
				continue;
			}
			Reported[Target] = true;
			Graph.GetReferencers(Target, Referencers);
			const FObjectReferenceGraph::FLink* Holder = Referencers.FindByPredicate([&After, &Result](const FObjectReferenceGraph::FLink& Referencer)
				{
					return After[Referencer.NodeId] && !Result.Removed[Referencer.NodeId] && Referencer.LabelId != FObjectReferenceGraph::OuterLabel;
				});
			Result.StillHeld.Emplace(Target, Holder ? Holder->NodeId : FObjectReferenceGraph::InvalidNode);
			if (Result.StillHeld.Num() >= FObjectWhatIfResult::MaxStillHeld)
			{
				break;
			}
		}
	}
	return Result;
}

void FObjectLivenessResult::ComputeTotals(const FObjectReferenceGraph& Graph)
{
	for (FTotal& Total : Totals)
	{
		Total = FTotal();
	}
	for (int32 Id = 0; Id < Liveness.Num(); ++Id)
	{
		if (Liveness[Id] == EObjectLiveness::None)
		{
			continue;
		}
		FTotal& Total = Totals[uint32(Liveness[Id])];
		++Total.NumObjects;
		Total.SystemMemoryBytes += Graph.GetSystemMemoryBytes(uint32(Id));
		Total.VideoMemoryBytes += Graph.GetVideoMemoryBytes(uint32(Id));
	}
}

} // namespace TraceServices
