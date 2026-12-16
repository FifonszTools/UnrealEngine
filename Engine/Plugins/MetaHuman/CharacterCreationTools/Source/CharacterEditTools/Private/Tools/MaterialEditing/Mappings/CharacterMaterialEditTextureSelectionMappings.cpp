// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tools/MaterialEditing/Mappings/CharacterMaterialEditTextureSelectionMappings.h"

#include "Algo/Find.h"
#include "Containers/Set.h"
#include "Engine/Texture2D.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(CharacterMaterialEditTextureSelectionMappings)

TArray<FName> UCharacterMaterialEditTextureSelectionMappings::GetMappedProperties() const
{
	TSet<FName> Properties;
	for (const FCharacterMaterialEditTextureSelectionMapping& Mapping : Mappings)
	{
		Properties.Add(Mapping.PropertyName);
	}
	Properties.Remove(NAME_None);
	return Properties.Array();
}

void UCharacterMaterialEditTextureSelectionMappings::GetWrittenParameters(TArray<FCharacterMaterialEditParameterTarget>& OutTargets) const
{
	for (const FCharacterMaterialEditTextureSelectionMapping& Mapping : Mappings)
	{
		for (const FCharacterMaterialMeshSlot& Slot : Mapping.TargetMaterialSlots)
		{
			for (const FName ParameterName : Mapping.MaterialParameterNames)
			{
				OutTargets.AddUnique({ Slot, ParameterName });
			}
		}

		// A binding's slot index addresses TargetMaterialSlots; INDEX_NONE addresses all of them.
		for (const FCharacterMaterialCustomTextureBinding& Binding : Mapping.CustomTextureBindings)
		{
			for (int32 SlotIndex = 0; SlotIndex < Mapping.TargetMaterialSlots.Num(); ++SlotIndex)
			{
				if (Binding.TargetMaterialSlotIndex != INDEX_NONE && Binding.TargetMaterialSlotIndex != SlotIndex)
				{
					continue;
				}

				OutTargets.AddUnique({ Mapping.TargetMaterialSlots[SlotIndex], Binding.MaterialParameter });
				if (!Binding.CustomTextureSwitchParameter.IsNone())
				{
					OutTargets.AddUnique({ Mapping.TargetMaterialSlots[SlotIndex], Binding.CustomTextureSwitchParameter });
				}
			}
		}
	}
}

void UCharacterMaterialEditTextureSelectionMappings::GatherWrites(const FCharacterMaterialEditApplyContext& InContext, TArray<FCharacterMaterialEditWrite>& OutWrites) const
{
	for (const FCharacterMaterialEditTextureSelectionMapping& Mapping : Mappings)
	{
		const FCharacterMaterialEditTextureSelectionState* SelectionState = nullptr;
		if (!InContext.TryReadTextureSelectionState(Mapping.PropertyName, SelectionState))
		{
			continue;
		}

		// A custom texture is the user's explicit choice, so it beats generated content. With custom textures off, the switches only
		// default to off: whatever else writes them (a synthesized texture) keeps them. A parameter left unwritten, such as a preset
		// parameter no custom texture covers, gets the parent's value back.
		const bool bUseCustomTextures = SelectionState->bAllowCustomTextures && SelectionState->bUseCustomTextures;
		const ECharacterMaterialEditWritePriority SwitchPriority = bUseCustomTextures ? ECharacterMaterialEditWritePriority::Override
			: ECharacterMaterialEditWritePriority::Fallback;
		for (const FCharacterMaterialCustomTextureBinding& Binding : Mapping.CustomTextureBindings)
		{
			TConstArrayView<FCharacterMaterialMeshSlot> TargetSlots = Mapping.TargetMaterialSlots;
			if (Binding.TargetMaterialSlotIndex != INDEX_NONE)
			{
				if (!Mapping.TargetMaterialSlots.IsValidIndex(Binding.TargetMaterialSlotIndex))
				{
					continue;
				}
				TargetSlots = TargetSlots.Slice(Binding.TargetMaterialSlotIndex, 1);
			}

			const FCharacterMaterialEditCustomTexture* CustomTexture = bUseCustomTextures
				? Algo::FindBy(SelectionState->CustomTextures, Binding.TextureName, &FCharacterMaterialEditCustomTexture::TextureName)
				: nullptr;
			const bool bWritesTexture = !Binding.MaterialParameter.IsNone() && CustomTexture && !CustomTexture->DefaultTexture.IsNull();
			for (const FCharacterMaterialMeshSlot& BindingSlot : TargetSlots)
			{
				if (!Binding.CustomTextureSwitchParameter.IsNone())
				{
					OutWrites.Add(FCharacterMaterialEditWrite::MakeScalar(BindingSlot, Binding.CustomTextureSwitchParameter, bUseCustomTextures ? 1.0f : 0.0f,
						SwitchPriority));
				}
				if (bWritesTexture)
				{
					OutWrites.Add(FCharacterMaterialEditWrite::MakeTexture(BindingSlot, Binding.MaterialParameter, CustomTexture->DefaultTexture,
						ECharacterMaterialEditWritePriority::Override));
				}
			}
		}
		if (bUseCustomTextures)
		{
			continue;
		}

		const FCharacterMaterialTextureSelection* Selection =
			Algo::FindBy(Mapping.TextureSelections, SelectionState->Selection, &FCharacterMaterialTextureSelection::PropertyValue);
		if (!Selection)
		{
			continue;
		}

		const int32 NumParameters = FMath::Min(Mapping.MaterialParameterNames.Num(), Selection->MaterialParameterValues.Num());
		for (const FCharacterMaterialMeshSlot& Slot : Mapping.TargetMaterialSlots)
		{
			for (int32 ParameterIndex = 0; ParameterIndex < NumParameters; ++ParameterIndex)
			{
				const FName ParameterName = Mapping.MaterialParameterNames[ParameterIndex];
				const TSoftObjectPtr<UTexture2D>& Texture = Selection->MaterialParameterValues[ParameterIndex];
				if (!ParameterName.IsNone() && !Texture.IsNull())
				{
					OutWrites.Add(FCharacterMaterialEditWrite::MakeTexture(Slot, ParameterName, TSoftObjectPtr<UTexture>(Texture.ToSoftObjectPath())));
				}
			}
		}
	}
}
