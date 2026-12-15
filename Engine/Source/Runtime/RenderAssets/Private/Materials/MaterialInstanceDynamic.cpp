// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*==============================================================================
	MaterialInstanceDynamic.cpp: MaterialInstanceDynamic implementation.
==============================================================================*/

#include "Materials/MaterialInstanceDynamic.h"
#include "Async/Async.h"
#include "Engine/Texture.h"
#include "HAL/IConsoleManager.h"
#include "MaterialCachedData.h"
#include "Materials/IMaterialHost.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceSupport.h"
#include "Materials/MaterialInterfaceExtension.h"
#include "Materials/MaterialTexturesSamplingCacheRefresh.h"
#include "Misc/App.h"
#include "Misc/RuntimeErrors.h"
#include "Misc/ScopeRWLock.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialInstanceDynamic)

static int32 GMIDRenderProxyCreationMode = static_cast<int32>(UE::MaterialInstance::EMIDRenderProxyCreationMode::ElideWhileRedundant);

namespace UE::MaterialInstance
{
	EMIDRenderProxyCreationMode GetMIDRenderProxyCreationMode()
	{
		return static_cast<EMIDRenderProxyCreationMode>(FMath::Clamp(GMIDRenderProxyCreationMode,
			static_cast<int32>(EMIDRenderProxyCreationMode::Eager),
			static_cast<int32>(EMIDRenderProxyCreationMode::ElideWhileRedundant)));
	}
}

static void OnMIDRenderProxyCreationModeChanged(IConsoleVariable*)
{
	// Hotfix delivery can invoke the sink off the game thread; the sweep mutates render state and the statics
	// below are game-thread-owned, so bounce before touching either. LastAppliedMode is deliberately not updated
	// until the sweep runs, so the re-invocation (which re-reads the CVar) still observes the lowering. A rejected
	// or dropped invocation therefore never disarms the kill switch.
	if (!IsInGameThread())
	{
		AsyncTask(ENamedThreads::GameThread, [] { OnMIDRenderProxyCreationModeChanged(nullptr); });
		return;
	}

	// Lowering the mode must materialize every still proxy-less instance or existing MIDs would keep rendering their parents' values; raising only affects future MIDs.
	static int32 LastAppliedMode = static_cast<int32>(UE::MaterialInstance::EMIDRenderProxyCreationMode::ElideWhileRedundant);
	int32 NewMode = static_cast<int32>(UE::MaterialInstance::GetMIDRenderProxyCreationMode());

	if (NewMode >= LastAppliedMode)
	{
		LastAppliedMode = NewMode;
		return;
	}
	if (!FApp::CanEverRenderOrProduceRenderData())
	{
		// Nothing renders in this process, so elided MIDs have no visual state to repair.
		LastAppliedMode = NewMode;
		return;
	}

	// The recreate context can pump pending work (FlushRenderingCommands drains the game-thread queue without a render thread), so a nested
	// mode change can re-enter here. A nested raise updates LastAppliedMode above; a nested lowering is rejected untouched and picked up by the
	// re-read at the bottom of the loop, so the kill switch is never left partially disarmed.
	static bool bSweepInProgress = false;
	if (bSweepInProgress)
	{
		return;
	}
	TGuardValue<bool> SweepGuard(bSweepInProgress, true);

	do
	{
		LastAppliedMode = NewMode;

		int32 NumMaterialized = 0;
		for (TObjectIterator<UMaterialInstanceDynamic> It; It; ++It)
		{
			UMaterialInstanceDynamic* Instance = *It;
			// A MarkAsGarbage'd parent can be mid-destruction while still referenced; InitResources would read its
			// cached expression data. Skipping is safe: GC nulls the parent reference before the instance renders again.
			if (!Instance->HasAnyFlags(RF_ClassDefaultObject | RF_BeginDestroyed)
				&& Instance->Parent && !Instance->Parent->HasAnyFlags(RF_BeginDestroyed)
				&& !Instance->GetInstanceRenderProxy())
			{
				Instance->InitializeRenderProxy(UMaterialInstance::ERenderProxyInitMode::Immediate);
				++NumMaterialized;
			}
		}

		if (NumMaterialized > 0)
		{
			UE_LOGF(LogMaterial, Log, "r.Material.MIDRenderProxyCreationMode lowered to %d: materialized %d proxy-less material instances, recreating render state.", NewMode, NumMaterialized);
			// Rebuilds cached draws the per-instance flush cannot reach; a no-op before the engine is initialized.
			UE::Materials::GetMaterialHost().OnAllMaterialRenderStateInvalidated();
		}

		NewMode = static_cast<int32>(UE::MaterialInstance::GetMIDRenderProxyCreationMode());
	}
	while (NewMode < LastAppliedMode);
}

static FAutoConsoleVariableRef CVarMIDRenderProxyCreationMode(
	TEXT("r.Material.MIDRenderProxyCreationMode"),
	GMIDRenderProxyCreationMode,
	TEXT("When a MaterialInstanceDynamic allocates its FMaterialInstanceRenderProxy:\n")
	TEXT(" 0: eagerly in PostInitProperties (legacy behavior)\n")
	TEXT(" 1: on the first parameter set\n")
	TEXT(" 2: on the first parameter set whose values are not all equal to the parent's; until then the MID renders ")
	TEXT("through the parent's proxy so draws can merge (default; the elision applies to cooked/runtime only)\n")
	TEXT("Runtime-settable kill switch: lowering the mode materializes all still proxy-less instances and recreates render state; raising it only affects MIDs created afterwards."),
	FConsoleVariableDelegate::CreateStatic(&OnMIDRenderProxyCreationModeChanged),
	ECVF_Default
);

#if !UE_BUILD_SHIPPING
static FAutoConsoleCommand CmdDumpMIDRenderProxyStats(
	TEXT("r.Material.DumpMIDRenderProxyStats"),
	TEXT("Prints how many MaterialInstanceDynamic render proxies the elision is currently saving."),
	FConsoleCommandDelegate::CreateLambda([]
	{
		int32 NumTotal = 0;
		int32 NumMaterialized = 0;
		int32 NumElided = 0;
		int32 NumParentless = 0;
		for (TObjectIterator<UMaterialInstanceDynamic> It; It; ++It)
		{
			const UMaterialInstanceDynamic* Instance = *It;
			if (Instance->HasAnyFlags(RF_ClassDefaultObject))
			{
				continue;
			}
			++NumTotal;
			if (Instance->GetInstanceRenderProxy())
			{
				++NumMaterialized;
			}
			else if (Instance->Parent)
			{
				++NumElided;
			}
			else
			{
				++NumParentless;
			}
		}
		const float ElidedPercent = NumTotal > 0 ? 100.0f * NumElided / NumTotal : 0.0f;
		UE_LOGF(LogMaterial, Display,
			"MID render proxy stats (mode %d): %d MIDs alive, %d materialized, %d elided (%.1f%% saved), %d parentless; ~%.1f KB of FMaterialInstanceRenderProxy avoided (sizeof=%d).",
			static_cast<int32>(UE::MaterialInstance::GetMIDRenderProxyCreationMode()),
			NumTotal, NumMaterialized, NumElided, ElidedPercent, NumParentless,
			NumElided * sizeof(FMaterialInstanceRenderProxy) / 1024.0f,
			static_cast<int32>(sizeof(FMaterialInstanceRenderProxy)));
	})
);
#endif // !UE_BUILD_SHIPPING

UMaterialInstanceDynamic::UMaterialInstanceDynamic(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
}

void FMaterialInstanceCachedData::InitializeForDynamic(const FMaterialLayersFunctions* ParentLayers)
{
	const int32 NumLayers = ParentLayers ? ParentLayers->Layers.Num() : 0;
	ParentLayerIndexRemap.Empty(NumLayers);
	for (int32 LayerIndex = 0; LayerIndex < NumLayers; ++LayerIndex)
	{
		ParentLayerIndexRemap.Add(LayerIndex);
	}
}

void UMaterialInstanceDynamic::UpdateCachedLayerData()
{
	FMaterialLayersFunctions ParentLayers;
	bool bParentHasLayers = false;
	if (Parent)
	{
		bParentHasLayers = Parent->GetMaterialLayers(ParentLayers);
	}

	if (!CachedData)
	{
		CachedData.Reset(new FMaterialInstanceCachedData());
	}
	CachedData->InitializeForDynamic(bParentHasLayers ? &ParentLayers : nullptr);

	if (FMaterialInstanceRenderProxy* LocalRenderProxy = GetInstanceRenderProxy())
	{
		LocalRenderProxy->GameThread_UpdateCachedData(*CachedData);
	}
}

void UMaterialInstanceDynamic::UpdateCachedDataDynamic()
{
	UpdateCachedLayerData();
	CacheTexturesSamplingInfo();

#if WITH_EDITOR
	GetPartial<FMaterialInterfaceExtension>().OnEditorReferencedTexturesChanged();
#endif // WITH_EDITOR
}

#if WITH_EDITOR
void UMaterialInstanceDynamic::UpdateCachedData()
{
	UpdateCachedDataDynamic();
}
#endif // WITH_EDITOR

void UMaterialInstanceDynamic::PostInitProperties()
{
	Super::PostInitProperties();

	if (UE::MaterialInstance::GetMIDRenderProxyCreationMode() == UE::MaterialInstance::EMIDRenderProxyCreationMode::Eager)
	{
		InitializeRenderProxy();
	}
}

void UMaterialInstanceDynamic::InitializeMID(class UMaterialInterface* ParentMaterial)
{
	SetParentInternal(ParentMaterial, false);
	UpdateCachedLayerData();

	if (CanCacheTexturesSamplingInfo())
	{
		/* If there is a parent material we can inherit the cached textures sampling info.
		 * Since MID can modify the textures or sampling information we make a deep copy.
		 *
		 * KNOWN LIMITATION: the deep copy is a snapshot of the parent's cache at MID-init time.
		 * If the parent UMaterial's cache is rebuilt later (e.g. editor-time texture changes that
		 * fire UMaterial::PostEditChangeProperty -> CacheTexturesSamplingInfo), MIDs created before
		 * that point retain the stale snapshot. There is no observer pattern propagating
		 * parent-cache invalidation to dependent MIDs.
		 *
		 * Acceptable today because:
		 *   - At runtime in cooked content, parent textures don't change after PostLoad.
		 *   - In editor sessions, MIDs are typically transient and short-lived; recreating the MID
		 *     picks up the new parent cache.
		 * Long-lived MIDs that need to track parent edits must call CacheTexturesSamplingInfo()
		 * manually after the parent edit. */
		// Copy from the parent SetParentInternal accepted. ParentMaterial can be refused (a dynamic instance is not a valid
		// parent), in which case the instance does not use it and its cache must not be copied.
		// While the parent's shader maps are pending, or done but its derived data not updated yet, its info is still empty, so on the
		// game thread do not copy it either: CacheTexturesSamplingInfo then defers this instance's info until they are done, or
		// computes it if they are. Elsewhere the copy is made: an empty cache copied from a pending parent is stale, see above.
		UE::MaterialInterface::Private::FTexturesSamplingCacheStaleState ParentStaleState;
		const bool bParentPending = ParentMaterial && IsInGameThread() && ParentMaterial->HasPendingShaderMaps();
		const UMaterialInterface* AcceptedParent = (ParentMaterial && Parent == ParentMaterial && !bParentPending) ? ParentMaterial : nullptr;
		if (const TSharedPtr<const FMaterialCachedTexturesSamplingInfo> ParentCachedTexturesSamplingInfo = UE::MaterialInterface::Private::GetCachedTexturesSamplingInfoWithStaleState(AcceptedParent, ParentStaleState))
		{
			// Off the game thread a pending parent can report an uncached empty info with no stale marker; conservatively track the copy as
			// stale while any shader map is pending, so it is rebuilt once the inputs change.
			if (!IsInGameThread() && !ParentStaleState.bStale && AcceptedParent && AcceptedParent->HasPendingShaderMaps())
			{
				ParentStaleState.bStale = true;
			}
			UE::TWriteScopeLock<UMaterialInterface::FCacheRWLock> WriteLock(CachedTexturesSamplingInfoLock);
			CachedTexturesSamplingInfo = MakeShared<FMaterialCachedTexturesSamplingInfo>(*ParentCachedTexturesSamplingInfo);
			// A copy of a cache built while the parent's shader map or textures were compiling is rebuilt like it.
			UE::MaterialInterface::Private::SetCopiedTexturesSamplingCacheStaleState(this, ParentStaleState);
		}
		else
		{
			CacheTexturesSamplingInfo();
		}
	}

#if WITH_EDITOR
	GetPartial<FMaterialInterfaceExtension>().OnEditorReferencedTexturesChanged();
#endif // WITH_EDITOR
}

#if WITH_EDITOR
namespace UE::MaterialInstance
{
static thread_local const FDynamicNameReuseScope* GInnermostDynamicNameReuseScope = nullptr;

FDynamicNameReuseScope::FDynamicNameReuseScope(const UObject& InOwner)
	: Owner(&InOwner)
	, Previous(GInnermostDynamicNameReuseScope)
{
	GInnermostDynamicNameReuseScope = this;
}

FDynamicNameReuseScope::~FDynamicNameReuseScope()
{
	check(GInnermostDynamicNameReuseScope == this);
	GInnermostDynamicNameReuseScope = Previous;
}

bool FDynamicNameReuseScope::IsOpenFor(const UObject& Object)
{
	for (const FDynamicNameReuseScope* Scope = GInnermostDynamicNameReuseScope; Scope; Scope = Scope->Previous)
	{
		if (&Object == Scope->Owner || Object.IsIn(Scope->Owner))
		{
			return true;
		}
	}
	return false;
}
}
#endif

UMaterialInstanceDynamic* UMaterialInstanceDynamic::Create(UMaterialInterface* ParentMaterial, UObject* InOuter, FName Name)
{
	LLM_SCOPE(ELLMTag::MaterialInstance);

	UPackage* TransientPackage = GetTransientPackage();

	UObject* Outer = InOuter ? InOuter : TransientPackage;

	if (Name == NAME_None && ParentMaterial)
	{
		Name = MakeUniqueObjectName(InOuter, UMaterialInstanceDynamic::StaticClass(), FName(FString("MID_") + ParentMaterial->GetName()));
	}

	if (Name != NAME_None)
	{
		UMaterialInstanceDynamic* ExistingMID = FindObjectFast<UMaterialInstanceDynamic>(Outer, *Name.ToString(), EFindObjectFlags::ExactClass);
		if (ExistingMID)
		{
			bool bRenamed = false;

#if WITH_EDITOR
			// Take the name while the outer is being rebuilt, so a rebuild makes the same names as the last one:
			if (UE::MaterialInstance::FDynamicNameReuseScope::IsOpenFor(*Outer))
			{
				bRenamed = true;
				// a collision, we're going to move this existing mid to the transient package and claim the name 
				// for ourself:
				ExistingMID->Rename(
					nullptr,
					TransientPackage,
					REN_DoNotDirty | REN_DontCreateRedirectors | REN_NonTransactional
				);
			}
#endif

			if (!bRenamed)
			{
				// If a MID is made with the same name and outer as another, it will overwrite it. To avoid this we will change the name when there is a collision.
				Name = MakeUniqueObjectName(Outer, UMaterialInstanceDynamic::StaticClass(), Name);
			}
		}
	}
	UMaterialInstanceDynamic* MID = NewObject<UMaterialInstanceDynamic>(Outer, Name);
	MID->InitializeMID(ParentMaterial);
	return MID;
}

void UMaterialInstanceDynamic::SetVectorParameterValue(FName ParameterName, FLinearColor Value)
{
	FMaterialParameterInfo ParameterInfo(ParameterName);
	SetVectorParameterValueInternal(ParameterInfo,Value);
}

void UMaterialInstanceDynamic::SetDoubleVectorParameterValue(FName ParameterName, FVector4 Value)
{
	FMaterialParameterInfo ParameterInfo(ParameterName);
	SetDoubleVectorParameterValueInternal(ParameterInfo, Value);
}

void UMaterialInstanceDynamic::SetVectorParameterValueByInfo(const FMaterialParameterInfo& ParameterInfo, FLinearColor Value)
{
	SetVectorParameterValueInternal(ParameterInfo, Value);
}

FLinearColor UMaterialInstanceDynamic::K2_GetVectorParameterValue(FName ParameterName)
{
	FLinearColor Result(0,0,0);
	FMaterialParameterInfo ParameterInfo(ParameterName);
	Super::GetVectorParameterValue(ParameterInfo, Result);
	return Result;
}

FLinearColor UMaterialInstanceDynamic::K2_GetVectorParameterValueByInfo(const FMaterialParameterInfo& ParameterInfo)
{
	FLinearColor Result(0, 0, 0);
	Super::GetVectorParameterValue(ParameterInfo, Result);
	return Result;
}

void UMaterialInstanceDynamic::SetScalarParameterValue(FName ParameterName, float Value)
{
	FMaterialParameterInfo ParameterInfo(ParameterName);
	SetScalarParameterValueInternal(ParameterInfo,Value);
}

void UMaterialInstanceDynamic::SetScalarParameterValueByInfo(const FMaterialParameterInfo& ParameterInfo, float Value)
{
	SetScalarParameterValueInternal(ParameterInfo, Value);
}

bool UMaterialInstanceDynamic::InitializeScalarParameterAndGetIndex(const FName& ParameterName, float Value, int32& OutParameterIndex)
{
	OutParameterIndex = INDEX_NONE;

	FMaterialParameterInfo ParameterInfo(ParameterName); // @TODO: This will only work for non-layered parameters
	SetScalarParameterValueInternal(ParameterInfo, Value);

	OutParameterIndex = GameThread_FindParameterIndexByName(ScalarParameterValues, ParameterInfo);

	return (OutParameterIndex != INDEX_NONE);
}

bool UMaterialInstanceDynamic::SetScalarParameterByIndex(int32 ParameterIndex, float Value)
{
	return SetScalarParameterByIndexInternal(ParameterIndex, Value);
}

bool UMaterialInstanceDynamic::InitializeVectorParameterAndGetIndex(const FName& ParameterName, const FLinearColor& Value, int32& OutParameterIndex)
{
	OutParameterIndex = INDEX_NONE;

	FMaterialParameterInfo ParameterInfo(ParameterName);
	SetVectorParameterValueInternal(ParameterInfo, Value);

	OutParameterIndex = GameThread_FindParameterIndexByName(VectorParameterValues, ParameterInfo);

	return (OutParameterIndex != INDEX_NONE);
}

bool UMaterialInstanceDynamic::SetVectorParameterByIndex(int32 ParameterIndex, const FLinearColor& Value)
{
	return SetVectorParameterByIndexInternal(ParameterIndex, Value);
}

float UMaterialInstanceDynamic::K2_GetScalarParameterValue(FName ParameterName)
{
	float Result = 0.f;
	FMaterialParameterInfo ParameterInfo(ParameterName);
	Super::GetScalarParameterValue(ParameterInfo, Result);
	return Result;
}

float UMaterialInstanceDynamic::K2_GetScalarParameterValueByInfo(const FMaterialParameterInfo& ParameterInfo)
{
	float Result = 0.f;
	Super::GetScalarParameterValue(ParameterInfo, Result);
	return Result;
}

void UMaterialInstanceDynamic::SetTextureParameterValue(FName ParameterName, UTexture* Value)
{
	FMaterialParameterInfo ParameterInfo(ParameterName);
	SetTextureParameterValueByInfo(ParameterInfo, Value);
}

void UMaterialInstanceDynamic::SetTextureParameterValueByInfo(const FMaterialParameterInfo& ParameterInfo, UTexture* Value)
{
	FName PreviousTextureName;

	// Check overrides first. Always loaded, so get value.
	UTexture* OverriddenTexture = nullptr;
	Super::GetTextureParameterValue(ParameterInfo, OverriddenTexture, /*bOveriddenOnly=*/true);
	if (OverriddenTexture)
	{
		PreviousTextureName = OverriddenTexture->GetFName();
	}
	else
	{
		// No override. Get the name only to avoid sync loads.
		const FMaterialCachedExpressionData& UsedCachedData = GetCachedExpressionData();
		const int32 ParamIndex = UsedCachedData.FindParameterIndex(
			EMaterialParameterType::Texture, FMemoryImageMaterialParameterInfo(ParameterInfo));
		if (ParamIndex != INDEX_NONE)
		{
			PreviousTextureName = UsedCachedData.GetTextureValueName(ParamIndex);
		}
	}

	if (Value && !PreviousTextureName.IsNone() && Value->GetFName() != PreviousTextureName)
	{
		RenamedTextures.FindOrAdd(Value->GetFName()).AddUnique(PreviousTextureName);
	}

	SetTextureParameterValueInternal(ParameterInfo, Value);
}

UTexture* UMaterialInstanceDynamic::K2_GetTextureParameterValue(FName ParameterName)
{
	UTexture* Result = NULL;
	FMaterialParameterInfo ParameterInfo(ParameterName);
	Super::GetTextureParameterValue(ParameterInfo, Result);
	return Result;
}

UTexture* UMaterialInstanceDynamic::K2_GetTextureParameterValueByInfo(const FMaterialParameterInfo& ParameterInfo)
{
	UTexture* Result = NULL;
	Super::GetTextureParameterValue(ParameterInfo, Result);
	return Result;
}

void UMaterialInstanceDynamic::ClearParameterValues()
{
	ClearParameterValuesInternal();
}


// could be optimized but surely faster than GetAllVectorParameterNames()
void GameThread_FindAllScalarParameterNames(UMaterialInstance* MaterialInstance, TArray<FName>& InOutNames)
{
	while(MaterialInstance)
	{
		for(int32 i = 0, Num = MaterialInstance->ScalarParameterValues.Num(); i < Num; ++i)
		{
			InOutNames.AddUnique(MaterialInstance->ScalarParameterValues[i].ParameterInfo.Name);
		}

		MaterialInstance = Cast<UMaterialInstance>(MaterialInstance->Parent);
	}
}

// could be optimized but surely faster than GetAllVectorParameterNames()
void GameThread_FindAllVectorParameterNames(UMaterialInstance* MaterialInstance, TArray<FName>& InOutNames)
{
	while(MaterialInstance)
	{
		for(int32 i = 0, Num = MaterialInstance->VectorParameterValues.Num(); i < Num; ++i)
		{
			InOutNames.AddUnique(MaterialInstance->VectorParameterValues[i].ParameterInfo.Name);
		}

		MaterialInstance = Cast<UMaterialInstance>(MaterialInstance->Parent);
	}
}

// Finds a parameter by name from the game thread, traversing the chain up to the BaseMaterial.
FScalarParameterValue* GameThread_GetScalarParameterValue(UMaterialInstance* MaterialInstance, FName Name)
{
	UMaterialInterface* It = 0;
	FMaterialParameterInfo ParameterInfo(Name); // @TODO: This will only work for non-layered parameters

	while(MaterialInstance)
	{
		if(FScalarParameterValue* Ret = GameThread_FindParameterByName(MaterialInstance->ScalarParameterValues, ParameterInfo))
		{
			return Ret;
		}

		It = MaterialInstance->Parent;
		MaterialInstance = Cast<UMaterialInstance>(It);
	}

	return 0;
}

// Finds a parameter by name from the game thread, traversing the chain up to the BaseMaterial.
FVectorParameterValue* GameThread_GetVectorParameterValue(UMaterialInstance* MaterialInstance, FName Name)
{
	UMaterialInterface* It = 0;
	FMaterialParameterInfo ParameterInfo(Name); // @TODO: This will only work for non-layered parameters

	while(MaterialInstance)
	{
		if(FVectorParameterValue* Ret = GameThread_FindParameterByName(MaterialInstance->VectorParameterValues, ParameterInfo))
		{
			return Ret;
		}

		It = MaterialInstance->Parent;
		MaterialInstance = Cast<UMaterialInstance>(It);
	}

	return 0;
}

void UMaterialInstanceDynamic::K2_InterpolateMaterialInstanceParams(UMaterialInstance* SourceA, UMaterialInstance* SourceB, float Alpha)
{
	if(SourceA && SourceB)
	{
		UMaterial* BaseA = SourceA->GetBaseMaterial();
		UMaterial* BaseB = SourceB->GetBaseMaterial();

		if(BaseA == BaseB)
		{
			// todo: can be optimized, at least we can reserve
			TArray<FName> Names;

			GameThread_FindAllScalarParameterNames(SourceA, Names);
			GameThread_FindAllScalarParameterNames(SourceB, Names);

			// Interpolate the scalar parameters common to both materials
			for(int32 Idx = 0, Count = Names.Num(); Idx < Count; ++Idx)
			{
				FName Name = Names[Idx];

				auto ParamValueA = GameThread_GetScalarParameterValue(SourceA, Name);
				auto ParamValueB = GameThread_GetScalarParameterValue(SourceB, Name);

				if(ParamValueA || ParamValueB)
				{
					auto Default = 0.0f;

					if(!ParamValueA || !ParamValueB)
					{
						BaseA->GetScalarParameterValue(Name, Default);
					}

					auto ValueA = ParamValueA ? ParamValueA->ParameterValue : Default;
					auto ValueB = ParamValueB ? ParamValueB->ParameterValue : Default;

					SetScalarParameterValue(Name, FMath::Lerp(ValueA, ValueB, Alpha));
				}
			}

			// reused array to minimize further allocations
			Names.Empty();
			GameThread_FindAllVectorParameterNames(SourceA, Names);
			GameThread_FindAllVectorParameterNames(SourceB, Names);

			// Interpolate the vector parameters common to both
			for(int32 Idx = 0, Count = Names.Num(); Idx < Count; ++Idx)
			{
				FName Name = Names[Idx];

				auto ParamValueA = GameThread_GetVectorParameterValue(SourceA, Name);
				auto ParamValueB = GameThread_GetVectorParameterValue(SourceB, Name);

				if(ParamValueA || ParamValueB)
				{
					auto Default = FLinearColor(EForceInit::ForceInit);

					if(!ParamValueA || !ParamValueB)
					{
						BaseA->GetVectorParameterValue(Name, Default);
					}

					auto ValueA = ParamValueA ? ParamValueA->ParameterValue : Default;
					auto ValueB = ParamValueB ? ParamValueB->ParameterValue : Default;

					SetVectorParameterValue(Name, FMath::Lerp(ValueA, ValueB, Alpha));
				}
			}
		}
		else
		{
			// to find bad usage of this method
			// Maybe we can log a content error instead
			// ensure(BaseA == BaseB);
		}
	}
}

void UMaterialInstanceDynamic::K2_CopyMaterialInstanceParameters(UMaterialInterface* Source, bool bQuickParametersOnly /*= false*/)
{
	if (bQuickParametersOnly)
	{
		CopyMaterialUniformParameters(Source);	
	}
	else
	{
		CopyMaterialInstanceParameters(Source);
	}
}

void UMaterialInstanceDynamic::CopyMaterialUniformParameters(UMaterialInterface* Source)
{
	CopyMaterialUniformParametersInternal(Source);
}

void UMaterialInstanceDynamic::CopyInterpParameters(UMaterialInstance* Source)
{
	// we might expose as blueprint function so we have the input a pointer instead of a reference
	if(Source)
	{
		// copy the array and update the renderer data structures

		for (auto& it : Source->ScalarParameterValues)
		{
			SetScalarParameterValue(it.ParameterInfo.Name, it.ParameterValue);
		}

		for (auto& it : Source->VectorParameterValues)
		{
			SetVectorParameterValue(it.ParameterInfo.Name, it.ParameterValue);
		}

		for (auto& it : Source->DoubleVectorParameterValues)
		{
			SetDoubleVectorParameterValue(it.ParameterInfo.Name, it.ParameterValue);
		}

		for (auto& it : Source->TextureParameterValues)
		{
			SetTextureParameterValue(it.ParameterInfo.Name, it.ParameterValue);
		}

		for (const FFontParameterValue& It : Source->FontParameterValues)
		{
			SetFontParameterValueInternal(FMaterialParameterInfo(It.ParameterInfo.Name), It.FontValue, It.FontPage);
		}

		for (const FTextureCollectionParameterValue& It : Source->TextureCollectionParameterValues)
		{
			SetTextureCollectionParameterValueInternal(FMaterialParameterInfo(It.ParameterInfo.Name), It.ParameterValue);
		}
	}
}

void UMaterialInstanceDynamic::CopyParameterOverrides(UMaterialInstance* MaterialInstance)
{
	LLM_SCOPE(ELLMTag::MaterialInstance);

	ClearParameterValues();
	if (ensureAsRuntimeWarning(MaterialInstance != nullptr))
	{
		VectorParameterValues = MaterialInstance->VectorParameterValues;
		DoubleVectorParameterValues = MaterialInstance->DoubleVectorParameterValues;
		ScalarParameterValues = MaterialInstance->ScalarParameterValues;
		TextureParameterValues = MaterialInstance->TextureParameterValues;
		FontParameterValues = MaterialInstance->FontParameterValues;
		TextureCollectionParameterValues = MaterialInstance->TextureCollectionParameterValues;
	}

#if WITH_EDITOR
	GetPartial<FMaterialInterfaceExtension>().OnEditorReferencedTexturesChanged();
#endif

	InitResourcesAfterOverrideCopy();
}

float UMaterialInstanceDynamic::GetTextureDensity(FName TextureName, const struct FMeshUVChannelInfo& UVChannelData) const
{
	float Density = Super::GetTextureDensity(TextureName, UVChannelData);

	// Also try any renames. Note that even though it could be renamed, the texture could still be used by the parent.
	const TArray<FName>* Renames = RenamedTextures.Find(TextureName);
	if (Renames)
	{
		for (FName Rename : *Renames)
		{
			Density = FMath::Max<float>(Density, Super::GetTextureDensity(Rename, UVChannelData));
		}
	}
	return Density;
}

namespace UE::MaterialInstance::Private
{
	/**
	 * Folds the sampling scales recorded for TextureName into InOutTextureSamplingInfo, reading them from the closest
	 * material of the parent chain that has usable texture streaming data for it. Returns false when none does.
	 */
	static bool FindTextureSamplingScalesInParentChain(const UMaterialInterface* Material, FName TextureName, FTextureSamplingInfo& InOutTextureSamplingInfo)
	{
		while (Material)
		{
			if (Material->AccumulateTextureSamplingScales(TextureName, InOutTextureSamplingInfo))
			{
				return true;
			}

			const UMaterialInstance* Instance = Cast<UMaterialInstance>(Material);
			Material = Instance ? Instance->Parent.Get() : nullptr;
		}
		return false;
	}
}

bool UMaterialInstanceDynamic::CalculateTexturesSamplingInfo(UTexture* Texture, FTextureSamplingInfo& OutTextureSamplingInfo) const
{
	bool bIsSampled = Super::CalculateTexturesSamplingInfo(Texture, OutTextureSamplingInfo);

	// Also try any renames. Note that even though it could be renamed, the texture could still be used by the parent.
	if (const TArray<FName>* Renames = RenamedTextures.Find(Texture->GetFName()))
	{
		for (FName Rename : *Renames)
		{
			bIsSampled |= UE::MaterialInstance::Private::FindTextureSamplingScalesInParentChain(this, Rename, OutTextureSamplingInfo);
		}
	}
	return bIsSampled;
}

