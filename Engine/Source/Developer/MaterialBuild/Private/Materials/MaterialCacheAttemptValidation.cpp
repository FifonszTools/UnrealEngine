// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MaterialCacheAttemptValidation.h"

#include "MaterialShared.h"
#include "Materials/Material.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "UObject/WeakObjectPtrTemplates.h"

#if WITH_EDITOR
#include "Hash/xxhash.h"
#include "HAL/IConsoleManager.h"
#include "MaterialCachedData.h"
#include "Materials/MaterialEditorBuildData.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialFunctionInterface.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialParameterCollection.h"
#include "UObject/UnrealType.h"

static TAutoConsoleVariable<bool> CVarAsyncCacheValidationRecordReferences(
	TEXT("r.Material.AsyncCacheValidation.RecordReferences"),
	false,
	TEXT("When enabled, a pending material cache attempt also records every function, parameter collection and expression reference it\n")
	TEXT("depends on, so a rejection names the one that changed. Costs a map entry per base material expression; off, a rejection\n")
	TEXT("caused by a reference only reports that one changed."),
	ECVF_Default);

template<typename T>
static void MaterialCacheAttemptHashArray(FXxHash64Builder& Hash, const TArray<T>& Values)
{
	const int32 Num = Values.Num();
	Hash.Update(&Num, sizeof(Num));
	Hash.Update(Values.GetData(), Values.Num() * sizeof(T));
}

static void MaterialCacheAttemptHashObjects(FXxHash64Builder& Hash, const TArray<TObjectPtr<UMaterialFunctionInterface>>& Objects)
{
	const int32 Num = Objects.Num();
	Hash.Update(&Num, sizeof(Num));
	for (const TObjectPtr<UMaterialFunctionInterface>& Object : Objects)
	{
		// The resolved pointer: a TObjectPtr's handle bytes can change when it resolves.
		const UMaterialFunctionInterface* Resolved = Object.Get();
		Hash.Update(&Resolved, sizeof(Resolved));
	}
}

// The parameter hashes cover exactly the fields operator== compares, as plain values: FName comparison index and number,
// so names equal under operator== hash equal and distinct names never collide before the final hash.
static void MaterialCacheAttemptHashName(FXxHash64Builder& Hash, FName Name)
{
	const uint32 Values[2] = { Name.GetComparisonIndex().ToUnstableInt(), static_cast<uint32>(Name.GetNumber()) };
	Hash.Update(Values, sizeof(Values));
}

static void MaterialCacheAttemptHashParameter(FXxHash64Builder& Hash, const FStaticParameterBase& Parameter)
{
	MaterialCacheAttemptHashName(Hash, Parameter.ParameterInfo.Name);
	const uint8 Association = Parameter.ParameterInfo.Association;
	const int32 Index = Parameter.ParameterInfo.Index;
	const bool bOverride = Parameter.bOverride;
	Hash.Update(&Association, sizeof(Association));
	Hash.Update(&Index, sizeof(Index));
	Hash.Update(&bOverride, sizeof(bOverride));
	Hash.Update(&Parameter.ExpressionGUID, sizeof(Parameter.ExpressionGUID));
}

static void MaterialCacheAttemptHashParameter(FXxHash64Builder& Hash, const FStaticSwitchParameter& Parameter)
{
	MaterialCacheAttemptHashParameter(Hash, static_cast<const FStaticParameterBase&>(Parameter));
	const bool bValue = Parameter.Value;
	Hash.Update(&bValue, sizeof(bValue));
}

static void MaterialCacheAttemptHashParameter(FXxHash64Builder& Hash, const FStaticComponentMaskParameter& Parameter)
{
	MaterialCacheAttemptHashParameter(Hash, static_cast<const FStaticParameterBase&>(Parameter));
	const bool Values[4] = { Parameter.R, Parameter.G, Parameter.B, Parameter.A };
	Hash.Update(Values, sizeof(Values));
}

static void MaterialCacheAttemptHashParameter(FXxHash64Builder& Hash, const FStaticTerrainLayerWeightParameter& Parameter)
{
	MaterialCacheAttemptHashName(Hash, Parameter.LayerName);
	Hash.Update(&Parameter.WeightmapIndex, sizeof(Parameter.WeightmapIndex));
}

template<typename T>
static void MaterialCacheAttemptHashParameters(FXxHash64Builder& Hash, const TArray<T>& Parameters)
{
	const int32 Num = Parameters.Num();
	Hash.Update(&Num, sizeof(Num));
	for (const T& Parameter : Parameters)
	{
		MaterialCacheAttemptHashParameter(Hash, Parameter);
	}
}

/** Covers every field FStaticParameterSet::operator== compares. */
static void MaterialCacheAttemptHashStaticParameters(FXxHash64Builder& Hash, const FStaticParameterSet& Parameters)
{
	MaterialCacheAttemptHashParameters(Hash, Parameters.StaticSwitchParameters);
	MaterialCacheAttemptHashParameters(Hash, Parameters.EditorOnly.StaticComponentMaskParameters);
	MaterialCacheAttemptHashParameters(Hash, Parameters.EditorOnly.TerrainLayerWeightParameters);
	const bool bHasMaterialLayers = Parameters.bHasMaterialLayers;
	Hash.Update(&bHasMaterialLayers, sizeof(bHasMaterialLayers));
	if (bHasMaterialLayers)
	{
		MaterialCacheAttemptHashObjects(Hash, Parameters.MaterialLayers.Layers);
		MaterialCacheAttemptHashObjects(Hash, Parameters.MaterialLayers.Blends);
		MaterialCacheAttemptHashArray(Hash, Parameters.EditorOnly.MaterialLayers.LayerStates);
		MaterialCacheAttemptHashArray(Hash, Parameters.EditorOnly.MaterialLayers.LayerLinkStates);
		MaterialCacheAttemptHashArray(Hash, Parameters.EditorOnly.MaterialLayers.DeletedParentLayerGuids);
	}
	MaterialCacheAttemptHashObjects(Hash, Parameters.MaterialLayerPalette.Layers);
	MaterialCacheAttemptHashObjects(Hash, Parameters.MaterialLayerPalette.Blends);
}
template<typename T>
static FString MaterialCacheAttemptDescribe(const TWeakObjectPtr<T>& Object)
{
	return Object.IsValid() ? Object->GetPathName() : FString(TEXT("<none or destroyed>"));
}

/** Names the first entry that differs between two dependency maps: removed, changed (its ValueName), or added. */
template<typename KeyType, typename ValueType>
static bool MaterialCacheAttemptFindMapDifference(const TMap<KeyType, ValueType>& Captured, const TMap<KeyType, ValueType>& Live, const TCHAR* What,
	const TCHAR* ValueName, FString& OutDifference)
{
	for (const TPair<KeyType, ValueType>& Pair : Captured)
	{
		const ValueType* LiveValue = Live.Find(Pair.Key);
		if (!LiveValue)
		{
			OutDifference = FString::Printf(TEXT("%s %s is no longer referenced"), What, *MaterialCacheAttemptDescribe(Pair.Key));
			return true;
		}
		if (!(*LiveValue == Pair.Value))
		{
			OutDifference = FString::Printf(TEXT("%s %s %s changed"), What, *MaterialCacheAttemptDescribe(Pair.Key), ValueName);
			return true;
		}
	}
	for (const TPair<KeyType, ValueType>& Pair : Live)
	{
		if (!Captured.Contains(Pair.Key))
		{
			OutDifference = FString::Printf(TEXT("%s %s is newly referenced"), What, *MaterialCacheAttemptDescribe(Pair.Key));
			return true;
		}
	}
	return false;
}
#endif // WITH_EDITOR

/**
 * The inputs of a cache attempt that its shader map id depends on. Always hashed; the detailed maps are only recorded
 * when the attempt is captured and when a hash mismatch must be explained.
 */
struct FMaterialCacheAttemptValidation::FState
{
	TWeakObjectPtr<UMaterial> BaseMaterial;
	TWeakObjectPtr<UMaterialInterface> Owner;
	FGuid BaseMaterialId;
	uint64 Hash = 0;
	FString CaptureFailure;
	bool bEligible = false;

#if WITH_EDITOR
	struct FAncestor
	{
		TWeakObjectPtr<UMaterialInterface> Object;
		FStaticParameterSet AuthoredStaticParameters;
		uint64 OverridesHash = 0;

		bool operator==(const FAncestor& Other) const
		{
			return Object == Other.Object && OverridesHash == Other.OverridesHash && AuthoredStaticParameters == Other.AuthoredStaticParameters;
		}
	};

	FState(bool bInRecordDetails, bool bInRecordReferences)
		: bRecordDetails(bInRecordDetails)
		, bRecordReferences(bInRecordDetails && bInRecordReferences)
	{
	}

	const bool bRecordDetails;
	// The reference maps below, which only name a difference. The other details are also needed by CheckKey.
	const bool bRecordReferences;
	const FMaterial* Resource = nullptr;
	FGuid ResourceMaterialId;
	bool bHasMaterialSourceDependenciesInKey = false;
	FStaticParameterSet StaticParameters;

	// Hash state: ordered inputs are hashed in sequence, set-like inputs are summed so their order does not matter.
	FXxHash64Builder OrderedHash;
	uint64 UnorderedHash = 0;
	TSet<const UObject*, DefaultKeyFuncs<const UObject*>, TInlineSetAllocator<64>> Visited;
	bool bCapturedMaterialLayers = false;

	// Details, only recorded when bRecordDetails is set; the maps only when bRecordReferences is.
	TArray<FAncestor> Ancestors;
	TMap<TWeakObjectPtr<UMaterialFunctionInterface>, FGuid> Functions;
	TMap<TWeakObjectPtr<UMaterialFunctionInterface>, TWeakObjectPtr<UMaterialFunctionInterface>> FunctionParents;
	TMap<TWeakObjectPtr<UMaterialParameterCollection>, FGuid> Collections;
	TMap<TWeakObjectPtr<UMaterialParameterCollection>, TWeakObjectPtr<UMaterialParameterCollection>> CollectionParents;
	TMap<TWeakObjectPtr<UMaterialExpression>, TWeakObjectPtr<UObject>> ExpressionReferences;
	TSet<FGuid> LiveFunctionIds;
	TSet<FGuid> LiveCollectionIds;
	TArray<FMaterialFunctionInfo> CachedFunctions;
	TArray<FMaterialParameterCollectionInfo> CachedCollections;

	template<typename... TValues>
	void AddUnordered(const TValues&... Values)
	{
		FXxHash64Builder Entry;
		(Entry.Update(&Values, sizeof(Values)), ...);
		UnorderedHash += Entry.Finalize().Hash;
	}

	void AddCollection(UMaterialParameterCollection* Collection, bool bReferencedByLiveGraph)
	{
		if (!Collection)
		{
			return;
		}
		if (bRecordDetails && bReferencedByLiveGraph)
		{
			LiveCollectionIds.Add(Collection->StateId);
		}
		static const FObjectPropertyBase* BaseProperty = FindFProperty<FObjectPropertyBase>(UMaterialParameterCollection::StaticClass(), UMaterialParameterCollection::GetBaseParameterCollectionMemberName());
		TSet<const UMaterialParameterCollection*, DefaultKeyFuncs<const UMaterialParameterCollection*>, TInlineSetAllocator<8>> Chain;
		for (UMaterialParameterCollection* Current = Collection; Current;)
		{
			if (Chain.Contains(Current))
			{
				CaptureFailure = TEXT("parameter collection ancestor chain contains a cycle");
				return;
			}
			Chain.Add(Current);
			bool bAlreadyVisited = false;
			Visited.Add(Current, &bAlreadyVisited);
			if (bAlreadyVisited)
			{
				// Its ancestors are already captured.
				return;
			}
			UMaterialParameterCollection* Parent = BaseProperty ? Cast<UMaterialParameterCollection>(BaseProperty->GetObjectPropertyValue_InContainer(Current)) : nullptr;
			AddUnordered(Current, Current->StateId, Parent);
			if (bRecordReferences)
			{
				Collections.Add(Current, Current->StateId);
				CollectionParents.Add(Current, Parent);
			}
			Current = Parent;
		}
	}

	void AddFunction(UMaterialFunctionInterface* Function, bool bReferencedByLiveGraph)
	{
		if (!Function)
		{
			return;
		}
		if (bRecordDetails && bReferencedByLiveGraph)
		{
			LiveFunctionIds.Add(Function->StateId);
		}
		bool bAlreadyVisited = false;
		Visited.Add(Function, &bAlreadyVisited);
		if (bAlreadyVisited)
		{
			return;
		}
		// Follow the live parent of an instance, not the cached base used by GetExpressions.
		UMaterialFunctionInterface* Parent = nullptr;
		const bool bIsInstance = Function->GetParentFunction(Parent);
		AddUnordered(Function, Function->StateId, Parent);
		if (bRecordReferences)
		{
			Functions.Add(Function, Function->StateId);
			if (bIsInstance)
			{
				FunctionParents.Add(Function, Parent);
			}
		}
		if (bIsInstance)
		{
			AddFunction(Parent, false);
		}
		else
		{
			AddExpressions(Function->GetExpressions(), false);
		}
	}

	void AddLayers(const FMaterialLayersFunctionsRuntimeData& Layers)
	{
		for (UMaterialFunctionInterface* Function : Layers.Layers)
		{
			AddFunction(Function, true);
		}
		for (UMaterialFunctionInterface* Function : Layers.Blends)
		{
			AddFunction(Function, true);
		}
	}

	void AddExpressions(TConstArrayView<TObjectPtr<UMaterialExpression>> Expressions, bool bUseStaticLayers)
	{
		for (UMaterialExpression* Expression : Expressions)
		{
			if (!Expression)
			{
				continue;
			}
			bool bAlreadyVisited = false;
			Visited.Add(Expression, &bAlreadyVisited);
			if (bAlreadyVisited)
			{
				continue;
			}
			UObject* Reference = nullptr;
			const UMaterialExpression::FCacheAttemptDependency Dependency = Expression->GetCacheAttemptDependency();
			if (Dependency.Function)
			{
				Reference = Dependency.Function;
				AddFunction(Dependency.Function, true);
			}
			else if (Dependency.Collection)
			{
				Reference = Dependency.Collection;
				AddCollection(Dependency.Collection, true);
			}
			else if (Dependency.DefaultLayers)
			{
				// Cached expression data keys only the first layers node; more of them are a compile error, not extra dependencies.
				if (!bCapturedMaterialLayers)
				{
					bCapturedMaterialLayers = true;
					const FMaterialLayersFunctionsRuntimeData& LiveLayers = bUseStaticLayers && StaticParameters.bHasMaterialLayers
						? StaticParameters.MaterialLayers
						: *Dependency.DefaultLayers;
					AddLayers(LiveLayers);
				}
			}
			AddUnordered(Expression, Reference);
			if (bRecordReferences)
			{
				ExpressionReferences.Add(Expression, Reference);
			}
		}
	}

	void Capture(const FMaterial& Material)
	{
		Resource = &Material;
		ResourceMaterialId = Material.GetMaterialId();
		bHasMaterialSourceDependenciesInKey = Material.HasMaterialSourceDependenciesInKey();
		UMaterialInterface* MaterialOwner = Material.GetMaterialInterface();
		Owner = MaterialOwner;
		if (!MaterialOwner)
		{
			// Custom FMaterials with no UObject graph keep their existing lifecycle behavior.
			return;
		}

		// The ancestors in order: their authored static parameters and the base property overrides hash of their shader map ids.
		// Base material properties and graph contents are covered by the base material's StateId, like in the shader map id.
		TSet<const UMaterialInterface*, DefaultKeyFuncs<const UMaterialInterface*>, TInlineSetAllocator<8>> Chain;
		for (UMaterialInterface* Current = MaterialOwner; Current;)
		{
			if (Chain.Contains(Current))
			{
				CaptureFailure = TEXT("material parent chain contains a cycle");
				return;
			}
			Chain.Add(Current);
			OrderedHash.Update(&Current, sizeof(Current));
			const UMaterialInstance* Instance = Cast<UMaterialInstance>(Current);
			if (!Instance)
			{
				BaseMaterial = Cast<UMaterial>(Current);
				if (bRecordDetails)
				{
					Ancestors.AddDefaulted_GetRef().Object = Current;
				}
				break;
			}
			// Unlike GetStaticParameterValues, this reads authored overrides even inside an allow-caching scope.
			const FStaticParameterSet& AuthoredStaticParameters = Instance->GetStaticParameters();
			MaterialCacheAttemptHashStaticParameters(OrderedHash, AuthoredStaticParameters);
			const uint64 OverridesHash = Instance->GetMaterial() ? Instance->GetBasePropertyOverridesHash() : 0;
			OrderedHash.Update(&OverridesHash, sizeof(OverridesHash));
			if (bRecordDetails)
			{
				FAncestor& Ancestor = Ancestors.AddDefaulted_GetRef();
				Ancestor.Object = Current;
				Ancestor.AuthoredStaticParameters = AuthoredStaticParameters;
				Ancestor.OverridesHash = OverridesHash;
			}
			Current = Instance->Parent;
		}

		UMaterial* Base = BaseMaterial.Get();
		if (!Base)
		{
			// A parentless instance resolves to a default material; there is no source graph to guard.
			return;
		}
		bEligible = true;
		BaseMaterialId = Base->StateId;
		OrderedHash.Update(&BaseMaterialId, sizeof(BaseMaterialId));
		OrderedHash.Update(&ResourceMaterialId, sizeof(ResourceMaterialId));
		Material.GetStaticParameterSet(StaticParameters);
		MaterialCacheAttemptHashStaticParameters(OrderedHash, StaticParameters);

		// The live graph, and the dependencies of the last translation: they must still describe the live objects.
		const FMaterialCachedExpressionData& CachedData = Material.GetCachedExpressionData();
		// Only the base graph itself: functions are reached through their call nodes and layers through the layers node, which
		// resolves an instance's layer override. GetAllExpressions would also add the default layers an instance replaced.
		AddExpressions(Base->GetPartial<FMaterialBuildData>().GetExpressions(), true);
		for (const FMaterialFunctionInfo& Info : CachedData.FunctionInfos)
		{
			AddFunction(Info.Function, false);
		}
		for (const FMaterialParameterCollectionInfo& Info : CachedData.ParameterCollectionInfos)
		{
			AddCollection(Info.ParameterCollection, false);
		}
		if (bRecordDetails)
		{
			CachedFunctions = CachedData.FunctionInfos;
			CachedCollections = CachedData.ParameterCollectionInfos;
		}
		OrderedHash.Update(&UnorderedHash, sizeof(UnorderedHash));
		Hash = OrderedHash.Finalize().Hash;
	}

	/** Whether the captured inputs are still the ones ShaderMapId was built from. Only needed once, when the attempt begins. */
	void CheckKey(const FMaterialShaderMapId& ShaderMapId)
	{
		if (!bEligible || !CaptureFailure.IsEmpty())
		{
			return;
		}
		if (ResourceMaterialId != ShaderMapId.BaseMaterialId)
		{
			CaptureFailure = TEXT("live resource identity already differs from the captured shader-map key");
			return;
		}
		// Node previews and custom FMaterials can have their own identity and dependency key format.
		// Their live source is still compared, without imposing FMaterialResource's key contract.
		if (!bHasMaterialSourceDependenciesInKey)
		{
			return;
		}
		if (BaseMaterialId != ResourceMaterialId)
		{
			CaptureFailure = TEXT("material resource no longer describes its owner's base material");
			return;
		}
		// Normalize only the parameter portion, exactly as FMaterialResource builds it; never rebuild the full key on a pending resource.
		FStaticParameterSet KeyParameters = StaticParameters;
		if (ShaderMapId.bUsingNewHLSLGenerator)
		{
			BaseMaterial->GetPartial<FMaterialBuildData>().RemoveForcedDynamicStaticSwitches(KeyParameters, Resource->GetShaderPlatform());
		}
		FMaterialShaderMapId ParameterId;
		ParameterId.UpdateFromParameterSet(KeyParameters);
		if (ParameterId.GetStaticSwitchParameters() != ShaderMapId.GetStaticSwitchParameters()
			|| ParameterId.GetStaticComponentMaskParameters() != ShaderMapId.GetStaticComponentMaskParameters()
			|| ParameterId.GetTerrainLayerWeightParameters() != ShaderMapId.GetTerrainLayerWeightParameters()
			|| ParameterId.GetMaterialLayersId() != ShaderMapId.GetMaterialLayersId())
		{
			CaptureFailure = TEXT("live static parameters already differ from the captured shader-map key");
			return;
		}
		if (Ancestors.Num() > 0 && Ancestors[0].OverridesHash != ShaderMapId.BasePropertyOverridesHash)
		{
			CaptureFailure = TEXT("live base property overrides already differ from the captured shader-map key");
			return;
		}
		for (const FGuid& Id : LiveFunctionIds)
		{
			if (!ShaderMapId.ReferencedFunctions.Contains(Id))
			{
				CaptureFailure = TEXT("live graph function is absent from the captured shader-map key");
				return;
			}
		}
		for (const FGuid& Id : LiveCollectionIds)
		{
			if (!ShaderMapId.ReferencedParameterCollections.Contains(Id))
			{
				CaptureFailure = TEXT("live graph parameter collection is absent from the captured shader-map key");
				return;
			}
		}
		// Cached GUIDs are last-compile metadata, not evidence of the current UObject state.
		for (const FMaterialFunctionInfo& Info : CachedFunctions)
		{
			if (!Info.Function || Info.Function->StateId != Info.StateId || !ShaderMapId.ReferencedFunctions.Contains(Info.StateId))
			{
				CaptureFailure = TEXT("live function state already differs from cached shader-map dependencies");
				return;
			}
		}
		for (const FMaterialParameterCollectionInfo& Info : CachedCollections)
		{
			const UMaterialParameterCollection* Collection = Info.ParameterCollection;
			if (!Collection || Collection->StateId != Info.StateId || !ShaderMapId.ReferencedParameterCollections.Contains(Info.StateId))
			{
				CaptureFailure = TEXT("live parameter collection state already differs from cached shader-map dependencies");
				return;
			}
		}
	}

	/** Names the first difference from Live, with the object that changed. Returns false when the recorded details are equal. */
	bool FindDifference(const FState& Live, FString& OutDifference) const
	{
		if (!Live.bEligible || BaseMaterial != Live.BaseMaterial)
		{
			OutDifference = FString::Printf(TEXT("base material changed: %s -> %s"), *MaterialCacheAttemptDescribe(BaseMaterial), *MaterialCacheAttemptDescribe(Live.BaseMaterial));
			return true;
		}
		if (BaseMaterialId != Live.BaseMaterialId)
		{
			OutDifference = FString::Printf(TEXT("base material %s StateId changed"), *MaterialCacheAttemptDescribe(BaseMaterial));
			return true;
		}
		if (ResourceMaterialId != Live.ResourceMaterialId)
		{
			OutDifference = TEXT("material resource key identity changed");
			return true;
		}
		for (int32 Index = 0; Index < FMath::Max(Ancestors.Num(), Live.Ancestors.Num()); ++Index)
		{
			const FAncestor* Captured = Ancestors.IsValidIndex(Index) ? &Ancestors[Index] : nullptr;
			const FAncestor* Current = Live.Ancestors.IsValidIndex(Index) ? &Live.Ancestors[Index] : nullptr;
			if (!Captured || !Current || Captured->Object != Current->Object)
			{
				OutDifference = FString::Printf(TEXT("material parent chain changed at depth %d: %s -> %s"), Index,
					Captured ? *MaterialCacheAttemptDescribe(Captured->Object) : TEXT("<none>"), Current ? *MaterialCacheAttemptDescribe(Current->Object) : TEXT("<none>"));
				return true;
			}
			if (Captured->AuthoredStaticParameters != Current->AuthoredStaticParameters)
			{
				OutDifference = FString::Printf(TEXT("authored static parameters of %s changed"), *MaterialCacheAttemptDescribe(Captured->Object));
				return true;
			}
			if (Captured->OverridesHash != Current->OverridesHash)
			{
				OutDifference = FString::Printf(TEXT("base property overrides of %s changed"), *MaterialCacheAttemptDescribe(Captured->Object));
				return true;
			}
		}
		if (StaticParameters != Live.StaticParameters)
		{
			OutDifference = TEXT("material static parameters changed");
			return true;
		}
		if (!bRecordReferences)
		{
			OutDifference = TEXT("a referenced function, parameter collection or expression changed (set r.Material.AsyncCacheValidation.RecordReferences to name it)");
			return true;
		}
		return MaterialCacheAttemptFindMapDifference(Functions, Live.Functions, TEXT("material function"), TEXT("StateId"), OutDifference)
			|| MaterialCacheAttemptFindMapDifference(FunctionParents, Live.FunctionParents, TEXT("material function instance"), TEXT("parent"), OutDifference)
			|| MaterialCacheAttemptFindMapDifference(Collections, Live.Collections, TEXT("parameter collection"), TEXT("StateId"), OutDifference)
			|| MaterialCacheAttemptFindMapDifference(CollectionParents, Live.CollectionParents, TEXT("parameter collection"), TEXT("base collection"), OutDifference)
			|| MaterialCacheAttemptFindMapDifference(ExpressionReferences, Live.ExpressionReferences, TEXT("expression"), TEXT("referenced function or collection"), OutDifference);
	}
#endif // WITH_EDITOR
};

FMaterialCacheAttemptValidation::FMaterialCacheAttemptValidation(const FMaterial& Material, const FMaterialShaderMapId& ShaderMapId)
#if WITH_EDITOR
	: State(MakeUnique<FState>(true, CVarAsyncCacheValidationRecordReferences.GetValueOnAnyThread()))
#else
	: State(MakeUnique<FState>())
#endif
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FMaterialCacheAttemptValidation::Capture);
#if WITH_EDITOR
	if (!ShaderMapId.IsCookedId())
	{
		State->Capture(Material);
		State->CheckKey(ShaderMapId);
	}
#endif
}

FMaterialCacheAttemptValidation::~FMaterialCacheAttemptValidation() = default;

bool FMaterialCacheAttemptValidation::IsValid(const FMaterial& Material, FString& OutReason) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FMaterialCacheAttemptValidation::IsValid);
	OutReason.Reset();
#if WITH_EDITOR
	if (!State->CaptureFailure.IsEmpty())
	{
		OutReason = State->CaptureFailure;
		return false;
	}
	if (!State->bEligible)
	{
		return true;
	}
	if (State->Resource != &Material || !State->Owner.IsValid() || State->Owner.Get() != Material.GetMaterialInterface())
	{
		OutReason = TEXT("material resource or owner identity changed");
		return false;
	}

	// The common case: the inputs hash as captured.
	FState Live(false, false);
	Live.Capture(Material);
	if (!Live.CaptureFailure.IsEmpty())
	{
		OutReason = Live.CaptureFailure;
		return false;
	}
	if (Live.bEligible && Live.Hash == State->Hash)
	{
		return true;
	}

	// Every input is hashed once, so the hash only differs with the details; they name the difference.
	FState LiveDetails(true, true);
	LiveDetails.Capture(Material);
	if (State->FindDifference(LiveDetails, OutReason))
	{
		return false;
	}
#endif
	return true;
}

UMaterialInterface* FMaterialCacheAttemptValidation::GetOwner() const
{
	return State->Owner.Get();
}

UMaterial* FMaterialCacheAttemptValidation::GetBaseMaterial() const
{
	return State->BaseMaterial.Get();
}

const FGuid& FMaterialCacheAttemptValidation::GetBaseMaterialStateId() const
{
	return State->BaseMaterialId;
}
