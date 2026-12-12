// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/MaterialInterfaceEditorOnlyData.h"

#include "MaterialCachedData.h"
#include "Materials/IMaterialEditorOnlyDataHost.h"
#include "Materials/MaterialEditorOnlyData.h"
#include "UObject/ObjectEditorOptionalSupport.h"
#include "UObject/PropertyPortFlags.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialInterfaceEditorOnlyData)

#if WITH_EDITOR

UMaterialInterfaceEditorOnlyData::UMaterialInterfaceEditorOnlyData()
{
}

UMaterialInterfaceEditorOnlyData::UMaterialInterfaceEditorOnlyData(FVTableHelper& Helper)
	: Super(Helper)
{
}

UMaterialInterfaceEditorOnlyData::~UMaterialInterfaceEditorOnlyData()
{
}

void UMaterialInterfaceEditorOnlyData::Serialize(FArchive& Ar)
{
	Super::Serialize(Ar);

	bool bSavedCachedExpressionData = false;
	if ((Ar.IsCooking() || (FPlatformProperties::RequiresCookedData() && Ar.IsSaving() && (Ar.GetPortFlags() & PPF_Duplicate))) && (bool)CachedExpressionData)
	{
		bSavedCachedExpressionData = true;
	}

	Ar << bSavedCachedExpressionData;

	if (bSavedCachedExpressionData)
	{
		// if we do not have our CachedExpressionData set at this point,
		// it means this object's name doesn't match the default created object name and we need to fix our pointer into the material interface
		if (CachedExpressionData == nullptr)
		{
			UMaterialInterface* Owner = Cast<UMaterialInterface>(GetOuter());
			Owner->GetPartial<FMaterialInterfaceEditorOnly>().EditorOnlyData = this;
			CachedExpressionData = Owner->CachedExpressionData->EditorOnlyData;
		}

		check(CachedExpressionData);
		UScriptStruct* Struct = FMaterialCachedExpressionEditorOnlyData::StaticStruct();
		Struct->SerializeTaggedProperties(Ar, (uint8*)CachedExpressionData.Get(), Struct, nullptr);
		bLoadedCachedExpressionData = true;
	}
}

FMaterialInterfaceEditorOnlyFunctions::~FMaterialInterfaceEditorOnlyFunctions() = default;

void FMaterialInterfaceEditorOnlyFunctions::PostInitProperties()
{
	UMaterialInterface& Owner = GetOwner();
	UObject* EditorOnlyData = UE::EditorOptional::CreateEditorOptionalObject(&Owner, GetEditorOnlyDataClass(), *UE::Materials::GetEditorOnlyDataName(*Owner.GetName()));
	Owner.GetPartial<FMaterialInterfaceEditorOnly>().EditorOnlyData = CastChecked<UMaterialInterfaceEditorOnlyData>(EditorOnlyData);
}

const UClass* FMaterialInterfaceEditorOnlyFunctions::GetEditorOnlyDataClass() const
{
	return UMaterialInterfaceEditorOnlyData::StaticClass();
}

const UClass* FMaterialEditorOnlyFunctions::GetEditorOnlyDataClass() const
{
	return UMaterialEditorOnlyData::StaticClass();
}

const UClass* FMaterialInstanceEditorOnlyFunctions::GetEditorOnlyDataClass() const
{
	return UMaterialInstanceEditorOnlyData::StaticClass();
}

const FStaticParameterSetEditorOnlyData& FMaterialInstanceEditorOnlyFunctions::GetEditorOnlyStaticParameters() const
{
	static const FStaticParameterSetEditorOnlyData Empty;
	const UMaterialInstanceEditorOnlyData* EditorOnlyData = Cast<UMaterialInstanceEditorOnlyData>(GetOwner().GetPartial<FMaterialInterfaceEditorOnly>().EditorOnlyData);
	return EditorOnlyData ? EditorOnlyData->StaticParameters : Empty;
}

#endif // WITH_EDITOR
