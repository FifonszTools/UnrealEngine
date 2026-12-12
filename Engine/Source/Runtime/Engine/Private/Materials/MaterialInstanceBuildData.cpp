// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/MaterialInstanceBuildData.h"

#include "Materials/MaterialInstance.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInstanceConstantBuildData.h"

#if WITH_EDITOR
#include "MaterialAsyncCacheTracker.h"
#include "Materials/MaterialInterfaceEditorOnlyData.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialInstanceBuildData)
#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialInstanceConstantBuildData)

#if WITH_EDITORONLY_DATA

void FMaterialInstanceBuildData::SetStaticSwitchParameterValueEditorOnly(const FMaterialParameterInfo& ParameterInfo, bool Value)
{
	check(GIsEditor || IsRunningCommandlet());

	UMaterialInstance& Owner = GetOwner();

	// A final ancestor does not allow this override. Refused here, like the editor's rows, so no reader sees it before the next permutation update drops it.
	if (!Owner.bIsStaticMeshUsagePreview && Owner.FindFinalAncestor())
	{
		return;
	}

#if WITH_EDITOR
	// Changes the shader map ids of this instance and of the instances inheriting from it, see FMaterialAsyncCacheTracker::CancelForEdit.
	FMaterialAsyncCacheTracker::Get().CancelForEdit(Owner);
#endif

	UMaterialInstanceEditorOnlyData* EditorOnly = Owner.GetEditorOnlyData();
	check(EditorOnly);

	for (FStaticSwitchParameter& StaticSwitches : Owner.StaticParametersRuntime.StaticSwitchParameters)
	{
		if (StaticSwitches.ParameterInfo == ParameterInfo)
		{
			StaticSwitches.bOverride = true;
			StaticSwitches.Value = Value;
			return;
		}
	}

	new(Owner.StaticParametersRuntime.StaticSwitchParameters) FStaticSwitchParameter(ParameterInfo, Value, true, FGuid());
}

void FMaterialInstanceBuildData::SetStaticComponentMaskParameterValueEditorOnly(const FMaterialParameterInfo& ParameterInfo, FStaticComponentMaskValue Value)
{
	check(GIsEditor || IsRunningCommandlet());

	UMaterialInstance& Owner = GetOwner();

	// A final ancestor does not allow this override. Refused here, like the editor's rows, so no reader sees it before the next permutation update drops it.
	if (!Owner.bIsStaticMeshUsagePreview && Owner.FindFinalAncestor())
	{
		return;
	}

#if WITH_EDITOR
	// Changes the shader map ids of this instance and of the instances inheriting from it, see FMaterialAsyncCacheTracker::CancelForEdit.
	FMaterialAsyncCacheTracker::Get().CancelForEdit(Owner);

	// The editor-only data class only exists with WITH_EDITOR.
	UMaterialInstanceEditorOnlyData* EditorOnly = Owner.GetEditorOnlyData();
	check(EditorOnly);

	for (FStaticComponentMaskParameter& Parameter : EditorOnly->StaticParameters.StaticComponentMaskParameters)
	{
		if (Parameter.ParameterInfo == ParameterInfo)
		{
			Parameter.bOverride = true;
			Parameter.R = Value.R;
			Parameter.G = Value.G;
			Parameter.B = Value.B;
			Parameter.A = Value.A;
			return;
		}
	}

	new(EditorOnly->StaticParameters.StaticComponentMaskParameters) FStaticComponentMaskParameter(ParameterInfo, Value.R, Value.G, Value.B, Value.A, true, FGuid());
#endif
}

FMaterialInstanceParameterUpdateContext::FMaterialInstanceParameterUpdateContext(UMaterialInstance* InInstance, EMaterialInstanceClearParameterFlag InFlags)
	: Instance(InInstance)
	, bForceStaticPermutationUpdate(false)
{
	check(InInstance);
	EMaterialInstanceClearParameterFlag Flags = InFlags;
	if (EnumHasAnyFlags(Flags, EMaterialInstanceClearParameterFlag::Static))
	{
		// If we ask to clear static parameters, simply avoid copying them
		Flags &= ~EMaterialInstanceClearParameterFlag::Static;
	}
	else
	{
		InInstance->GetStaticParameterValues(StaticParameters);
	}

	BasePropertyOverrides = InInstance->BasePropertyOverrides;

	InInstance->ClearParameterValuesInternal(Flags);
}

FMaterialInstanceParameterUpdateContext::~FMaterialInstanceParameterUpdateContext()
{
	Instance->UpdateStaticPermutation(StaticParameters, BasePropertyOverrides, bForceStaticPermutationUpdate);
}

void FMaterialInstanceParameterUpdateContext::SetParameterValueEditorOnly(const FMaterialParameterInfo& ParameterInfo, const FMaterialParameterMetadata& Meta, EMaterialSetParameterValueFlags Flags)
{
	if (IsStaticMaterialParameter(Meta.Value.Type))
	{
		// Route static parameters to the static parameter set
		StaticParameters.SetParameterValue(ParameterInfo, Meta, Flags);
	}
	else
	{
		Instance->SetParameterValueInternal(ParameterInfo, Meta, Flags);
	}
}

void FMaterialInstanceParameterUpdateContext::SetForceStaticPermutationUpdate(bool bValue)
{
	bForceStaticPermutationUpdate = bValue;
}

void FMaterialInstanceParameterUpdateContext::SetBasePropertyOverrides(const FMaterialInstanceBasePropertyOverrides& InValue)
{
	BasePropertyOverrides = InValue;
}

void FMaterialInstanceParameterUpdateContext::SetMaterialLayers(const FMaterialLayersFunctions& InValue)
{
	StaticParameters.bHasMaterialLayers = true;
	StaticParameters.MaterialLayers = InValue.GetRuntime();
	StaticParameters.EditorOnly.MaterialLayers = InValue.EditorOnly;
	StaticParameters.Validate();
}

#if WITH_EDITOR

namespace UE::Materials::Private
{
	void SetTextureCollectionParameterValueOnInstance(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, UTextureCollection* Value);
	void SetParameterCollectionParameterValueOnInstance(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, UMaterialParameterCollection* Value);
	void SetRuntimeVirtualTextureParameterValueOnInstance(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, URuntimeVirtualTexture* Value);
	void SetMaterialCacheFieldParameterValueOnInstance(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, UMaterialCacheField* Value);
	void SetSparseVolumeTextureParameterValueOnInstance(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, USparseVolumeTexture* Value);
	void SetFontParameterValueOnInstance(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, UFont* FontValue, int32 FontPage);
	void SetToonProfileParameterValueOnInstance(UMaterialInstance& Instance, const FMaterialParameterInfo& ParameterInfo, UToonProfile* Value);
}

void FMaterialInstanceConstantBuildData::SetParentEditorOnly(UMaterialInterface* NewParent, bool RecacheShader)
{
	UMaterialInstanceConstant& Owner = GetOwner();
	checkf(!Owner.Parent || GIsEditor || IsRunningCommandlet(), TEXT("SetParentEditorOnly() may only be used to initialize (not change) the parent outside of the editor, GIsEditor=%d, IsRunningCommandlet()=%d"),
		GIsEditor ? 1 : 0,
		IsRunningCommandlet() ? 1 : 0);

	if (Owner.SetParentInternal(NewParent, RecacheShader))
	{
		Owner.ValidateStaticPermutationAllowed();
		Owner.UpdateCachedData();
	}
}

void FMaterialInstanceConstantBuildData::CopyMaterialUniformParametersEditorOnly(UMaterialInterface* Source, bool bIncludeStaticParams)
{
	UMaterialInstanceConstant& Owner = GetOwner();
	Owner.CopyMaterialUniformParametersInternal(Source);

	if (bIncludeStaticParams && (Source != nullptr) && (Source != &Owner))
	{
		if (UMaterialInstance* SourceMatInst = Cast<UMaterialInstance>(Source))
		{
			FStaticParameterSet SourceParamSet;
			SourceMatInst->GetStaticParameterValues(SourceParamSet);

			FStaticParameterSet MyParamSet;
			Owner.GetStaticParameterValues(MyParamSet);

			MyParamSet.StaticSwitchParameters = SourceParamSet.StaticSwitchParameters;

			Owner.UpdateStaticPermutation(MyParamSet);

			Owner.InitResources();
		}
	}
}

void FMaterialInstanceConstantBuildData::SetVectorParameterValueEditorOnly(const FMaterialParameterInfo& ParameterInfo, FLinearColor Value)
{
	check(GIsEditor || IsRunningCommandlet());
	GetOwner().SetVectorParameterValueInternal(ParameterInfo, Value);
}

void FMaterialInstanceConstantBuildData::SetDoubleVectorParameterValueEditorOnly(const FMaterialParameterInfo& ParameterInfo, FVector4d Value)
{
	check(GIsEditor || IsRunningCommandlet());
	GetOwner().SetDoubleVectorParameterValueInternal(ParameterInfo, Value);
}

void FMaterialInstanceConstantBuildData::SetScalarParameterValueEditorOnly(const FMaterialParameterInfo& ParameterInfo, float Value)
{
	check(GIsEditor || IsRunningCommandlet());
	GetOwner().SetScalarParameterValueInternal(ParameterInfo, Value);
}

void FMaterialInstanceConstantBuildData::SetTextureParameterValueEditorOnly(const FMaterialParameterInfo& ParameterInfo, UTexture* Value)
{
	check(GIsEditor || IsRunningCommandlet());
	GetOwner().SetTextureParameterValueInternal(ParameterInfo, Value);
}

void FMaterialInstanceConstantBuildData::SetTextureCollectionParameterValueEditorOnly(const FMaterialParameterInfo& ParameterInfo, UTextureCollection* Value)
{
	check(GIsEditor || IsRunningCommandlet());
	UE::Materials::Private::SetTextureCollectionParameterValueOnInstance(GetOwner(), ParameterInfo, Value);
}

void FMaterialInstanceConstantBuildData::SetParameterCollectionParameterValueEditorOnly(const FMaterialParameterInfo& ParameterInfo, UMaterialParameterCollection* Value)
{
	check(GIsEditor || IsRunningCommandlet());
	UE::Materials::Private::SetParameterCollectionParameterValueOnInstance(GetOwner(), ParameterInfo, Value);
}

void FMaterialInstanceConstantBuildData::SetRuntimeVirtualTextureParameterValueEditorOnly(const FMaterialParameterInfo& ParameterInfo, URuntimeVirtualTexture* Value)
{
	check(GIsEditor || IsRunningCommandlet());
	UE::Materials::Private::SetRuntimeVirtualTextureParameterValueOnInstance(GetOwner(), ParameterInfo, Value);
}

void FMaterialInstanceConstantBuildData::SetMaterialCacheFieldParameterValueEditorOnly(const FMaterialParameterInfo& ParameterInfo, UMaterialCacheField* Value)
{
	check(GIsEditor || IsRunningCommandlet());
	UE::Materials::Private::SetMaterialCacheFieldParameterValueOnInstance(GetOwner(), ParameterInfo, Value);
}

void FMaterialInstanceConstantBuildData::SetSparseVolumeTextureParameterValueEditorOnly(const FMaterialParameterInfo& ParameterInfo, USparseVolumeTexture* Value)
{
	check(GIsEditor || IsRunningCommandlet());
	UE::Materials::Private::SetSparseVolumeTextureParameterValueOnInstance(GetOwner(), ParameterInfo, Value);
}

void FMaterialInstanceConstantBuildData::SetToonProfileParameterValueEditorOnly(const FMaterialParameterInfo& ParameterInfo, UToonProfile* Value)
{
	check(GIsEditor || IsRunningCommandlet());
	UE::Materials::Private::SetToonProfileParameterValueOnInstance(GetOwner(), ParameterInfo, Value);
}

void FMaterialInstanceConstantBuildData::SetFontParameterValueEditorOnly(const FMaterialParameterInfo& ParameterInfo, class UFont* FontValue, int32 FontPage)
{
	check(GIsEditor || IsRunningCommandlet());
	UE::Materials::Private::SetFontParameterValueOnInstance(GetOwner(), ParameterInfo, FontValue, FontPage);
}

void FMaterialInstanceConstantBuildData::ClearParameterValuesEditorOnly()
{
	check(GIsEditor || IsRunningCommandlet());
	GetOwner().ClearParameterValuesInternal();
}

#endif // WITH_EDITOR

#endif // WITH_EDITORONLY_DATA
