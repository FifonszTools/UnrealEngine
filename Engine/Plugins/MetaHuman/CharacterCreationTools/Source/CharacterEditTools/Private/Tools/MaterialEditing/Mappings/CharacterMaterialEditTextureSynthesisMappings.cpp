// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tools/MaterialEditing/Mappings/CharacterMaterialEditTextureSynthesisMappings.h"

#include "Algo/Find.h"
#include "CharacterEditToolsLog.h"
#include "Engine/Texture.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialParameters.h"
#include "TextureSynthesisConfig.h"
#include "Tools/MaterialEditing/CharacterMaterialEditConfig.h"
#include "Templates/Invoke.h"
#include "Tools/MaterialEditing/CharacterTextureSynthesisModelSettings.h"
#include "UObject/UnrealType.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(CharacterMaterialEditTextureSynthesisMappings)

#define LOCTEXT_NAMESPACE "CharacterMaterialEditTextureSynthesisMappings"

namespace UE::CharacterEditTools::TextureSynthesisMappings::Private
{
	/** The model settings of an appearance that uses texture synthesis; null otherwise. */
	const FCharacterTextureSynthesisModelSettings* GetModelSettings(const UCharacterMaterialAppearance* InAppearance)
	{
		return IsValid(InAppearance) && InAppearance->bUseTextureSynthesis ? &InAppearance->TextureSynthesis : nullptr;
	}

	FText DescribeStruct(const UScriptStruct* InStruct)
	{
		return InStruct ? FText::FromString(InStruct->GetName()) : LOCTEXT("NoStruct", "nothing");
	}

	/** Reports InAppearanceName when more than one of InMappings names it. */
	void ValidateNamedOnce(TConstArrayView<FCharacterMaterialEditTextureSynthesisMapping> InMappings, FName InAppearanceName, TArray<FText>& OutErrors)
	{
		int32 NumNaming = 0;
		for (const FCharacterMaterialEditTextureSynthesisMapping& Mapping : InMappings)
		{
			NumNaming += Mapping.NamesAppearance(InAppearanceName) ? 1 : 0;
		}
		if (NumNaming > 1)
		{
			OutErrors.Add(FText::Format(LOCTEXT("NamedTwice", "Appearance '{0}' is named by {1} texture synthesis mapping entries; only the first applies."),
				FText::FromName(InAppearanceName), NumNaming));
		}
	}

	/** The slots of every texture binding of InMappings. */
	TArray<FCharacterMaterialMeshSlot> GetTextureBindingSlots(TConstArrayView<FCharacterMaterialEditTextureSynthesisMapping> InMappings)
	{
		TArray<FCharacterMaterialMeshSlot> Slots;
		for (const FCharacterMaterialEditTextureSynthesisMapping& Mapping : InMappings)
		{
			for (const FCharacterTextureSynthesisBinding& Binding : Mapping.TextureBindings)
			{
				Slots.Append(Binding.TargetMaterialSlots);
			}
		}
		return Slots;
	}

	/** The slots of every parameter binding of InMappings. */
	TArray<FCharacterMaterialMeshSlot> GetParameterBindingSlots(TConstArrayView<FCharacterMaterialEditTextureSynthesisMapping> InMappings)
	{
		TArray<FCharacterMaterialMeshSlot> Slots;
		for (const FCharacterMaterialEditTextureSynthesisMapping& Mapping : InMappings)
		{
			for (const FCharacterTextureSynthesisParameterBinding& Binding : Mapping.ParameterBindings)
			{
				Slots.Append(Binding.TargetMaterialSlots);
			}
		}
		return Slots;
	}

	/** The field of InStruct at the dot path InPath, descending through struct fields; null when the path does not resolve. */
	const FProperty* FindInputField(const UScriptStruct* InStruct, FName InPath)
	{
		if (!InStruct || InPath.IsNone())
		{
			return nullptr;
		}

		TArray<FString> Segments;
		InPath.ToString().ParseIntoArray(Segments, TEXT("."));
		const UStruct* Struct = InStruct;
		const FProperty* Field = nullptr;
		for (const FString& Segment : Segments)
		{
			Field = Struct ? Struct->FindPropertyByName(FName(Segment)) : nullptr;
			if (!Field)
			{
				return nullptr;
			}

			const FStructProperty* StructField = CastField<FStructProperty>(Field);
			Struct = StructField ? StructField->Struct.Get() : nullptr;
		}
		return Field;
	}

	/** Whether a texture binding of InMapping writes InParameter on InSlot. */
	bool IsWrittenByTextureBinding(const FCharacterMaterialEditTextureSynthesisMapping& InMapping, const FCharacterMaterialMeshSlot& InSlot, FName InParameter)
	{
		return InMapping.TextureBindings.ContainsByPredicate([&InSlot, InParameter](const FCharacterTextureSynthesisBinding& InBinding)
		{
			const bool bWritesParameter = InBinding.TextureParameter == InParameter
				|| Algo::FindBy(InBinding.ScalarParameters, InParameter, &FCharacterTextureSynthesisScalarParameter::Name) != nullptr;
			return bWritesParameter && InBinding.TargetMaterialSlots.Contains(InSlot);
		});
	}

	/** Reports the problems of InMapping's parameter bindings for the appearance InAppearance, whose model takes InInputsStruct. */
	void ValidateParameterBindings(const FCharacterMaterialEditTextureSynthesisMapping& InMapping, const FText& InAppearance, const UScriptStruct* InInputsStruct,
		TArray<FText>& OutErrors)
	{
		for (const FCharacterTextureSynthesisParameterBinding& Binding : InMapping.ParameterBindings)
		{
			const FText Field = FText::FromName(Binding.InputField);
			if (Binding.InputField.IsNone() || Binding.MaterialParameter.IsNone())
			{
				OutErrors.Add(FText::Format(LOCTEXT("IncompleteParameterBinding", "Appearance '{0}': an parameter binding ('{1}') names no input field or no material parameter."),
					InAppearance, Field));
				continue;
			}

			const FProperty* FieldProperty = FindInputField(InInputsStruct, Binding.InputField);
			if (!FieldProperty)
			{
				OutErrors.Add(FText::Format(LOCTEXT("UnknownInputField", "Appearance '{0}': the parameter binding field '{1}' is not a field of {2}."),
					InAppearance, Field, DescribeStruct(InInputsStruct)));
				continue;
			}

			if (!GetMaterialEditParameterTypeOf(FieldProperty).IsSet())
			{
				OutErrors.Add(FText::Format(LOCTEXT("UnwritableInputField", "Appearance '{0}': the parameter binding field '{1}' is of a type no material parameter takes; use a color, number, bool or texture."),
					InAppearance, Field));
			}

			const bool bHasSlot = Binding.TargetMaterialSlots.ContainsByPredicate([](const FCharacterMaterialMeshSlot& InSlot)
			{
				return !InSlot.MeshName.IsNone() && !InSlot.MaterialSlotName.IsNone();
			});
			if (!bHasSlot)
			{
				OutErrors.Add(FText::Format(LOCTEXT("NoParameterBindingSlot", "Appearance '{0}': the parameter binding of '{1}' names no target material slot."), InAppearance, Field));
			}

			for (const FCharacterMaterialMeshSlot& Slot : Binding.TargetMaterialSlots)
			{
				if (IsWrittenByTextureBinding(InMapping, Slot, Binding.MaterialParameter))
				{
					OutErrors.Add(FText::Format(LOCTEXT("ParameterBindingConflict", "Appearance '{0}': the parameter binding of '{1}' writes '{2}' on {3}.{4}, which a texture binding writes too."),
						InAppearance, Field, FText::FromName(Binding.MaterialParameter), FText::FromName(Slot.MeshName), FText::FromName(Slot.MaterialSlotName)));
				}
			}
		}
	}
}

bool FCharacterTextureSynthesisParameterBinding::IsComplete() const
{
	const bool bHasSlot = TargetMaterialSlots.ContainsByPredicate([](const FCharacterMaterialMeshSlot& InSlot)
	{
		return !InSlot.MeshName.IsNone() && !InSlot.MaterialSlotName.IsNone();
	});
	return !InputField.IsNone() && !MaterialParameter.IsNone() && bHasSlot;
}

FName FCharacterMaterialEditTextureSynthesisMapping::GetInputPath(const FCharacterTextureSynthesisParameterBinding& InBinding) const
{
	return FName(FString::Printf(TEXT("%s.%s"), *InputsProperty.ToString(), *InBinding.InputField.ToString()));
}

bool FCharacterMaterialEditTextureSynthesisMapping::NamesAppearance(FName InAppearanceName) const
{
	return !InAppearanceName.IsNone() && Appearances.Contains(InAppearanceName);
}

TArray<FName> FCharacterMaterialEditTextureSynthesisMapping::GetBoundOutputs() const
{
	TArray<FName> Outputs;
	for (const FCharacterTextureSynthesisBinding& Binding : TextureBindings)
	{
		const bool bHasSlot = Binding.TargetMaterialSlots.ContainsByPredicate([](const FCharacterMaterialMeshSlot& InSlot)
		{
			return !InSlot.MeshName.IsNone() && !InSlot.MaterialSlotName.IsNone();
		});
		if (!Binding.Output.IsNone() && bHasSlot && !Binding.TextureParameter.IsNone())
		{
			Outputs.AddUnique(Binding.Output);
		}
	}
	return Outputs;
}

TArray<FCharacterMaterialEditParameterTarget> FCharacterMaterialEditTextureSynthesisMapping::GetParameterBindingTargets() const
{
	TArray<FCharacterMaterialEditParameterTarget> Targets;
	for (const FCharacterTextureSynthesisParameterBinding& Binding : ParameterBindings)
	{
		if (!Binding.IsComplete())
		{
			continue;
		}

		for (const FCharacterMaterialMeshSlot& Slot : Binding.TargetMaterialSlots)
		{
			if (!Slot.MeshName.IsNone() && !Slot.MaterialSlotName.IsNone())
			{
				Targets.AddUnique({ Slot, Binding.MaterialParameter });
			}
		}
	}
	return Targets;
}

bool FCharacterMaterialEditTextureSynthesisMapping::HasBindings() const
{
	return !GetBoundOutputs().IsEmpty();
}

const FName UCharacterMaterialEditTextureSynthesisMappings::LeafMappingKind(TEXT("TextureSynthesis"));

const UCharacterMaterialEditTextureSynthesisMappings* UCharacterMaterialEditTextureSynthesisMappings::Find(const UCharacterMaterialEditConfigSet* InConfigSet,
	FName& OutConfigName)
{
	OutConfigName = NAME_None;
	if (!IsValid(InConfigSet))
	{
		return nullptr;
	}

	for (const TPair<FName, TObjectPtr<UCharacterMaterialEditConfig>>& ConfigPair : InConfigSet->Configs)
	{
		if (!IsValid(ConfigPair.Value))
		{
			continue;
		}

		for (const UCharacterMaterialEditMapping* Mapping : ConfigPair.Value->Mappings)
		{
			if (const UCharacterMaterialEditTextureSynthesisMappings* SynthesisMappings = Cast<UCharacterMaterialEditTextureSynthesisMappings>(Mapping))
			{
				OutConfigName = ConfigPair.Key;
				return SynthesisMappings;
			}
		}
	}
	return nullptr;
}

FCharacterTextureSynthesisSetup UCharacterMaterialEditTextureSynthesisMappings::FindSetup(const UCharacterMaterialEditConfigSet* InConfigSet, FName InAppearanceName)
{
	FCharacterTextureSynthesisSetup Setup;
	const UCharacterMaterialAppearance* Appearance = IsValid(InConfigSet) ? InConfigSet->FindAppearance(InAppearanceName) : nullptr;
	Setup.ModelSettings = UE::CharacterEditTools::TextureSynthesisMappings::Private::GetModelSettings(Appearance);
	if (!Setup.ModelSettings)
	{
		return Setup;
	}

	const UCharacterMaterialEditTextureSynthesisMappings* SynthesisMappings = Find(InConfigSet, Setup.InputsConfigName);
	Setup.Mapping = SynthesisMappings ? SynthesisMappings->FindMapping(InAppearanceName) : nullptr;
	return Setup;
}

FConstStructView UCharacterMaterialEditTextureSynthesisMappings::ReadInputs(FName InInputsProperty, const UScriptStruct* InInputsStruct, FConstStructView InState)
{
	if (InInputsProperty.IsNone() || !InInputsStruct)
	{
		return FConstStructView();
	}

	FCharacterMaterialEditApplyContext Context;
	Context.StateView = InState;
	return Context.TryReadStruct(InInputsProperty, InInputsStruct);
}

void UCharacterMaterialEditTextureSynthesisMappings::GatherParameterBindingWrites(const FCharacterMaterialEditTextureSynthesisMapping& InMapping, FConstStructView InInputs,
	ECharacterMaterialEditWritePriority InPriority, TArray<FCharacterMaterialEditWrite>& OutWrites)
{
	if (!InInputs.IsValid())
	{
		return;
	}

	FCharacterMaterialEditApplyContext Context;
	Context.StateView = InInputs;
	for (const FCharacterTextureSynthesisParameterBinding& Binding : InMapping.ParameterBindings)
	{
		if (!Binding.IsComplete())
		{
			continue;
		}

		const TOptional<ECharacterMaterialEditParameterType> ParameterType = GetMaterialEditParameterTypeOf(Context.FindProperty(Binding.InputField));
		if (ParameterType.IsSet())
		{
			FSlotWriteParams Params;
			Params.PropertyName = Binding.InputField;
			Params.ParameterType = ParameterType.GetValue();
			Params.Slots = Binding.TargetMaterialSlots;
			Params.MaterialParameter = Binding.MaterialParameter;
			Params.Priority = InPriority;
			GatherSlotWrites(Context, Params, OutWrites);
		}
	}
}

void UCharacterMaterialEditTextureSynthesisMappings::GatherTextureBindingWrites(const FCharacterMaterialEditTextureSynthesisMapping& InMapping,
	TFunctionRef<UTexture*(FName)> InFindTexture, ECharacterMaterialEditWritePriority InPriority, TArray<FCharacterMaterialEditWrite>& OutWrites)
{
	for (const FCharacterTextureSynthesisBinding& Binding : InMapping.TextureBindings)
	{
		UTexture* Texture = Binding.TextureParameter.IsNone() ? nullptr : InFindTexture(Binding.Output);
		if (!Texture)
		{
			continue;
		}

		for (const FCharacterMaterialMeshSlot& Slot : Binding.TargetMaterialSlots)
		{
			OutWrites.Add(FCharacterMaterialEditWrite::MakeTexture(Slot, Binding.TextureParameter, Texture, InPriority));

			// The material reads the texture only with these, so they go wherever the texture goes: and not where a restriction
			// refuses the texture parameter.
			for (const FCharacterTextureSynthesisScalarParameter& Scalar : Binding.ScalarParameters)
			{
				if (!Scalar.Name.IsNone())
				{
					FCharacterMaterialEditWrite& ScalarWrite = OutWrites.Add_GetRef(FCharacterMaterialEditWrite::MakeScalar(Slot, Scalar.Name, Scalar.Value, InPriority));
					ScalarWrite.RequiredParameter = Binding.TextureParameter;
				}
			}
		}
	}
}

const FCharacterMaterialEditTextureSynthesisMapping* UCharacterMaterialEditTextureSynthesisMappings::FindMapping(FName InAppearanceName) const
{
	if (const FCharacterMaterialEditTextureSynthesisMapping* Named = Mappings.FindByPredicate([InAppearanceName](const FCharacterMaterialEditTextureSynthesisMapping& InMapping)
	{
		return InMapping.NamesAppearance(InAppearanceName);
	}))
	{
		return Named;
	}

	return Mappings.FindByPredicate([](const FCharacterMaterialEditTextureSynthesisMapping& InMapping)
	{
		return InMapping.Appearances.IsEmpty();
	});
}

void UCharacterMaterialEditTextureSynthesisMappings::Validate(TArray<FText>& OutErrors) const
{
	using namespace UE::CharacterEditTools::TextureSynthesisMappings::Private;

	const UCharacterMaterialEditConfigSet* ConfigSet = GetOwningConfigSet();
	const UCharacterMaterialEditConfig* Config = GetOwningConfig();
	if (!IsValid(ConfigSet) || !IsValid(Config))
	{
		return;
	}

	TSet<FName> NamedAppearances;
	for (const FCharacterMaterialEditTextureSynthesisMapping& Mapping : Mappings)
	{
		NamedAppearances.Append(Mapping.Appearances);
	}
	for (const FName AppearanceName : NamedAppearances)
	{
		const UCharacterMaterialAppearance* Appearance = ConfigSet->FindAppearance(AppearanceName);
		if (!Appearance)
		{
			OutErrors.Add(FText::Format(LOCTEXT("UnknownAppearance", "A texture synthesis mapping entry names the appearance '{0}', which the config set does not have."),
				FText::FromName(AppearanceName)));
		}
		else if (!GetModelSettings(Appearance))
		{
			// ValidateAppearance reports this for the appearances that allow texture synthesis.
			ValidateNamedOnce(Mappings, AppearanceName, OutErrors);
		}
	}

	for (const TPair<FName, TObjectPtr<UCharacterMaterialAppearance>>& AppearancePair : ConfigSet->Appearances)
	{
		if (const FCharacterTextureSynthesisModelSettings* ModelSettings = GetModelSettings(AppearancePair.Value))
		{
			ValidateAppearance(AppearancePair.Key, *ModelSettings, OutErrors);
		}
	}
}

void UCharacterMaterialEditTextureSynthesisMappings::ValidateAppearance(FName InAppearanceName, const FCharacterTextureSynthesisModelSettings& InModelSettings,
	TArray<FText>& OutErrors) const
{
	using namespace UE::CharacterEditTools::TextureSynthesisMappings::Private;

	const UCharacterMaterialEditConfig* Config = GetOwningConfig();
	if (!IsValid(Config))
	{
		return;
	}

	ValidateNamedOnce(Mappings, InAppearanceName, OutErrors);

	const FText Appearance = FText::FromName(InAppearanceName);
	const FCharacterMaterialEditTextureSynthesisMapping* Mapping = FindMapping(InAppearanceName);
	if (!Mapping)
	{
		OutErrors.Add(FText::Format(LOCTEXT("NoMapping", "Appearance '{0}' uses texture synthesis but no texture synthesis mapping entry applies to it."), Appearance));
		return;
	}

	const UTextureSynthesisConfig* Model = InModelSettings.LoadModel();
	if (!Model)
	{
		// The appearance reports its model.
		return;
	}

	const FText ModelName = FText::FromString(Model->GetPathName());
	const UScriptStruct* InputsStruct = Model->GetInputsStruct();
	const TArray<FName> InputsPropertyOptions = Config->GetStructPropertyOptions(InputsStruct);
	if (!InputsPropertyOptions.Contains(Mapping->InputsProperty))
	{
		OutErrors.Add(FText::Format(LOCTEXT("WrongInputsProperty", "Appearance '{0}': the inputs property '{1}' is not a {2} property, which the model {3} expects; use one of: {4}."),
			Appearance, FText::FromName(Mapping->InputsProperty), DescribeStruct(InputsStruct), ModelName,
			FText::FromString(FString::JoinBy(InputsPropertyOptions, TEXT(", "), UE_PROJECTION_MEMBER(FName, ToString)))));
	}

	const TArray<FName> OutputNames = Model->GetOutputNames();
	for (const FCharacterTextureSynthesisBinding& Binding : Mapping->TextureBindings)
	{
		if (!OutputNames.Contains(Binding.Output))
		{
			OutErrors.Add(FText::Format(LOCTEXT("WrongOutput", "Appearance '{0}': the binding output '{1}' is not an output of the model {2}; its outputs are: {3}."),
				Appearance, FText::FromName(Binding.Output), ModelName, FText::FromString(FString::JoinBy(OutputNames, TEXT(", "), UE_PROJECTION_MEMBER(FName, ToString)))));
		}
	}

	ValidateParameterBindings(*Mapping, Appearance, InputsStruct, OutErrors);
}

TArray<FName> UCharacterMaterialEditTextureSynthesisMappings::GetMappedProperties() const
{
	TArray<FName> Properties;
	for (const FCharacterMaterialEditTextureSynthesisMapping& Mapping : Mappings)
	{
		if (!Mapping.InputsProperty.IsNone())
		{
			Properties.AddUnique(Mapping.InputsProperty);
		}
	}
	return Properties;
}

void UCharacterMaterialEditTextureSynthesisMappings::GetWrittenParameters(TArray<FCharacterMaterialEditParameterTarget>& OutTargets) const
{
	for (const FCharacterMaterialEditTextureSynthesisMapping& Mapping : Mappings)
	{
		for (const FCharacterTextureSynthesisBinding& Binding : Mapping.TextureBindings)
		{
			if (Binding.Output.IsNone() || Binding.TextureParameter.IsNone())
			{
				continue;
			}

			for (const FCharacterMaterialMeshSlot& Slot : Binding.TargetMaterialSlots)
			{
				OutTargets.AddUnique({ Slot, Binding.TextureParameter });
				for (const FCharacterTextureSynthesisScalarParameter& Scalar : Binding.ScalarParameters)
				{
					if (!Scalar.Name.IsNone())
					{
						OutTargets.AddUnique({ Slot, Scalar.Name });
					}
				}
			}
		}

		for (const FCharacterTextureSynthesisParameterBinding& Binding : Mapping.ParameterBindings)
		{
			if (Binding.InputField.IsNone() || Binding.MaterialParameter.IsNone())
			{
				continue;
			}

			for (const FCharacterMaterialMeshSlot& Slot : Binding.TargetMaterialSlots)
			{
				OutTargets.AddUnique({ Slot, Binding.MaterialParameter });
			}
		}
	}
}

void UCharacterMaterialEditTextureSynthesisMappings::GetWrittenParametersForAppearance(FName InAppearanceName, TArray<FCharacterMaterialEditParameterTarget>& OutTargets) const
{
	const UCharacterMaterialEditConfigSet* ConfigSet = GetOwningConfigSet();
	const UCharacterMaterialAppearance* Appearance = IsValid(ConfigSet) ? ConfigSet->FindAppearance(InAppearanceName) : nullptr;
	if (!UE::CharacterEditTools::TextureSynthesisMappings::Private::GetModelSettings(Appearance))
	{
		return;
	}

	if (const FCharacterMaterialEditTextureSynthesisMapping* Mapping = FindMapping(InAppearanceName))
	{
		OutTargets.Append(Mapping->GetParameterBindingTargets());
	}
}

void UCharacterMaterialEditTextureSynthesisMappings::GatherWrites(const FCharacterMaterialEditApplyContext& InContext, TArray<FCharacterMaterialEditWrite>& OutWrites) const
{
	// Only the shown appearance's entry applies, and only when that appearance synthesizes: the materials of the other
	// appearances own these parameters.
	const UCharacterMaterialEditConfigSet* ConfigSet = GetOwningConfigSet();
	const UCharacterMaterialAppearance* Appearance = IsValid(ConfigSet) ? ConfigSet->FindAppearance(InContext.AppearanceName) : nullptr;
	if (!UE::CharacterEditTools::TextureSynthesisMappings::Private::GetModelSettings(Appearance))
	{
		return;
	}

	const FCharacterMaterialEditTextureSynthesisMapping* Mapping = FindMapping(InContext.AppearanceName);
	if (!Mapping || Mapping->InputsProperty.IsNone())
	{
		return;
	}

	for (const FCharacterTextureSynthesisParameterBinding& Binding : Mapping->ParameterBindings)
	{
		if (!Binding.IsComplete())
		{
			continue;
		}

		const FName InputPath = Mapping->GetInputPath(Binding);
		const TOptional<ECharacterMaterialEditParameterType> ParameterType = GetMaterialEditParameterTypeOf(InContext.FindProperty(InputPath));
		if (!ParameterType.IsSet())
		{
			UE_LOGF(LogCharacterEditTools, Verbose, "Texture synthesis mapping of appearance '%ls': input '%ls' is missing or of an unwritable type; skipped.",
				*InContext.AppearanceName.ToString(), *InputPath.ToString());
			continue;
		}

		FSlotWriteParams Params;
		Params.PropertyName = InputPath;
		Params.ParameterType = ParameterType.GetValue();
		Params.Slots = Binding.TargetMaterialSlots;
		Params.MaterialParameter = Binding.MaterialParameter;
		Params.Priority = ECharacterMaterialEditWritePriority::Normal;
		GatherSlotWrites(InContext, Params, OutWrites);
	}
}

#if WITH_EDITOR
void UCharacterMaterialEditTextureSynthesisMappings::PostEditChangeProperty(FPropertyChangedEvent& InPropertyChangedEvent)
{
	Super::PostEditChangeProperty(InPropertyChangedEvent);
	if (InPropertyChangedEvent.ChangeType != EPropertyChangeType::ArrayAdd || !InPropertyChangedEvent.Property
		|| InPropertyChangedEvent.Property->GetFName() != GET_MEMBER_NAME_CHECKED(FCharacterMaterialEditTextureSynthesisMapping, TextureBindings))
	{
		return;
	}

	const int32 MappingIndex = InPropertyChangedEvent.GetArrayIndex(GET_MEMBER_NAME_STRING_CHECKED(UCharacterMaterialEditTextureSynthesisMappings, Mappings));
	const int32 BindingIndex = InPropertyChangedEvent.GetArrayIndex(GET_MEMBER_NAME_STRING_CHECKED(FCharacterMaterialEditTextureSynthesisMapping, TextureBindings));
	if (!Mappings.IsValidIndex(MappingIndex) || !Mappings[MappingIndex].TextureBindings.IsValidIndex(BindingIndex))
	{
		return;
	}

	for (const FCharacterTextureSynthesisModelSettings* ModelSettings : GetAppliedModelSettings(Mappings[MappingIndex]))
	{
		const UTextureSynthesisConfig* Model = ModelSettings->LoadModel();
		const TArray<FName> OutputNames = Model ? Model->GetOutputNames() : TArray<FName>();
		if (!OutputNames.IsEmpty())
		{
			Mappings[MappingIndex].TextureBindings[BindingIndex].Output = OutputNames[0];
			return;
		}
	}
}
#endif

TArray<const FCharacterTextureSynthesisModelSettings*> UCharacterMaterialEditTextureSynthesisMappings::GetAppliedModelSettings(
	const FCharacterMaterialEditTextureSynthesisMapping& InMapping) const
{
	TArray<const FCharacterTextureSynthesisModelSettings*> Result;
	const UCharacterMaterialEditConfigSet* ConfigSet = GetOwningConfigSet();
	if (!IsValid(ConfigSet))
	{
		return Result;
	}

	for (const TPair<FName, TObjectPtr<UCharacterMaterialAppearance>>& AppearancePair : ConfigSet->Appearances)
	{
		const FCharacterTextureSynthesisModelSettings* ModelSettings = UE::CharacterEditTools::TextureSynthesisMappings::Private::GetModelSettings(AppearancePair.Value);
		if (ModelSettings && FindMapping(AppearancePair.Key) == &InMapping)
		{
			Result.Add(ModelSettings);
		}
	}
	return Result;
}

TArray<FName> UCharacterMaterialEditTextureSynthesisMappings::GetAppearanceOptions() const
{
	TArray<FName> Options;
	if (const UCharacterMaterialEditConfigSet* ConfigSet = GetOwningConfigSet())
	{
		for (const TPair<FName, TObjectPtr<UCharacterMaterialAppearance>>& AppearancePair : ConfigSet->Appearances)
		{
			if (UE::CharacterEditTools::TextureSynthesisMappings::Private::GetModelSettings(AppearancePair.Value))
			{
				Options.Add(AppearancePair.Key);
			}
		}
	}
	Options.Sort(FNameLexicalLess());
	return Options;
}

TArray<FPropertyTextFName> UCharacterMaterialEditTextureSynthesisMappings::GetOutputOptions() const
{
	// The combobox cannot tell which entry it edits, so it offers the outputs of every texture synthesis appearance's model.
	TArray<FPropertyTextFName> Options;
	const UCharacterMaterialEditConfigSet* ConfigSet = GetOwningConfigSet();
	if (!IsValid(ConfigSet))
	{
		return Options;
	}

	TSet<FName> Added;
	for (const TPair<FName, TObjectPtr<UCharacterMaterialAppearance>>& AppearancePair : ConfigSet->Appearances)
	{
		const FCharacterTextureSynthesisModelSettings* ModelSettings = UE::CharacterEditTools::TextureSynthesisMappings::Private::GetModelSettings(AppearancePair.Value);
		const UTextureSynthesisConfig* Model = ModelSettings ? ModelSettings->LoadModel() : nullptr;
		const UEnum* OutputsEnum = Model ? Model->GetOutputsEnum() : nullptr;
		if (!OutputsEnum)
		{
			continue;
		}

		for (const FName OutputName : Model->GetOutputNames())
		{
			bool bAlreadyAdded = false;
			Added.Add(OutputName, &bAlreadyAdded);
			if (!bAlreadyAdded)
			{
				FPropertyTextFName& Option = Options.AddDefaulted_GetRef();
				Option.ValueString = OutputName;
				Option.DisplayName = OutputsEnum->GetDisplayNameTextByIndex(OutputsEnum->GetIndexByNameString(OutputName.ToString()));
			}
		}
	}
	return Options;
}

TArray<FName> UCharacterMaterialEditTextureSynthesisMappings::GetTextureParameterOptions() const
{
	// The combobox cannot tell which binding it edits, so it offers the parameters of every bound slot's material.
	using namespace UE::CharacterEditTools::TextureSynthesisMappings::Private;
	return GetSlotParameterOptions(GetTextureBindingSlots(Mappings), { EMaterialParameterType::Texture });
}

TArray<FName> UCharacterMaterialEditTextureSynthesisMappings::GetScalarParameterOptions() const
{
	using namespace UE::CharacterEditTools::TextureSynthesisMappings::Private;
	return GetSlotParameterOptions(GetTextureBindingSlots(Mappings), { EMaterialParameterType::Scalar });
}

TArray<FName> UCharacterMaterialEditTextureSynthesisMappings::GetInputFieldOptions() const
{
	// The combobox cannot tell which entry it edits, so it offers the fields of every texture synthesis appearance's model.
	TArray<FName> Options;
	const UCharacterMaterialEditConfigSet* ConfigSet = GetOwningConfigSet();
	if (!IsValid(ConfigSet))
	{
		return Options;
	}

	for (const TPair<FName, TObjectPtr<UCharacterMaterialAppearance>>& AppearancePair : ConfigSet->Appearances)
	{
		const FCharacterTextureSynthesisModelSettings* ModelSettings = UE::CharacterEditTools::TextureSynthesisMappings::Private::GetModelSettings(AppearancePair.Value);
		const UTextureSynthesisConfig* Model = ModelSettings ? ModelSettings->LoadModel() : nullptr;
		const UScriptStruct* InputsStruct = Model ? Model->GetInputsStruct() : nullptr;
		if (!InputsStruct)
		{
			continue;
		}

		for (TFieldIterator<FProperty> FieldIt(InputsStruct); FieldIt; ++FieldIt)
		{
			if (GetMaterialEditParameterTypeOf(*FieldIt).IsSet())
			{
				Options.AddUnique(FieldIt->GetFName());
			}
		}
	}

	Options.Sort(FNameLexicalLess());
	return Options;
}

TArray<FName> UCharacterMaterialEditTextureSynthesisMappings::GetBindingParameterOptions() const
{
	// The parameter type follows the field, which the combobox cannot see, so it offers every writable type.
	using namespace UE::CharacterEditTools::TextureSynthesisMappings::Private;
	return GetSlotParameterOptions(GetParameterBindingSlots(Mappings),
		{ EMaterialParameterType::Scalar, EMaterialParameterType::Vector, EMaterialParameterType::Texture });
}

#undef LOCTEXT_NAMESPACE
