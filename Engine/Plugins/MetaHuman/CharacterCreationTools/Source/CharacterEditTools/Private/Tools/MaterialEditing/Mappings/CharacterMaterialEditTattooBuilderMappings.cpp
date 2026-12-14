// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tools/MaterialEditing/Mappings/CharacterMaterialEditTattooBuilderMappings.h"

#include "Engine/Texture.h"
#include "Tools/MaterialEditing/CharacterTattooBuilderAppearanceSettings.h"
#include "Tools/TattooBuilder/CharacterTattooBuilderConfig.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(CharacterMaterialEditTattooBuilderMappings)

namespace UE::CharacterEditTools::TattooBuilderMappings::Private
{
	/** The tattoo builder settings of an appearance that uses the tattoo builder; null otherwise. */
	const FCharacterTattooBuilderAppearanceSettings* GetTattooBuilderSettings(const UCharacterMaterialAppearance* InAppearance)
	{
		return IsValid(InAppearance) && InAppearance->bUseTattooBuilder ? &InAppearance->TattooBuilder : nullptr;
	}

	/** Adds the parameters InMapping's bindings write on their slots: texture parameters, constant textures and scalars. */
	void AddWrittenParameters(const FCharacterMaterialEditTattooBuilderMapping& InMapping, TArray<FCharacterMaterialEditParameterTarget>& OutTargets)
	{
		for (const FCharacterTattooBuilderSurfaceBinding& Binding : InMapping.SurfaceBindings)
		{
			TArray<FName> Parameters = { Binding.Material.ColorTextureParameter, Binding.Material.AlphaTextureParameter };
			for (const TPair<FName, TSoftObjectPtr<UTexture>>& Constant : Binding.Material.ConstantTextures)
			{
				Parameters.Add(Constant.Key);
			}
			for (const TPair<FName, float>& Scalar : Binding.Material.ScalarsWhenActive)
			{
				Parameters.Add(Scalar.Key);
			}
			for (const TPair<FName, float>& Scalar : Binding.Material.ScalarsWhenInactive)
			{
				Parameters.Add(Scalar.Key);
			}

			for (const FCharacterMaterialMeshSlot& Slot : Binding.TargetMaterialSlots)
			{
				for (const FName Parameter : Parameters)
				{
					if (!Parameter.IsNone())
					{
						OutTargets.AddUnique({ Slot, Parameter });
					}
				}
			}
		}
	}

	/** The loaded config of InAppearance, when it uses the tattoo builder; null otherwise. */
	UCharacterTattooBuilderConfig* LoadTattooBuilderConfig(const UCharacterMaterialAppearance* InAppearance)
	{
		const FCharacterTattooBuilderAppearanceSettings* Settings = GetTattooBuilderSettings(InAppearance);
		return Settings ? Settings->LoadConfig() : nullptr;
	}
}

UCharacterTattooBuilderConfig* FCharacterTattooBuilderAppearanceSettings::LoadConfig() const
{
	return Config.LoadSynchronous();
}

bool FCharacterMaterialEditTattooBuilderMapping::NamesAppearance(FName InAppearanceName) const
{
	return !InAppearanceName.IsNone() && Appearances.Contains(InAppearanceName);
}

const FCharacterTattooBuilderSurfaceBinding* FCharacterMaterialEditTattooBuilderMapping::FindBinding(FName InSurface) const
{
	return SurfaceBindings.FindByPredicate([InSurface](const FCharacterTattooBuilderSurfaceBinding& InBinding)
	{
		return InBinding.Surface == InSurface;
	});
}

TMap<FName, FCharacterTattooBuilderOutputSettings> FCharacterMaterialEditTattooBuilderMapping::GetOutputSettings() const
{
	TMap<FName, FCharacterTattooBuilderOutputSettings> OutputSettings;
	for (const FCharacterTattooBuilderSurfaceBinding& Binding : SurfaceBindings)
	{
		// The first binding of a surface wins, as in FindBinding (the live tool's settings).
		if (!OutputSettings.Contains(Binding.Surface))
		{
			OutputSettings.Add(Binding.Surface, Binding.OutputSettings);
		}
	}
	return OutputSettings;
}

const FCharacterMaterialEditTattooBuilderMapping* UCharacterMaterialEditTattooBuilderMappings::FindMapping(FName InAppearanceName) const
{
	if (const FCharacterMaterialEditTattooBuilderMapping* Named = Mappings.FindByPredicate([InAppearanceName](const FCharacterMaterialEditTattooBuilderMapping& InMapping)
	{
		return InMapping.NamesAppearance(InAppearanceName);
	}))
	{
		return Named;
	}

	return Mappings.FindByPredicate([](const FCharacterMaterialEditTattooBuilderMapping& InMapping)
	{
		return InMapping.Appearances.IsEmpty();
	});
}

FCharacterTattooBuilderAppearanceSetup UCharacterMaterialEditTattooBuilderMappings::FindSetup(const UCharacterMaterialEditConfigSet* InConfigSet, FName InAppearanceName)
{
	using namespace UE::CharacterEditTools::TattooBuilderMappings::Private;

	FCharacterTattooBuilderAppearanceSetup Setup;
	if (!IsValid(InConfigSet))
	{
		return Setup;
	}

	Setup.Settings = GetTattooBuilderSettings(InConfigSet->FindAppearance(InAppearanceName));
	if (!Setup.Settings)
	{
		return Setup;
	}

	for (const TPair<FName, TObjectPtr<UCharacterMaterialEditConfig>>& ConfigPair : InConfigSet->Configs)
	{
		if (!ConfigPair.Value)
		{
			continue;
		}

		for (const UCharacterMaterialEditMapping* MappingGroup : ConfigPair.Value->Mappings)
		{
			const UCharacterMaterialEditTattooBuilderMappings* TattooMappings = Cast<UCharacterMaterialEditTattooBuilderMappings>(MappingGroup);
			Setup.Mapping = TattooMappings ? TattooMappings->FindMapping(InAppearanceName) : nullptr;
			if (Setup.Mapping)
			{
				return Setup;
			}
		}
	}
	return Setup;
}

UCharacterTattooBuilderConfig* UCharacterMaterialEditTattooBuilderMappings::FindConfig(const UCharacterMaterialEditConfigSet* InConfigSet, FName InAppearanceName)
{
	using namespace UE::CharacterEditTools::TattooBuilderMappings::Private;

	if (!IsValid(InConfigSet))
	{
		return nullptr;
	}

	const FCharacterTattooBuilderAppearanceSettings* RequestedSettings = GetTattooBuilderSettings(InConfigSet->FindAppearance(InAppearanceName));
	if (RequestedSettings)
	{
		// Do not silently present another appearance's surfaces when this appearance's enabled config fails to load.
		return RequestedSettings->LoadConfig();
	}

	if (UCharacterTattooBuilderConfig* Config = LoadTattooBuilderConfig(InConfigSet->FindAppearance(InConfigSet->DefaultAppearance)))
	{
		return Config;
	}

	for (const TPair<FName, TObjectPtr<UCharacterMaterialAppearance>>& AppearancePair : InConfigSet->Appearances)
	{
		if (UCharacterTattooBuilderConfig* Config = LoadTattooBuilderConfig(AppearancePair.Value))
		{
			return Config;
		}
	}
	return nullptr;
}

void UCharacterMaterialEditTattooBuilderMappings::GetWrittenParameters(TArray<FCharacterMaterialEditParameterTarget>& OutTargets) const
{
	for (const FCharacterMaterialEditTattooBuilderMapping& Mapping : Mappings)
	{
		UE::CharacterEditTools::TattooBuilderMappings::Private::AddWrittenParameters(Mapping, OutTargets);
	}
}

void UCharacterMaterialEditTattooBuilderMappings::GetWrittenParametersForAppearance(FName InAppearanceName, TArray<FCharacterMaterialEditParameterTarget>& OutTargets) const
{
	using namespace UE::CharacterEditTools::TattooBuilderMappings::Private;

	// Only an appearance that uses the tattoo builder gets maps written, through the entry it resolves to.
	const UCharacterMaterialEditConfigSet* ConfigSet = GetOwningConfigSet();
	if (!IsValid(ConfigSet) || !GetTattooBuilderSettings(ConfigSet->FindAppearance(InAppearanceName)))
	{
		return;
	}

	if (const FCharacterMaterialEditTattooBuilderMapping* Mapping = FindMapping(InAppearanceName))
	{
		AddWrittenParameters(*Mapping, OutTargets);
	}
}

bool UCharacterMaterialEditTattooBuilderMappings::WritesSlotsOutsideApply() const
{
	return true;
}

TArray<FCharacterMaterialMeshSlot> UCharacterMaterialEditTattooBuilderMappings::GetBindingSlots() const
{
	TArray<FCharacterMaterialMeshSlot> Slots;
	for (const FCharacterMaterialEditTattooBuilderMapping& Mapping : Mappings)
	{
		for (const FCharacterTattooBuilderSurfaceBinding& Binding : Mapping.SurfaceBindings)
		{
			Slots.Append(Binding.TargetMaterialSlots);
		}
	}
	return Slots;
}

TArray<FName> UCharacterMaterialEditTattooBuilderMappings::GetAppearanceOptions() const
{
	TArray<FName> Options;
	if (const UCharacterMaterialEditConfigSet* ConfigSet = GetOwningConfigSet())
	{
		for (const TPair<FName, TObjectPtr<UCharacterMaterialAppearance>>& AppearancePair : ConfigSet->Appearances)
		{
			if (UE::CharacterEditTools::TattooBuilderMappings::Private::GetTattooBuilderSettings(AppearancePair.Value))
			{
				Options.Add(AppearancePair.Key);
			}
		}
	}
	Options.Sort(FNameLexicalLess());
	return Options;
}

TArray<FName> UCharacterMaterialEditTattooBuilderMappings::GetSurfaceOptions() const
{
	// The combobox cannot tell which entry it edits, so it offers the surfaces of every tattoo builder appearance's config.
	TArray<FName> Options;
	const UCharacterMaterialEditConfigSet* ConfigSet = GetOwningConfigSet();
	if (!IsValid(ConfigSet))
	{
		return Options;
	}

	for (const TPair<FName, TObjectPtr<UCharacterMaterialAppearance>>& AppearancePair : ConfigSet->Appearances)
	{
		const FCharacterTattooBuilderAppearanceSettings* Settings = UE::CharacterEditTools::TattooBuilderMappings::Private::GetTattooBuilderSettings(AppearancePair.Value);
		const UCharacterTattooBuilderConfig* Config = Settings ? Settings->Config.LoadSynchronous() : nullptr;
		if (!Config)
		{
			continue;
		}

		for (const FCharacterTattooBuilderSurfaceConfig& Surface : Config->Surfaces)
		{
			Options.AddUnique(Surface.Name);
		}
	}
	return Options;
}

TArray<FName> UCharacterMaterialEditTattooBuilderMappings::GetTextureParameterOptions() const
{
	// The combobox cannot tell which binding it edits, so it offers the parameters of every bound slot's material.
	return GetSlotParameterOptions(GetBindingSlots(), { EMaterialParameterType::Texture }, true);
}

TArray<FName> UCharacterMaterialEditTattooBuilderMappings::GetScalarParameterOptions() const
{
	return GetSlotParameterOptions(GetBindingSlots(), { EMaterialParameterType::Scalar }, true);
}
