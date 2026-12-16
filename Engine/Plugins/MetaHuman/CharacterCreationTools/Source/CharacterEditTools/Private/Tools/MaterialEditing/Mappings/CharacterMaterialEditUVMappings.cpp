// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tools/MaterialEditing/Mappings/CharacterMaterialEditUVMappings.h"

#include "Algo/Transform.h"
#include "Containers/Set.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(CharacterMaterialEditUVMappings)

TArray<FName> UCharacterMaterialEditUVMappings::GetMappedProperties() const
{
	TSet<FName> Properties;
	Algo::Transform(Mappings, Properties, &FCharacterMaterialEditUVMapping::PropertyU);
	Algo::Transform(Mappings, Properties, &FCharacterMaterialEditUVMapping::PropertyV);
	Properties.Remove(NAME_None);
	return Properties.Array();
}

void UCharacterMaterialEditUVMappings::GetWrittenParameters(TArray<FCharacterMaterialEditParameterTarget>& OutTargets) const
{
	for (const FCharacterMaterialEditUVMapping& Mapping : Mappings)
	{
		for (const FCharacterMaterialMeshSlot& Slot : Mapping.TargetMaterialSlots)
		{
			OutTargets.AddUnique({ Slot, Mapping.ParameterU });
			OutTargets.AddUnique({ Slot, Mapping.ParameterV });
		}
	}
}

void UCharacterMaterialEditUVMappings::GatherWrites(const FCharacterMaterialEditApplyContext& InContext, TArray<FCharacterMaterialEditWrite>& OutWrites) const
{
	// Each entry reads its U/V properties once and writes them onto every targeted slot.
	// ColorPickerTexture is UI-only and intentionally not written.
	for (const FCharacterMaterialEditUVMapping& Mapping : Mappings)
	{
		float UValue = 0.0f;
		const bool bHasU = !Mapping.ParameterU.IsNone() && InContext.TryReadScalar(Mapping.PropertyU, UValue);

		float VValue = 0.0f;
		const bool bHasV = !Mapping.ParameterV.IsNone() && InContext.TryReadScalar(Mapping.PropertyV, VValue);

		for (const FCharacterMaterialMeshSlot& Slot : Mapping.TargetMaterialSlots)
		{
			if (bHasU)
			{
				OutWrites.Add(FCharacterMaterialEditWrite::MakeScalar(Slot, Mapping.ParameterU, UValue));
			}
			if (bHasV)
			{
				OutWrites.Add(FCharacterMaterialEditWrite::MakeScalar(Slot, Mapping.ParameterV, VValue));
			}
		}
	}
}
