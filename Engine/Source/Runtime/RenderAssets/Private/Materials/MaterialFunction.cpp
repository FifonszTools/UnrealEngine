// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/MaterialFunction.h"

#include "HAL/LowLevelMemTracker.h"
#include "Internationalization/Text.h"
#include "MaterialShared.h"
#include "Materials/IMaterialBuildHost.h"
#include "Materials/IMaterialEditorOnlyDataHost.h"
#include "Materials/MaterialFunctionInterfaceEditorEvents.h"
#include "Materials/MaterialFunctionMaterialLayer.h"
#include "Materials/MaterialFunctionMaterialLayerBlend.h"
#include "UObject/AssetRegistryTagsContext.h"
#include "UObject/FortniteMainBranchObjectVersion.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/ObjectVersion.h"
#include "UObject/Package.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialFunction)

// The editor-only data class lives in MaterialBuild, behind the editor-only data host, which also lists the expressions. MaterialBuild
// also overrides FMaterialFunctionInterfaceEditorEvents, which reads the expression graph. The preview material and the legacy
// translator's compile and validation live in Engine, behind the material build host.

UMaterialFunction::UMaterialFunction(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
#if WITH_EDITORONLY_DATA
	LibraryCategoriesText.Add(NSLOCTEXT("MaterialExpression", "Misc", "Misc"));
#endif
}

#if WITH_EDITORONLY_DATA
UMaterialFunctionEditorOnlyData* UMaterialFunction::GetEditorOnlyData()
{
	return UE::Materials::GetMaterialEditorOnlyDataHost().GetMaterialFunctionEditorOnlyData(*this);
}

const UMaterialFunctionEditorOnlyData* UMaterialFunction::GetEditorOnlyData() const
{
	return UE::Materials::GetMaterialEditorOnlyDataHost().GetMaterialFunctionEditorOnlyData(*this);
}
#endif // WITH_EDITORONLY_DATA

void UMaterialFunction::GetAssetRegistryTags(FAssetRegistryTagsContext Context) const
{
	Super::GetAssetRegistryTags(Context);

#if WITH_EDITORONLY_DATA
	FString DescriptionValue;
	FTextStringHelper::WriteToBuffer(DescriptionValue, DescriptionText, false, true);
	Context.AddTag(FAssetRegistryTag("Description", MoveTemp(DescriptionValue), FAssetRegistryTag::TT_Alphabetical));
#endif
}

#if WITH_EDITOR
UMaterialInterface* UMaterialFunction::GetPreviewMaterial()
{
	return UE::Materials::GetMaterialBuildHost().MaterialFunction_GetPreviewMaterial(*this);
}

void UMaterialFunction::UpdateInputOutputTypes()
{
	GetPartial<FMaterialFunctionInterfaceEditorEvents>().UpdateInputOutputTypes();
}

void UMaterialFunction::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);
	UE::Materials::GetMaterialBuildHost().MaterialFunction_PostEditChangeProperty(*this, PropertyChangedEvent);
}

void UMaterialFunction::ForceRecompileForRendering(FMaterialUpdateContext& UpdateContext, UMaterial* InPreviewMaterial)
{
	UpdateInputOutputTypes();
	GetPartial<FMaterialFunctionInterfaceEditorEvents>().UpdateDependentFunctionCandidates();

	Super::ForceRecompileForRendering(UpdateContext, InPreviewMaterial);
}
#endif // WITH_EDITOR

void UMaterialFunction::PreSave(FObjectPreSaveContext ObjectSaveContext)
{
#if WITH_EDITORONLY_DATA
	GetPartial<FMaterialFunctionInterfaceEditorEvents>().PreSaveEditorOnly();
#endif

	UMaterialFunctionInterface::PreSave(ObjectSaveContext);
}

void UMaterialFunction::Serialize(FArchive& Ar)
{
	Super::Serialize(Ar);

	Ar.UsingCustomVersion(FFortniteMainBranchObjectVersion::GUID);

#if WITH_EDITOR
	GetPartial<FMaterialFunctionInterfaceEditorEvents>().SerializeEditor(Ar);

	if (Ar.UEVer() < VER_UE4_LIBRARY_CATEGORIES_AS_FTEXT)
	{
		for (FString& Category : LibraryCategories_DEPRECATED)
		{
			LibraryCategoriesText.Add(FText::FromString(Category));
		}
	}
#endif // WITH_EDITOR
}

void UMaterialFunction::PostDuplicate(bool bDuplicateForPIE)
{
	Super::PostDuplicate(bDuplicateForPIE);

	// Only clear when duplicating to a real package,
	// not when the material editor creates its transient editing copy
	if (!GetOutermost()->HasAnyFlags(RF_Transient))
	{
		bExposeToLibrary = false;
	}
}

void UMaterialFunction::PostLoad()
{
	LLM_SCOPE(ELLMTag::Materials);

	Super::PostLoad();

#if WITH_EDITORONLY_DATA
	PRAGMA_DISABLE_DEPRECATION_WARNINGS
	if (!Description.IsEmpty())
	{
		if (DescriptionText.IsEmpty())
		{
			DescriptionText = FText::FromString(Description);
		}
		// Do not restore an old description after the localized text is deliberately cleared.
		Description.Empty();
	}
	PRAGMA_ENABLE_DEPRECATION_WARNINGS

	GetPartial<FMaterialFunctionInterfaceEditorEvents>().PostLoadEditorOnly();
#endif // WITH_EDITORONLY_DATA
}

#if WITH_EDITORONLY_DATA
void UMaterialFunction::DeclareConstructClasses(TArray<FTopLevelAssetPath>& OutConstructClasses, const UClass* SpecificSubclass)
{
	Super::DeclareConstructClasses(OutConstructClasses, SpecificSubclass);
	if (const UClass* EditorOnlyDataClass = UE::Materials::GetMaterialEditorOnlyDataHost().GetEditorOnlyDataClass(*GetDefault<UMaterialFunction>()))
	{
		OutConstructClasses.Add(FTopLevelAssetPath(EditorOnlyDataClass));
	}
}

TConstArrayView<TObjectPtr<UMaterialExpression>> UMaterialFunction::GetExpressions() const
{
	const UMaterialFunctionEditorOnlyData* FunctionEditorOnlyData = GetEditorOnlyData();
	return FunctionEditorOnlyData ? UE::Materials::GetMaterialEditorOnlyDataHost().GetMaterialFunctionExpressions(*FunctionEditorOnlyData) : TConstArrayView<TObjectPtr<UMaterialExpression>>();
}
#endif // WITH_EDITORONLY_DATA

#if WITH_EDITOR
void UMaterialFunction::UpdateFromFunctionResource()
{
	GetPartial<FMaterialFunctionInterfaceEditorEvents>().UpdateFromFunctionResource();
}

void UMaterialFunction::GetInputsAndOutputs(TArray<FFunctionExpressionInput>& OutInputs, TArray<FFunctionExpressionOutput>& OutOutputs) const
{
	GetPartial<FMaterialFunctionInterfaceEditorEvents>().GetInputsAndOutputs(OutInputs, OutOutputs);
}

void UMaterialFunction::BeginCacheForCookedPlatformData(const ITargetPlatform* TargetPlatform)
{
	Super::BeginCacheForCookedPlatformData(TargetPlatform);

	if (!IsRunningCookCommandlet())
	{
		return;
	}

	// Call nodes are otherwise only refreshed when a material using this function loads or builds its cached data, so the saved call
	// inputs/outputs would depend on what the cook loaded first. Only this package's stale nodes are written, before it saves.
	GetPartial<FMaterialFunctionInterfaceEditorEvents>().RefreshCallNodesForCook();
}
#endif // WITH_EDITOR

bool UMaterialFunction::ValidateFunctionUsage(FMaterialCompiler* Compiler, const FFunctionExpressionOutput& Output)
{
#if WITH_EDITOR
	return UE::Materials::GetMaterialBuildHost().MaterialFunction_ValidateFunctionUsage(*this, Compiler, Output);
#else
	return true;
#endif
}

#if WITH_EDITOR
int32 UMaterialFunction::Compile(FMaterialCompiler* Compiler, const FFunctionExpressionOutput& Output)
{
	return UE::Materials::GetMaterialBuildHost().MaterialFunction_Compile(*this, Compiler, Output);
}

void UMaterialFunction::LinkIntoCaller(const TArray<FFunctionExpressionInput>& CallerInputs)
{
	GetPartial<FMaterialFunctionInterfaceEditorEvents>().LinkIntoCaller(CallerInputs);
}

void UMaterialFunction::UnlinkFromCaller()
{
	GetPartial<FMaterialFunctionInterfaceEditorEvents>().UnlinkFromCaller();
}
#endif // WITH_EDITOR

#if WITH_EDITORONLY_DATA
bool UMaterialFunction::IsDependent(UMaterialFunctionInterface* OtherFunction)
{
	return GetPartial<FMaterialFunctionInterfaceEditorEvents>().IsDependent(OtherFunction);
}

bool UMaterialFunction::IterateDependentFunctions(TFunctionRef<bool(UMaterialFunctionInterface*)> Predicate) const
{
#if WITH_EDITOR
	if (!ensure(!HasAnyFlags(RF_NeedPostLoad)))
	{
		return false;
	}
	return GetPartial<FMaterialFunctionInterfaceEditorEvents>().IterateDependentFunctions(Predicate);
#else
	return true;
#endif
}

void UMaterialFunction::GetDependentFunctions(TArray<UMaterialFunctionInterface*>& DependentFunctions) const
{
	IterateDependentFunctions([&DependentFunctions](UMaterialFunctionInterface* MaterialFunction) -> bool
	{
		DependentFunctions.AddUnique(MaterialFunction);
		return true;
	});
}
#endif // WITH_EDITORONLY_DATA

#if WITH_EDITOR
bool UMaterialFunction::HasFlippedCoordinates() const
{
	return GetPartial<FMaterialFunctionInterfaceEditorEvents>().HasFlippedCoordinates();
}

bool UMaterialFunction::IsUsingNewHLSLGenerator() const
{
	return GetDefaultMaterialTranslatorProfile() != EMaterialTranslatorProfile::Legacy;
}
#endif // WITH_EDITOR

void UMaterialFunctionMaterialLayerBlend::PostLoad()
{
	Super::PostLoad();
#if WITH_EDITORONLY_DATA
	GetPartial<FMaterialFunctionInterfaceEditorEvents>().PostLoadLegacyBlendInputs();
#endif
}
