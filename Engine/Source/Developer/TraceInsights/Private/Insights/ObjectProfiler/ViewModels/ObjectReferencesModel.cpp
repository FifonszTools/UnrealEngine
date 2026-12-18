// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ObjectReferencesModel.h"

#include "Algo/Sort.h"
#include "Containers/Map.h"
#include "Containers/Ticker.h"
#include "HAL/PlatformTime.h"
#include "Tasks/Task.h"
#include "Internationalization/Text.h"
#include "Math/UnrealMathUtility.h"

// TraceServices
#include "TraceServices/Model/ObjectProvider.h"

// TraceInsights
#include "Insights/ObjectProfiler/IAssetInfoProvider.h"
#include "Insights/ObjectProfiler/ViewModels/ObjectNode.h"

#define LOCTEXT_NAMESPACE "UE::Insights::ObjectProfiler::ObjectReferences"

namespace UE::Insights::ObjectProfiler
{

using TraceServices::EObjectLiveness;
using TraceServices::FObjectReferenceGraph;

TSharedPtr<FObjectReferencesModel> FObjectReferencesModel::Build(const TraceServices::IObjectSnapshot& Snapshot, bool bLivenessSupported)
{
	if (!Snapshot.HasReferences())
	{
		return nullptr;
	}

	const double StartTime = FPlatformTime::Seconds();
	TSharedPtr<FObjectReferencesModel> Model = MakeShared<FObjectReferencesModel>();
	Model->bLivenessSupported = bLivenessSupported;
	Model->Graph = MakeUnique<FObjectReferenceGraph>(Snapshot);
	Model->Graph->ComputeRetainedSizes(Model->RetainedSystemBytes, Model->RetainedVideoBytes, &Model->ImmediateDominators);
	Model->OwnerChains = MakeUnique<TraceServices::FObjectOwnerChains>(Snapshot);
	if (bLivenessSupported)
	{
		Model->Liveness = TraceServices::FObjectLivenessResult::ComputeReachability(*Model->Graph);
	}

	const uint32 NumLabels = Snapshot.GetReferencesSummary().NumLabels;
	Model->LabelNames.SetNum(int32(NumLabels) + 1);
	for (uint32 LabelId = 1; LabelId <= NumLabels && LabelId < FObjectReferenceGraph::ClusterLabel; ++LabelId)
	{
		const TCHAR* Name = Snapshot.GetReferenceLabel(uint16(LabelId));
		Model->LabelNames[int32(LabelId)] = Name ? Name : TEXT("");
	}
	const uint32 NumExternalReferencers = Model->Graph->GetNumNodes() - Model->Graph->GetNumObjectNodes();
	Model->ExternalReferencerNames.SetNum(int32(NumExternalReferencers));
	for (uint32 Index = 0; Index < NumExternalReferencers; ++Index)
	{
		const TCHAR* Name = Snapshot.GetExternalReferencerName(TraceServices::ObjectExternalReferencerIdBit | Index);
		Model->ExternalReferencerNames[int32(Index)] = Name ? Name : TEXT("");
	}

	// Kept from a bounded min-heap: the full sort of every retaining node is too slow to redo on the game thread.
	constexpr int32 MaxTopRetainers = 50;
	const auto IsSmaller = [&Model](uint32 A, uint32 B) { return Model->GetRetainedBytes(A) < Model->GetRetainedBytes(B); };
	for (uint32 Node = 0; Node < Model->Graph->GetNumNodes(); ++Node)
	{
		const uint64 Retained = Model->GetRetainedBytes(Node);
		if (Retained == 0)
		{
			continue;
		}
		if (Model->TopRetainers.Num() < MaxTopRetainers)
		{
			Model->TopRetainers.HeapPush(Node, IsSmaller);
		}
		else if (Retained > Model->GetRetainedBytes(Model->TopRetainers.HeapTop()))
		{
			uint32 Smallest = 0;
			Model->TopRetainers.HeapPop(Smallest, IsSmaller, EAllowShrinking::No);
			Model->TopRetainers.HeapPush(Node, IsSmaller);
		}
	}
	Algo::Sort(Model->TopRetainers, [&IsSmaller](uint32 A, uint32 B) { return IsSmaller(B, A); });

	// Copied for the what-if tasks, which can't read the table's nodes.
	const uint32 NumObjects = Snapshot.GetObjectArrayNum();
	Model->ClassIds.Init(FObjectReferenceGraph::InvalidNode, int32(NumObjects));
	Model->PackageIds.Init(FObjectReferenceGraph::InvalidNode, int32(NumObjects));
	for (uint32 ObjectId = 0; ObjectId < NumObjects; ++ObjectId)
	{
		const TraceServices::FObjectInfo* Object = Snapshot.GetObject(ObjectId);
		if (!Object || Object->Id != ObjectId)
		{
			continue;
		}
		Model->ClassIds[int32(ObjectId)] = Object->ClassId;
		// Matches FObjectNode::GetPackage.
		constexpr int32 MaxOuterChainLength = 64;
		uint32 OuterId = Object->OuterId;
		for (int32 Depth = 0; Depth < MaxOuterChainLength && OuterId < NumObjects; ++Depth)
		{
			const TraceServices::FObjectInfo* Outer = Snapshot.GetObject(OuterId);
			if (!Outer || Outer->Id != OuterId)
			{
				break;
			}
			if (EnumHasAnyFlags(Outer->FlagsEx, TraceServices::EObjectInfoFlags::IsPackage))
			{
				Model->PackageIds[int32(ObjectId)] = OuterId;
				break;
			}
			OuterId = Outer->OuterId;
		}
	}

	Model->BuildSeconds = FPlatformTime::Seconds() - StartTime;
	return Model;
}

void FObjectReferencesModel::ApplyContentRule(const TraceServices::IObjectSnapshot& Snapshot, const TBitArray<>& OwnedObjects)
{
	if (!bLivenessSupported)
	{
		return;
	}
	const double StartTime = FPlatformTime::Seconds();
	const TraceServices::FObjectContentRule ContentRule(Snapshot, OwnedObjects, OwnerChains.Get());
	Liveness.ApplyContentRule(*Graph, ContentRule);
	BuildSeconds += FPlatformTime::Seconds() - StartTime;
}

EObjectLiveness FObjectReferencesModel::GetLiveness(uint32 ObjectId) const
{
	return Liveness.Liveness.IsValidIndex(int32(ObjectId)) ? Liveness.Liveness[ObjectId] : EObjectLiveness::None;
}

uint64 FObjectReferencesModel::GetRetainedBytes(uint32 NodeId) const
{
	return RetainedSystemBytes.IsValidIndex(int32(NodeId)) ? RetainedSystemBytes[NodeId] + RetainedVideoBytes[NodeId] : 0;
}

uint32 FObjectReferencesModel::GetImmediateDominator(uint32 NodeId) const
{
	return ImmediateDominators.IsValidIndex(int32(NodeId)) ? ImmediateDominators[NodeId] : FObjectReferenceGraph::InvalidNode;
}

FString FObjectReferencesModel::GetExternalReferencerName(uint32 NodeId) const
{
	const int32 Index = int32(NodeId) - int32(Graph->GetNumObjectNodes());
	return ExternalReferencerNames.IsValidIndex(Index) ? ExternalReferencerNames[Index] : FString();
}

FString FObjectReferencesModel::GetLabelName(uint16 LabelId) const
{
	switch (LabelId)
	{
	case FObjectReferenceGraph::ClassLabel: return TEXT("Class");
	case FObjectReferenceGraph::OuterLabel: return TEXT("Outer");
	case FObjectReferenceGraph::ClusterLabel: return TEXT("Cluster");
	default: return LabelNames.IsValidIndex(LabelId) ? LabelNames[LabelId] : FString();
	}
}

TraceServices::FObjectWhatIfResult FObjectReferencesModel::ComputeWhatIf(TConstArrayView<uint32> SelectedObjectIds) const
{
	return TraceServices::ComputeObjectWhatIf(*Graph, *OwnerChains, SelectedObjectIds, TraceServices::EObjectWhatIfFlags::IncludeInners | TraceServices::EObjectWhatIfFlags::IncludeOwned);
}

FText GetDefaultLivenessDisplayName(EObjectLiveness Liveness)
{
	switch (Liveness)
	{
	case EObjectLiveness::Permanent: return LOCTEXT("Liveness_Permanent", "Engine startup (never freed)");
	case EObjectLiveness::PendingGC: return LOCTEXT("Liveness_PendingGC", "Pending GC");
	case EObjectLiveness::Reachable: return LOCTEXT("Liveness_Reachable", "Reachable");
	case EObjectLiveness::Content: return LOCTEXT("Liveness_Content", "Owned content");
	case EObjectLiveness::HeldOnlyByContent: return LOCTEXT("Liveness_HeldOnlyByContent", "Freed with owned content");
	case EObjectLiveness::HeldAnyway: return LOCTEXT("Liveness_HeldAnyway", "Still loaded without owned content");
	default: return FText::GetEmpty();
	}
}

FText GetDefaultLivenessDescription(EObjectLiveness Liveness)
{
	switch (Liveness)
	{
	case EObjectLiveness::Permanent: return LOCTEXT("Liveness_Permanent_Desc", "Loaded at engine startup into the permanent pool, which garbage collection never frees.");
	case EObjectLiveness::PendingGC: return LOCTEXT("Liveness_PendingGC_Desc", "Nothing keeps it alive: the next garbage collection frees it.");
	case EObjectLiveness::Reachable: return LOCTEXT("Liveness_Reachable_Desc", "Something keeps it alive. Which project the content belongs to isn't known here, so it isn't split further.");
	case EObjectLiveness::Content: return LOCTEXT("Liveness_Content_Desc", "The project's content: its assets, its placed actors, objects of its classes, and the actors they spawned or own.");
	case EObjectLiveness::HeldOnlyByContent: return LOCTEXT("Liveness_HeldOnlyByContent_Desc", "Only the project's content keeps it loaded: removing that content frees it.");
	case EObjectLiveness::HeldAnyway: return LOCTEXT("Liveness_HeldAnyway_Desc", "Stays loaded without the project's content, because something else keeps it alive.");
	default: return FText::GetEmpty();
	}
}

FText GetLivenessDisplayName(const IAssetInfoProvider* AssetInfoProvider, EObjectLiveness Liveness)
{
	const FText Name = AssetInfoProvider ? AssetInfoProvider->GetLivenessDisplayName(Liveness) : FText::GetEmpty();
	return Name.IsEmpty() ? GetDefaultLivenessDisplayName(Liveness) : Name;
}

FText GetLivenessDescription(const IAssetInfoProvider* AssetInfoProvider, EObjectLiveness Liveness)
{
	const FText Description = AssetInfoProvider ? AssetInfoProvider->GetLivenessDescription(Liveness) : FText::GetEmpty();
	return Description.IsEmpty() ? GetDefaultLivenessDescription(Liveness) : Description;
}

FText GetMaskedExternalReferencerName(const FString& ReferencerName)
{
	// The asset manager names its streamable manager "<path>.StreamableManager".
	if (ReferencerName.EndsWith(TEXT("StreamableManager")))
	{
		return LOCTEXT("AssetStreamingReferencer", "Asset streaming");
	}
	return LOCTEXT("EngineSystemReferencer", "Engine system");
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FText GetUnmaskedClassName(const FObjectNode& Node)
{
	if (Node.IsIdentityMasked())
	{
		return FText::GetEmpty();
	}
	const TSharedPtr<FObjectNode> Class = Node.GetClass();
	return Class.IsValid() && !Class->IsIdentityMasked() ? FText::FromName(Node.GetClassName()) : FText::GetEmpty();
}

bool CanCopyObjectPath(const FObjectNode& Node)
{
	return !Node.IsIdentityMasked();
}

bool ShouldShowReferenceLabel(uint16 LabelId, FStringView Label, const FObjectNode* Referencer)
{
	if (LabelId >= FObjectReferenceGraph::ClusterLabel || Label == TEXTVIEW("Owner") || Label == TEXTVIEW("Instigator")
		|| Label == TEXTVIEW("AddReferencedObjects") || Label == TEXTVIEW("InitialReference") || Label == TEXTVIEW("ClassOuter"))
	{
		return true;
	}
	const TSharedPtr<FObjectNode> Class = Referencer ? Referencer->GetClass() : nullptr;
	return Referencer && !Referencer->IsIdentityMasked() && Class.IsValid() && Class->IsOwnedByCurrentProject();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

FObjectWhatIfAggregation AggregateWhatIf(const TBitArray<>& Freed, TConstArrayView<uint32> ClassIds, TConstArrayView<uint32> PackageIds, TFunctionRef<uint64(uint32 ObjectId)> GetBytes, int32 MaxRows)
{
	TMap<uint32, FObjectWhatIfGroupRow> ByClass;
	TMap<uint32, FObjectWhatIfGroupRow> ByPackage;
	const auto AddTo = [](TMap<uint32, FObjectWhatIfGroupRow>& Rows, uint32 GroupId, uint64 Bytes)
	{
		if (GroupId == FObjectReferenceGraph::InvalidNode)
		{
			return;
		}
		FObjectWhatIfGroupRow& Row = Rows.FindOrAdd(GroupId);
		Row.ObjectId = GroupId;
		++Row.NumObjects;
		Row.Bytes += Bytes;
	};
	for (TConstSetBitIterator<> It(Freed); It; ++It)
	{
		const uint32 ObjectId = uint32(It.GetIndex());
		const uint64 Bytes = GetBytes(ObjectId);
		AddTo(ByClass, ClassIds.IsValidIndex(int32(ObjectId)) ? ClassIds[ObjectId] : FObjectReferenceGraph::InvalidNode, Bytes);
		AddTo(ByPackage, PackageIds.IsValidIndex(int32(ObjectId)) ? PackageIds[ObjectId] : FObjectReferenceGraph::InvalidNode, Bytes);
	}

	const auto TakeTop = [MaxRows](TMap<uint32, FObjectWhatIfGroupRow>& Rows, TArray<FObjectWhatIfGroupRow>& OutTop, int32& OutNumOther)
	{
		Rows.GenerateValueArray(OutTop);
		Algo::Sort(OutTop, [](const FObjectWhatIfGroupRow& A, const FObjectWhatIfGroupRow& B) { return A.Bytes != B.Bytes ? A.Bytes > B.Bytes : A.ObjectId < B.ObjectId; });
		OutNumOther = FMath::Max(OutTop.Num() - MaxRows, 0);
		OutTop.SetNum(FMath::Min(OutTop.Num(), MaxRows));
	};
	FObjectWhatIfAggregation Aggregation;
	TakeTop(ByClass, Aggregation.TopClasses, Aggregation.NumOtherClasses);
	TakeTop(ByPackage, Aggregation.TopPackages, Aggregation.NumOtherPackages);
	return Aggregation;
}

////////////////////////////////////////////////////////////////////////////////////////////////////

bool FObjectWhatIfRunner::FRequest::IsFor(const TSharedPtr<const FObjectReferencesModel>& InModel, const TArray<uint32>& InObjectIds) const
{
	return Model == InModel && ObjectIds == InObjectIds;
}

FObjectWhatIfRunner::FObjectWhatIfRunner(TFunction<void()> InOnResultChanged, FLauncher InLauncher)
	: OnResultChanged(MoveTemp(InOnResultChanged))
	, Launcher(MoveTemp(InLauncher))
{
	if (!Launcher)
	{
		Launcher = [](TSharedRef<const FObjectReferencesModel> Model, TArray<uint32> ObjectIds, TFunction<void(TSharedRef<const FObjectWhatIf>)> OnComplete)
		{
			UE::Tasks::Launch(UE_SOURCE_LOCATION, [Model, ObjectIds = MoveTemp(ObjectIds), OnComplete = MoveTemp(OnComplete)]() mutable
			{
				TSharedRef<FObjectWhatIf> WhatIf = MakeShared<FObjectWhatIf>();
				WhatIf->Result = Model->ComputeWhatIf(ObjectIds);
				const FObjectReferenceGraph& Graph = Model->GetGraph();
				WhatIf->Aggregation = AggregateWhatIf(WhatIf->Result.Freed, Model->GetClassIds(), Model->GetPackageIds(),
					[&Graph](uint32 ObjectId) { return Graph.GetSystemMemoryBytes(ObjectId) + Graph.GetVideoMemoryBytes(ObjectId); }, MaxWhatIfRows);
				WhatIf->SelectedObjectIds = MoveTemp(ObjectIds);
				ExecuteOnGameThread(TEXT("ObjectWhatIfCompleted"), [OnComplete = MoveTemp(OnComplete), WhatIf]()
				{
					OnComplete(WhatIf);
				});
			});
		};
	}
}

void FObjectWhatIfRunner::Request(TSharedPtr<const FObjectReferencesModel> Model, TArray<uint32> ObjectIds)
{
	if (!Model.IsValid() || ObjectIds.IsEmpty())
	{
		Reset();
		return;
	}
	if (Latest.IsSet() && Latest->IsFor(Model, ObjectIds))
	{
		return;
	}

	Latest = FRequest{ MoveTemp(Model), MoveTemp(ObjectIds) };
	bIsLatestApplied = IsApplied(*Latest);
	if (!Running.IsSet() && !bIsLatestApplied)
	{
		Launch(*Latest);
	}
}

void FObjectWhatIfRunner::Reset()
{
	Latest.Reset();
	bIsLatestApplied = false;
	const bool bHadResult = Applied.IsValid();
	Applied.Reset();
	AppliedModel.Reset();
	if (bHadResult && OnResultChanged)
	{
		OnResultChanged();
	}
}

bool FObjectWhatIfRunner::IsComputing() const
{
	return Latest.IsSet() && !bIsLatestApplied;
}

bool FObjectWhatIfRunner::IsApplied(const FRequest& Request) const
{
	return Applied.IsValid() && AppliedModel == Request.Model && Applied->SelectedObjectIds == Request.ObjectIds;
}

void FObjectWhatIfRunner::Launch(const FRequest& Request)
{
	check(!Running.IsSet());
	Running = Request;
	Launcher(Running->Model.ToSharedRef(), Running->ObjectIds, [WeakThis = AsWeak()](TSharedRef<const FObjectWhatIf> Result)
		{
			if (TSharedPtr<FObjectWhatIfRunner> This = WeakThis.Pin())
			{
				This->OnCompleted(MoveTemp(Result));
			}
		});
}

void FObjectWhatIfRunner::OnCompleted(TSharedRef<const FObjectWhatIf> Result)
{
	check(Running.IsSet());
	FRequest Completed = MoveTemp(Running.GetValue());
	Running.Reset();

	if (Latest.IsSet() && Latest->IsFor(Completed))
	{
		Applied = MoveTemp(Result);
		AppliedModel = MoveTemp(Completed.Model);
		bIsLatestApplied = true;
		if (OnResultChanged)
		{
			OnResultChanged();
		}
	}
	else if (Latest.IsSet() && !bIsLatestApplied)
	{
		Launch(*Latest);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights::ObjectProfiler

#undef LOCTEXT_NAMESPACE
