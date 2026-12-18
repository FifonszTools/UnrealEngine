// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/BitArray.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Internationalization/Text.h"
#include "Misc/Optional.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/Tuple.h"
#include "Templates/UniquePtr.h"

// TraceServices
#include "TraceServices/Model/ObjectContentRule.h"
#include "TraceServices/Model/ObjectReferenceGraph.h"

namespace TraceServices
{
	class IObjectSnapshot;
}

namespace UE::Insights::ObjectProfiler
{

class FObjectNode;
class IAssetInfoProvider;

/**
 * A snapshot's runtime references: the reference graph, retained sizes, owner chains and liveness. SObjectTableTreeView
 * builds it while it rebuilds its tree, and only reads it afterwards. It copies what it reports from the snapshot.
 */
class FObjectReferencesModel
{
public:
	/**
	 * Builds the graph, retained sizes, owner chains and reachability. Null when the snapshot has no references.
	 * @param bLivenessSupported From TraceServices::IsLivenessSupported. Without it, every object's liveness is None
	 *        and what-if isn't offered.
	 */
	static TSharedPtr<FObjectReferencesModel> Build(const TraceServices::IObjectSnapshot& Snapshot, bool bLivenessSupported);

	/** Splits liveness by the project's content (TraceServices::FObjectContentRule). Does nothing when nothing is owned. */
	void ApplyContentRule(const TraceServices::IObjectSnapshot& Snapshot, const TBitArray<>& OwnedObjects);

	/** False for an editor capture: liveness, the content rule and what-if model a cooked game. */
	bool IsLivenessSupported() const { return bLivenessSupported; }
	double GetBuildSeconds() const { return BuildSeconds; }
	const TraceServices::FObjectReferenceGraph& GetGraph() const { return *Graph; }
	const TraceServices::FObjectOwnerChains& GetOwnerChains() const { return *OwnerChains; }
	const TraceServices::FObjectLivenessResult& GetLiveness() const { return Liveness; }
	bool HasContentRule() const { return Liveness.bHasContentRule; }

	TraceServices::EObjectLiveness GetLiveness(uint32 ObjectId) const;
	uint64 GetRetainedBytes(uint32 NodeId) const;
	/** The node that alone keeps NodeId alive, or InvalidNode for a root, an unreachable node, or several holders that only the roots dominate. */
	uint32 GetImmediateDominator(uint32 NodeId) const;
	/** An FGCObject's name, as its GetReferencerName traced it. */
	FString GetExternalReferencerName(uint32 NodeId) const;
	/** The member a reference label names, Class, Outer or Cluster for the graph's own edges, or empty when unlabelled. */
	FString GetLabelName(uint16 LabelId) const;

	/** The nodes that retain the most, FGCObjects included, largest first. */
	TConstArrayView<uint32> GetTopRetainers() const { return TopRetainers; }

	/** What removing the selected objects would free, with the objects outered to them and the actors they spawned or own. */
	TraceServices::FObjectWhatIfResult ComputeWhatIf(TConstArrayView<uint32> SelectedObjectIds) const;

	/** Per object slot: the class, and the first package among its outers (a package itself has none); InvalidNode when there is none. */
	TConstArrayView<uint32> GetClassIds() const { return ClassIds; }
	TConstArrayView<uint32> GetPackageIds() const { return PackageIds; }

private:
	double BuildSeconds = 0.0;
	bool bLivenessSupported = true;
	TUniquePtr<TraceServices::FObjectReferenceGraph> Graph;
	TUniquePtr<TraceServices::FObjectOwnerChains> OwnerChains;
	TraceServices::FObjectLivenessResult Liveness;
	TArray<uint64> RetainedSystemBytes;
	TArray<uint64> RetainedVideoBytes;
	TArray<uint32> ImmediateDominators;
	TArray<FString> LabelNames; // by label id
	TArray<FString> ExternalReferencerNames; // by external referencer index
	TArray<uint32> TopRetainers;
	TArray<uint32> ClassIds;
	TArray<uint32> PackageIds;
};

/** A class or package of a what-if's freed objects: its object id, and the objects and bytes freed in it. */
struct FObjectWhatIfGroupRow
{
	uint32 ObjectId = 0;
	uint32 NumObjects = 0;
	uint64 Bytes = 0;
};

/** The rows each What-if list shows before "And N more". */
constexpr int32 MaxWhatIfRows = 10;

/** A what-if's freed objects grouped by class and by package, largest first. */
struct FObjectWhatIfAggregation
{
	TArray<FObjectWhatIfGroupRow> TopClasses;
	TArray<FObjectWhatIfGroupRow> TopPackages;
	/** The classes and packages left out of the top rows. */
	int32 NumOtherClasses = 0;
	int32 NumOtherPackages = 0;
};

/**
 * Groups the freed objects by class and by package, keeping the MaxRows largest of each. Objects with no class or
 * package (FObjectReferenceGraph::InvalidNode) are left out of that grouping.
 */
FObjectWhatIfAggregation AggregateWhatIf(const TBitArray<>& Freed, TConstArrayView<uint32> ClassIds, TConstArrayView<uint32> PackageIds, TFunctionRef<uint64(uint32 ObjectId)> GetBytes, int32 MaxRows);

/** A what-if, with the selection it was computed for. */
struct FObjectWhatIf
{
	TArray<uint32> SelectedObjectIds;
	TraceServices::FObjectWhatIfResult Result;
	FObjectWhatIfAggregation Aggregation;
};

/**
 * Computes what-ifs off the game thread for the latest selection only: one runs at a time, and the newest request waits
 * for it. Results come back on the game thread; a result whose request is no longer the latest is dropped.
 */
class FObjectWhatIfRunner : public TSharedFromThis<FObjectWhatIfRunner>
{
public:
	/** Computes a request and calls OnComplete with the result on the game thread. */
	using FLauncher = TFunction<void(TSharedRef<const FObjectReferencesModel> Model, TArray<uint32> ObjectIds, TFunction<void(TSharedRef<const FObjectWhatIf>)> OnComplete)>;

	/**
	 * @param InOnResultChanged Called on the game thread when the result is applied or cleared.
	 * @param InLauncher Unbound: a task computes the what-if and its aggregation, and hands the result back with ExecuteOnGameThread.
	 */
	explicit FObjectWhatIfRunner(TFunction<void()> InOnResultChanged, FLauncher InLauncher = FLauncher());

	/** Asks for a what-if of the objects. A request equal to the latest is skipped; an empty one, or one without a model, resets. */
	void Request(TSharedPtr<const FObjectReferencesModel> Model, TArray<uint32> ObjectIds);

	/** Clears the result and the wanted request; a running request's result will be dropped unless it is asked for again. */
	void Reset();

	/** The latest result applied, or null. */
	const FObjectWhatIf* GetResult() const { return Applied.Get(); }

	/** Whether the latest request is still being computed. */
	bool IsComputing() const;

private:
	struct FRequest
	{
		TSharedPtr<const FObjectReferencesModel> Model;
		TArray<uint32> ObjectIds;

		bool IsFor(const TSharedPtr<const FObjectReferencesModel>& InModel, const TArray<uint32>& InObjectIds) const;
		bool IsFor(const FRequest& Other) const { return IsFor(Other.Model, Other.ObjectIds); }
	};

	bool IsApplied(const FRequest& Request) const;
	void Launch(const FRequest& Request);
	void OnCompleted(TSharedRef<const FObjectWhatIf> Result);

	TFunction<void()> OnResultChanged;
	FLauncher Launcher;
	/** At most one request computes at a time; it holds its model, so a model compares equal only to itself. */
	TOptional<FRequest> Running;
	/** The request the owner wants now, computing or applied. */
	TOptional<FRequest> Latest;
	/** Cached so the per-frame IsComputing doesn't compare the ids. */
	bool bIsLatestApplied = false;
	TSharedPtr<const FObjectWhatIf> Applied;
	TSharedPtr<const FObjectReferencesModel> AppliedModel;
};

/** The engine's neutral wording for a liveness, used where the asset info provider has none. */
FText GetDefaultLivenessDisplayName(TraceServices::EObjectLiveness Liveness);
FText GetDefaultLivenessDescription(TraceServices::EObjectLiveness Liveness);

/** The asset info provider's wording for a liveness, or the engine's where it has none (or there is no provider). */
FText GetLivenessDisplayName(const IAssetInfoProvider* AssetInfoProvider, TraceServices::EObjectLiveness Liveness);
FText GetLivenessDescription(const IAssetInfoProvider* AssetInfoProvider, TraceServices::EObjectLiveness Liveness);

/** Masked FGCObject names for creators: engine-generic holders keep a neutral name, the others read "Engine system". */
FText GetMaskedExternalReferencerName(const FString& ReferencerName);

/** The object's class name, or empty when the object or its class is masked. */
FText GetUnmaskedClassName(const FObjectNode& Node);

/** Whether the object's path may be copied: masked objects' paths would name what the table hides. */
bool CanCopyObjectPath(const FObjectNode& Node);

/**
 * Whether a reference label may be shown while masking: labels that name no member, and the engine members every creator
 * knows (Owner, Instigator), always; other members only for an unmasked referencer of the project's own class.
 * @param Referencer The object holding the reference; null for an FGCObject.
 */
bool ShouldShowReferenceLabel(uint16 LabelId, FStringView Label, const FObjectNode* Referencer);

} // namespace UE::Insights::ObjectProfiler
