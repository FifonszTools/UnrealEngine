// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/MaterialFunctionInterfaceEditorOnlyData.h"

#include "Materials/IMaterialEditorOnlyDataHost.h"
#include "Materials/MaterialFunctionEditorOnlyData.h"
#include "UObject/ObjectEditorOptionalSupport.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialFunctionInterfaceEditorOnlyData)

#if WITH_EDITOR

void UMaterialFunctionInterfaceEditorOnlyData::Serialize(FArchive& Ar)
{
	Super::Serialize(Ar);

	if (!IsTemplate())
	{
		// If our owner material function isn't pointing to this EditorOnlyData it means this object's name
		// doesn't match the default created object name and we need to fix our pointer into the material function interface
		UMaterialFunctionInterface* MFInterface = CastChecked<UMaterialFunctionInterface>(GetOuter());
		TObjectPtr<UMaterialFunctionInterfaceEditorOnlyData>& OwnerEditorOnlyData = MFInterface->GetPartial<FMaterialFunctionInterfaceEditorOnly>().EditorOnlyData;
		if (OwnerEditorOnlyData != this)
		{
			OwnerEditorOnlyData = this;
		}
	}
}

FMaterialFunctionInterfaceEditorOnlyFunctions::~FMaterialFunctionInterfaceEditorOnlyFunctions() = default;

void FMaterialFunctionInterfaceEditorOnlyFunctions::PostInitProperties()
{
	UMaterialFunctionInterface& Owner = GetOwner();
	UObject* EditorOnlyData = UE::EditorOptional::CreateEditorOptionalObject(&Owner, GetEditorOnlyDataClass(), *UE::Materials::GetEditorOnlyDataName(*Owner.GetName()));
	Owner.GetPartial<FMaterialFunctionInterfaceEditorOnly>().EditorOnlyData = CastChecked<UMaterialFunctionInterfaceEditorOnlyData>(EditorOnlyData);
}

const UClass* FMaterialFunctionInterfaceEditorOnlyFunctions::GetEditorOnlyDataClass() const
{
	return UMaterialFunctionInterfaceEditorOnlyData::StaticClass();
}

const UClass* FMaterialFunctionEditorOnlyFunctions::GetEditorOnlyDataClass() const
{
	return UMaterialFunctionEditorOnlyData::StaticClass();
}

#endif // WITH_EDITOR
