// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tools/MaterialEditing/CharacterMaterialEditConfig.h"

#include "CharacterEditToolsLog.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "Engine/SkinnedAsset.h"
#include "Engine/SkinnedAssetCommon.h"
#include "ICharacterEditToolsEditorModule.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialParameters.h"
#include "Math/Color.h"
#include "StructUtils/InstancedStruct.h"
#include "StructUtils/StructView.h"
#include "Tools/MaterialEditing/CharacterMaterialEditLeafStructRegistry.h"
#include "TextureSynthesisConfig.h"
#include "Tools/MaterialEditing/Mappings/CharacterMaterialEditMapping.h"
#include "Tools/MaterialEditing/Mappings/CharacterMaterialEditTextureSelectionMappings.h"
#include "Tools/MaterialEditing/Mappings/CharacterMaterialEditTextureSynthesisMappings.h"
#include "UObject/UnrealType.h"

#if WITH_EDITOR
#include "MaterialBakeAsset.h"
#include "Misc/DataValidation.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(CharacterMaterialEditConfig)

#define LOCTEXT_NAMESPACE "CharacterMaterialEditConfig"

namespace
{
	/** Reconciles every leaf value under InOutState that has a reconcile hook against InDefaults, descending grouping structs. */
	bool ReconcileLeafValues(FStructView InOutState, FConstStructView InDefaults)
	{
		check(InOutState.IsValid() && InDefaults.IsValid());
		check(InOutState.GetScriptStruct() == InDefaults.GetScriptStruct());

		if (const FCharacterMaterialEditLeafStruct* LeafStruct = FCharacterMaterialEditLeafStructRegistry::Get().Find(InOutState.GetScriptStruct()))
		{
			return LeafStruct->Reconcile && LeafStruct->Reconcile(InOutState, InDefaults);
		}

		bool bChanged = false;
		for (TFieldIterator<FStructProperty> PropertyIt(InOutState.GetScriptStruct()); PropertyIt; ++PropertyIt)
		{
			const FStructProperty* Property = *PropertyIt;
			if (Property->ArrayDim != 1)
			{
				continue;
			}

			const FStructView ChildState(Property->Struct, Property->ContainerPtrToValuePtr<uint8>(InOutState.GetMemory()));
			const FConstStructView ChildDefaults(Property->Struct, Property->ContainerPtrToValuePtr<uint8>(InDefaults.GetMemory()));
			if (ReconcileLeafValues(ChildState, ChildDefaults))
			{
				bChanged = true;
			}
		}
		return bChanged;
	}

	/**
	 * Collects direct-source leaf paths, descending grouping structs and excluding leaf values that are not direct
	 * sources (e.g. selection states). InMetaDataKey
	 * filters leaves (NAME_None = all); metadata filters return no matches when metadata is unavailable.
	 */
	void CollectPropertyPaths(TNotNull<const UScriptStruct*> InStruct, const FName InMetaDataKey, const FString& InPrefix, TArray<FName>& OutPaths)
	{
		for (TFieldIterator<FProperty> PropertyIt(InStruct); PropertyIt; ++PropertyIt)
		{
			const FString PropertyPath = InPrefix.IsEmpty() ? PropertyIt->GetName() : InPrefix + TEXT(".") + PropertyIt->GetName();

			if (const FStructProperty* StructProperty = CastField<FStructProperty>(*PropertyIt))
			{
				const FCharacterMaterialEditLeafStruct* LeafStruct = FCharacterMaterialEditLeafStructRegistry::Get().Find(StructProperty->Struct);
				if (!LeafStruct)
				{
					CollectPropertyPaths(StructProperty->Struct, InMetaDataKey, PropertyPath, OutPaths);
					continue;
				}
				// Values with a mapping kind of their own; neither the value nor its members are direct sources.
				if (!LeafStruct->bDirectSource)
				{
					continue;
				}
			}

#if WITH_METADATA
			const bool bInclude = InMetaDataKey.IsNone() || PropertyIt->HasMetaData(InMetaDataKey);
#else
			const bool bInclude = InMetaDataKey.IsNone();
#endif
			if (bInclude)
			{
				OutPaths.Add(FName(*PropertyPath));
			}
		}
	}

	/** Leaf property paths of InStruct, filtered by InMetaDataKey (NAME_None = all). See CollectPropertyPaths. */
	TArray<FName> GetPropertyNamesWithMetaData(TNotNull<const UScriptStruct*> InStruct, const FName InMetaDataKey)
	{
		TArray<FName> Options;
		CollectPropertyPaths(InStruct, InMetaDataKey, FString(), Options);
		return Options;
	}

	/** Direct-source leaves of InPropertiesStruct for a mapping's PropertyName combobox; empty when null. */
	TArray<FName> CollectDirectMappingPropertyOptions(const UScriptStruct* InPropertiesStruct)
	{
		if (!InPropertiesStruct)
		{
			return TArray<FName>();
		}

		return GetPropertyNamesWithMetaData(InPropertiesStruct, NAME_None);
	}

	/** Collects dot-separated paths to InStruct's float/double leaves -- the scalars a UV channel can drive. */
	void CollectScalarPropertyPaths(TNotNull<const UScriptStruct*> InStruct, const FString& InPrefix, TArray<FName>& OutPaths)
	{
		for (TFieldIterator<FProperty> PropertyIt(InStruct); PropertyIt; ++PropertyIt)
		{
			const FString PropertyPath = InPrefix.IsEmpty() ? PropertyIt->GetName() : InPrefix + TEXT(".") + PropertyIt->GetName();

			if (const FStructProperty* StructProperty = CastField<FStructProperty>(*PropertyIt))
			{
				if (!FCharacterMaterialEditLeafStructRegistry::Get().IsLeafValueStruct(StructProperty->Struct))
				{
					CollectScalarPropertyPaths(StructProperty->Struct, PropertyPath, OutPaths);
					continue;
				}
			}

			if (PropertyIt->IsA<FFloatProperty>() || PropertyIt->IsA<FDoubleProperty>())
			{
				OutPaths.Add(FName(*PropertyPath));
			}
		}
	}

	/** Collects InValueStruct properties as whole values, descending only grouping structs. */
	void CollectStructPropertyPaths(TNotNull<const UScriptStruct*> InStruct, TNotNull<const UScriptStruct*> InValueStruct, const FString& InPrefix,
		TArray<FName>& OutPaths)
	{
		for (TFieldIterator<FProperty> PropertyIt(InStruct); PropertyIt; ++PropertyIt)
		{
			const FStructProperty* StructProperty = CastField<FStructProperty>(*PropertyIt);
			if (!StructProperty || StructProperty->ArrayDim != 1)
			{
				continue;
			}

			const FString PropertyPath = InPrefix.IsEmpty() ? StructProperty->GetName() : InPrefix + TEXT(".") + StructProperty->GetName();
			if (StructProperty->Struct == InValueStruct)
			{
				OutPaths.Add(FName(*PropertyPath));
			}
			else if (!FCharacterMaterialEditLeafStructRegistry::Get().IsLeafValueStruct(StructProperty->Struct))
			{
				CollectStructPropertyPaths(StructProperty->Struct, InValueStruct, PropertyPath, OutPaths);
			}
		}
	}

	/** Returns the dot-separated paths to InStruct's float/double leaves. Empty when null. */
	TArray<FName> CollectScalarPropertyOptions(const UScriptStruct* InStruct)
	{
		TArray<FName> Options;
		if (InStruct)
		{
			CollectScalarPropertyPaths(InStruct, FString(), Options);
		}
		return Options;
	}
}

#if WITH_EDITOR
void UCharacterMaterialEditConfig::PostInitProperties()
{
	Super::PostInitProperties();
	SetupEditorData();
}

void UCharacterMaterialEditConfig::PostLoad()
{
	Super::PostLoad();
	SetupEditorData();
}

void UCharacterMaterialEditConfig::PostDuplicate(bool bDuplicateForPIE)
{
	Super::PostDuplicate(bDuplicateForPIE);
	SetupEditorData();
}

void UCharacterMaterialEditConfig::PostEditImport()
{
	Super::PostEditImport();
	SetupEditorData();
}

void UCharacterMaterialEditConfig::SetupEditorData()
{
	if (IsTemplate() || HasAnyFlags(RF_NeedLoad) || PropertyHierarchy)
	{
		return;
	}
	if (ICharacterEditToolsEditorModule* EditorModule = ICharacterEditToolsEditorModule::Get())
	{
		EditorModule->InitializeHierarchy(this);
	}
}
#endif

bool UCharacterMaterialEditConfig::IsPropertyBagBacked() const
{
	// An empty bag reports false so an unauthored config has no schema.
	const UPropertyBag* BagStruct = CustomPropertiesStruct.GetPropertyBagStruct();
	return BagStruct && !BagStruct->GetPropertyDescs().IsEmpty();
}

bool UCharacterMaterialEditConfig::ReconcileState(FInstancedPropertyBag& InOutState) const
{
	const UPropertyBag* ConfigBagStruct = CustomPropertiesStruct.GetPropertyBagStruct();
	if (!ConfigBagStruct || !InOutState.GetPropertyBagStruct())
	{
		return false;
	}

	const bool bSchemaChanged = InOutState.GetPropertyBagStruct() != ConfigBagStruct;
	if (bSchemaChanged)
	{
		InOutState.MigrateToNewBagInstance(CustomPropertiesStruct);
	}

	// Named texture entries are values, not schema: reconcile their membership even when the bag layout is unchanged.
	const bool bValuesChanged = ReconcileLeafValues(InOutState.GetMutableValue(), CustomPropertiesStruct.GetValue());
	return bSchemaChanged || bValuesChanged;
}

const UScriptStruct* UCharacterMaterialEditConfig::GetPropertiesStruct() const
{
	return CustomPropertiesStruct.GetPropertyBagStruct();
}

TArray<FName> UCharacterMaterialEditConfig::GetPropertyOptions() const
{
	return CollectDirectMappingPropertyOptions(GetPropertiesStruct());
}

TArray<FName> UCharacterMaterialEditConfig::GetScalarFloatOptions() const
{
	return CollectScalarPropertyOptions(GetPropertiesStruct());
}

bool UCharacterMaterialEditConfig::IsLeafValueStruct(const UScriptStruct* InStruct)
{
	return FCharacterMaterialEditLeafStructRegistry::Get().IsLeafValueStruct(InStruct);
}

TArray<FName> UCharacterMaterialEditConfig::GetTextureSelectionOptions() const
{
	return GetStructPropertyOptions(FCharacterMaterialEditTextureSelectionState::StaticStruct());
}

TArray<FName> UCharacterMaterialEditConfig::GetStructPropertyOptions(const UScriptStruct* InValueStruct) const
{
	TArray<FName> Options;
	const UScriptStruct* PropertiesStruct = GetPropertiesStruct();
	if (PropertiesStruct && InValueStruct)
	{
		CollectStructPropertyPaths(PropertiesStruct, InValueStruct, FString(), Options);
	}
	return Options;
}

bool UCharacterMaterialAppearance::CanBake() const
{
#if WITH_EDITOR
	return bAllowBaking && GetBakeAsset() && !BakeBindings.IsEmpty();
#else
	return false;
#endif
}

#if WITH_EDITOR
void FCharacterMaterialReferenceMesh::SyncSlotMaterialsFromMesh()
{
	const USkinnedAsset* SkinnedAsset = Mesh.LoadSynchronous();
	if (!IsValid(SkinnedAsset))
	{
		return;
	}

	// Keep existing assignments; seed new slots from the reference asset's materials.
	TMap<FName, TSoftObjectPtr<UMaterialInterface>> NewSlotMaterials;
	for (const FSkeletalMaterial& SkeletalMaterial : SkinnedAsset->GetMaterials())
	{
		// Edits land on the first slot of a name, so a later slot of the same name must not replace its material.
		if (NewSlotMaterials.Contains(SkeletalMaterial.MaterialSlotName))
		{
			continue;
		}

		const TSoftObjectPtr<UMaterialInterface>* ExistingMaterial = SlotMaterials.Find(SkeletalMaterial.MaterialSlotName);
		NewSlotMaterials.Add(
			SkeletalMaterial.MaterialSlotName,
			ExistingMaterial ? *ExistingMaterial : TSoftObjectPtr<UMaterialInterface>(SkeletalMaterial.MaterialInterface));
	}
	SlotMaterials = MoveTemp(NewSlotMaterials);
}

void UCharacterMaterialEditConfigSet::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	// Re-seed slot keys from the mesh. Syncing every entry is cheap and avoids identifying which one changed.
	if (PropertyChangedEvent.GetPropertyName() == GET_MEMBER_NAME_CHECKED(FCharacterMaterialReferenceMesh, Mesh))
	{
		for (TPair<FName, FCharacterMaterialReferenceMesh>& MeshPair : ReferenceMeshes)
		{
			MeshPair.Value.SyncSlotMaterialsFromMesh();
		}
	}

	// A new map entry starts with no object. There is only one class to pick, so create it.
	if (PropertyChangedEvent.GetMemberPropertyName() == GET_MEMBER_NAME_CHECKED(UCharacterMaterialEditConfigSet, Appearances))
	{
		for (TPair<FName, TObjectPtr<UCharacterMaterialAppearance>>& AppearancePair : Appearances)
		{
			if (!AppearancePair.Value)
			{
				AppearancePair.Value = NewObject<UCharacterMaterialAppearance>(this, NAME_None, RF_Transactional);
			}
		}
	}
	else if (PropertyChangedEvent.GetMemberPropertyName() == GET_MEMBER_NAME_CHECKED(UCharacterMaterialEditConfigSet, MaterialOverrides))
	{
		for (TPair<FName, TObjectPtr<UCharacterMaterialEditOverrideConfig>>& OverridePair : MaterialOverrides)
		{
			if (!OverridePair.Value)
			{
				OverridePair.Value = NewObject<UCharacterMaterialEditOverrideConfig>(this, NAME_None, RF_Transactional);
			}
		}
	}
}

void UCharacterMaterialAppearance::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	// A new array element starts with no object. There is only one class to pick, so create it.
	if (PropertyChangedEvent.GetMemberPropertyName() == GET_MEMBER_NAME_CHECKED(UCharacterMaterialAppearance, MaterialSets))
	{
		for (TObjectPtr<UCharacterMaterialAppearanceSet>& MaterialSet : MaterialSets)
		{
			if (!MaterialSet)
			{
				MaterialSet = NewObject<UCharacterMaterialAppearanceSet>(this, NAME_None, RF_Transactional);
			}
		}
	}

	// Enabling baking starts with an empty bake asset to configure. Disabling keeps it, so re-enabling restores it.
	if (PropertyChangedEvent.GetMemberPropertyName() == GET_MEMBER_NAME_CHECKED(UCharacterMaterialAppearance, bAllowBaking)
		&& bAllowBaking
		&& !BakeAsset)
	{
		BakeAsset = NewObject<UMaterialBakeAsset>(this, NAME_None, RF_Transactional);
	}

	// The options follow the model's options struct.
	if (PropertyChangedEvent.GetMemberPropertyName() == GET_MEMBER_NAME_CHECKED(UCharacterMaterialAppearance, TextureSynthesis)
		&& PropertyChangedEvent.GetPropertyName() == GET_MEMBER_NAME_CHECKED(FCharacterTextureSynthesisModelSettings, Model))
	{
		TextureSynthesis.SyncOptions(TextureSynthesis.LoadModel());
	}

	// An entry bakes from one slot's material, so slots sharing an entry all get the first slot's look.
	if (PropertyChangedEvent.GetMemberPropertyName() == GET_MEMBER_NAME_CHECKED(UCharacterMaterialAppearance, BakeBindings))
	{
		TSet<FName> EntryNames;
		for (const FCharacterMaterialBakeBinding& Binding : BakeBindings)
		{
			bool bIsAlreadyBound = false;
			EntryNames.Add(Binding.EntryName, &bIsAlreadyBound);
			if (bIsAlreadyBound && !Binding.EntryName.IsNone())
			{
				UE_LOGF(LogCharacterEditTools, Warning,
					"Material edit tool: bake entry '%ls' is bound to several slots of '%ls'; each bake uses the first one's material values for all of them",
					*Binding.EntryName.ToString(), *GetPathName());
			}
		}
	}
}

TArray<FName> UCharacterMaterialAppearance::GetMeshNameOptions() const
{
	TArray<FName> MeshNames;
	if (const UCharacterMaterialEditConfigSet* ConfigSet = GetTypedOuter<UCharacterMaterialEditConfigSet>())
	{
		ConfigSet->ReferenceMeshes.GenerateKeyArray(MeshNames);
	}

	return MeshNames;
}

UMaterialBakeAsset* UCharacterMaterialAppearance::GetBakeAsset() const
{
	return Cast<UMaterialBakeAsset>(BakeAsset);
}

TArray<FName> UCharacterMaterialAppearance::GetBakeEntryNames() const
{
	TArray<FName> EntryNames;
	if (const UMaterialBakeAsset* MaterialBakeAsset = GetBakeAsset())
	{
		for (const FMaterialBakeEntry& Entry : MaterialBakeAsset->Entries)
		{
			if (!Entry.Name.IsNone())
			{
				EntryNames.Add(Entry.Name);
			}
		}
	}

	return EntryNames;
}

#endif

bool FCharacterMaterialReferenceMesh::ResolveMaterialSlots(TConstArrayView<FSkeletalMaterial> InMaterials, const FString& InSourceName,
	FName InReferenceMeshName, TMap<FName, FName>& OutResolvedSlots) const
{
	OutResolvedSlots.Reset();
	TMap<FName, FName> ResolvedSlots;
	if (SlotReferenceMode == ECharacterMaterialSlotReferenceMode::SlotNames)
	{
		for (const FSkeletalMaterial& Material : InMaterials)
		{
			const FName SlotName = Material.MaterialSlotName;
			// No logical slot can address an unnamed slot, so it must not stop the named slots from resolving.
			if (SlotName.IsNone())
			{
				UE_LOGF(LogCharacterEditTools, Verbose,
					"Material source '%ls' (reference key '%ls'): skipping a material slot with no name.",
					*InSourceName, *InReferenceMeshName.ToString());
				continue;
			}
			// Slot writes look slots up by name and land on the first match, so the later duplicates are unreachable;
			// skipping them keeps the rest of the mesh editable.
			if (ResolvedSlots.Contains(SlotName))
			{
				UE_LOGF(LogCharacterEditTools, Warning,
					"Material source '%ls' (reference key '%ls'): multiple material slots share the name '%ls'; only the first receives material edits.",
					*InSourceName, *InReferenceMeshName.ToString(), *SlotName.ToString());
				continue;
			}
			ResolvedSlots.Add(SlotName, SlotName);
		}

		OutResolvedSlots = MoveTemp(ResolvedSlots);
		return true;
	}

	for (const TPair<FName, int32>& Slot : SlotIndices)
	{
		if (!SlotMaterials.Contains(Slot.Key))
		{
			UE_LOGF(LogCharacterEditTools, Error,
				"Material source '%ls' (reference key '%ls'): slot index entry '%ls' has no corresponding Slot Materials entry.",
				*InSourceName, *InReferenceMeshName.ToString(), *Slot.Key.ToString());
			return false;
		}
	}

	TMap<int32, FName> UsedIndices;
	for (const TPair<FName, TSoftObjectPtr<UMaterialInterface>>& Slot : SlotMaterials)
	{
		const int32* SlotIndex = SlotIndices.Find(Slot.Key);
		if (!SlotIndex)
		{
			UE_LOGF(LogCharacterEditTools, Error,
				"Material source '%ls' (reference key '%ls'): no material slot index configured for logical slot '%ls'.",
				*InSourceName, *InReferenceMeshName.ToString(), *Slot.Key.ToString());
			return false;
		}
		if (!InMaterials.IsValidIndex(*SlotIndex))
		{
			UE_LOGF(LogCharacterEditTools, Error,
				"Material source '%ls' (reference key '%ls'): material slot index %d for logical slot '%ls' is outside the asset's %d material slots.",
				*InSourceName, *InReferenceMeshName.ToString(), *SlotIndex, *Slot.Key.ToString(), InMaterials.Num());
			return false;
		}
		if (const FName* ExistingSlot = UsedIndices.Find(*SlotIndex))
		{
			UE_LOGF(LogCharacterEditTools, Error,
				"Material source '%ls' (reference key '%ls'): logical slots '%ls' and '%ls' both target material slot index %d.",
				*InSourceName, *InReferenceMeshName.ToString(), *ExistingSlot->ToString(), *Slot.Key.ToString(), *SlotIndex);
			return false;
		}

		const FName ActualSlotName = InMaterials[*SlotIndex].MaterialSlotName;
		if (ActualSlotName.IsNone())
		{
			UE_LOGF(LogCharacterEditTools, Error,
				"Material source '%ls' (reference key '%ls'): material slot index %d has no name; logical slots require named slots.",
				*InSourceName, *InReferenceMeshName.ToString(), *SlotIndex);
			return false;
		}
		for (int32 OtherIndex = 0; OtherIndex < InMaterials.Num(); ++OtherIndex)
		{
			if (OtherIndex != *SlotIndex && InMaterials[OtherIndex].MaterialSlotName == ActualSlotName)
			{
				UE_LOGF(LogCharacterEditTools, Error,
					"Material source '%ls' (reference key '%ls'): material slots %d and %d share the name '%ls'; name-keyed consumers cannot target them independently by index.",
					*InSourceName, *InReferenceMeshName.ToString(), *SlotIndex, OtherIndex, *ActualSlotName.ToString());
				return false;
			}
		}

		UsedIndices.Add(*SlotIndex, Slot.Key);
		ResolvedSlots.Add(Slot.Key, ActualSlotName);
	}

	OutResolvedSlots = MoveTemp(ResolvedSlots);
	return true;
}

TArray<FName> UCharacterMaterialAppearanceSet::GetReferenceMeshNames() const
{
	TArray<FName> MeshNames;
	if (const UCharacterMaterialEditConfigSet* ConfigSet = GetTypedOuter<UCharacterMaterialEditConfigSet>())
	{
		ConfigSet->ReferenceMeshes.GenerateKeyArray(MeshNames);
	}

	return MeshNames;
}

TArray<FName> UCharacterMaterialAppearanceSet::GetMeshMaterialSlots() const
{
	const UCharacterMaterialEditConfigSet* ConfigSet = GetTypedOuter<UCharacterMaterialEditConfigSet>();
	return ConfigSet ? ConfigSet->GetReferenceMeshSlotNames(MeshName) : TArray<FName>();
}

TArray<FName> UCharacterMaterialEditOverrideConfig::GetMaterialSlotOptions() const
{
	const UCharacterMaterialEditConfigSet* ConfigSet = GetTypedOuter<UCharacterMaterialEditConfigSet>();
	if (!ConfigSet)
	{
		return TArray<FName>();
	}

	// The mesh is the key this config is stored under, so find it by identity.
	for (const TPair<FName, TObjectPtr<UCharacterMaterialEditOverrideConfig>>& OverridePair : ConfigSet->MaterialOverrides)
	{
		if (OverridePair.Value == this)
		{
			return ConfigSet->GetReferenceMeshSlotNames(OverridePair.Key);
		}
	}

	return TArray<FName>();
}

TArray<FName> UCharacterMaterialEditOverrideConfig::GetAppearanceOptions() const
{
	TArray<FName> AppearanceNames;
	if (const UCharacterMaterialEditConfigSet* ConfigSet = GetTypedOuter<UCharacterMaterialEditConfigSet>())
	{
		ConfigSet->Appearances.GenerateKeyArray(AppearanceNames);
	}

	return AppearanceNames;
}

TArray<FName> UCharacterMaterialEditOverrideConfig::GetMaterialParameterOptions() const
{
	TArray<FName> ParameterNames;

#if WITH_EDITORONLY_DATA
	const EMaterialParameterType ParameterTypes[] = { EMaterialParameterType::Scalar, EMaterialParameterType::Vector, EMaterialParameterType::Texture };
	for (const FCharacterMaterialEditOverride& Override : Overrides)
	{
		const UMaterialInterface* ReferenceMaterial = Override.ReferenceMaterial.LoadSynchronous();
		if (!ReferenceMaterial)
		{
			continue;
		}

		for (const EMaterialParameterType ParameterType : ParameterTypes)
		{
			TArray<FMaterialParameterInfo> ParameterInfos;
			TArray<FGuid> ParameterIds;
			ReferenceMaterial->GetAllParameterInfoOfType(ParameterType, ParameterInfos, ParameterIds);
			for (const FMaterialParameterInfo& ParameterInfo : ParameterInfos)
			{
				ParameterNames.AddUnique(ParameterInfo.Name);
			}
		}
	}

	ParameterNames.Sort(FNameLexicalLess());
#endif

	return ParameterNames;
}

TArray<FText> UCharacterMaterialEditConfigSet::ValidateTextureSynthesis() const
{
	TArray<FText> Errors;
	bool bAnyTextureSynthesis = false;
	for (const TPair<FName, TObjectPtr<UCharacterMaterialAppearance>>& AppearancePair : Appearances)
	{
		const UCharacterMaterialAppearance* Appearance = AppearancePair.Value;
		if (IsValid(Appearance) && Appearance->bUseTextureSynthesis)
		{
			bAnyTextureSynthesis = true;
			Appearance->TextureSynthesis.Validate(AppearancePair.Key, Errors);
		}
	}

	FName InputsConfigName;
	if (const UCharacterMaterialEditTextureSynthesisMappings* SynthesisMappings = UCharacterMaterialEditTextureSynthesisMappings::Find(this, InputsConfigName))
	{
		SynthesisMappings->Validate(Errors);
	}
	else if (bAnyTextureSynthesis)
	{
		Errors.Add(LOCTEXT("NoTextureSynthesisMapping", "Appearances allow texture synthesis, but no material edit config holds a texture synthesis mapping."));
	}
	return Errors;
}

#if WITH_EDITOR
EDataValidationResult UCharacterMaterialEditConfigSet::IsDataValid(FDataValidationContext& Context) const
{
	EDataValidationResult Result = Super::IsDataValid(Context);
	const TArray<FText> Errors = ValidateTextureSynthesis();
	for (const FText& Error : Errors)
	{
		Context.AddError(Error);
	}
	return Errors.IsEmpty() ? Result : EDataValidationResult::Invalid;
}

EDataValidationResult UCharacterMaterialAppearance::IsDataValid(FDataValidationContext& Context) const
{
	EDataValidationResult Result = Super::IsDataValid(Context);

	const UCharacterMaterialEditConfigSet* ConfigSet = GetTypedOuter<UCharacterMaterialEditConfigSet>();
	const FName* AppearanceName = ConfigSet ? ConfigSet->Appearances.FindKey(const_cast<UCharacterMaterialAppearance*>(this)) : nullptr;
	TArray<FText> Errors;

	// The config is the tattoo builder itself (its surfaces, presets and limits): without it no tattoo maps can be made. A set path
	// can still point at a deleted or broken asset, so it is loaded.
	if (bUseTattooBuilder && TattooBuilder.Config.IsNull())
	{
		Errors.Add(FText::Format(LOCTEXT("TattooBuilderWithoutConfig", "Appearance '{0}' uses the tattoo builder but has no Tattoo Builder config."),
			FText::FromName(AppearanceName ? *AppearanceName : GetFName())));
	}
	else if (bUseTattooBuilder && !TattooBuilder.LoadConfig())
	{
		Errors.Add(FText::Format(LOCTEXT("TattooBuilderConfigNotLoaded", "Appearance '{0}' uses Tattoo Builder config '{1}', which is missing or fails to load."),
			FText::FromName(AppearanceName ? *AppearanceName : GetFName()), FText::FromString(TattooBuilder.Config.ToString())));
	}

	if (bUseTextureSynthesis)
	{
		TextureSynthesis.Validate(AppearanceName ? *AppearanceName : GetFName(), Errors);

		// The mapping entry that applies to the appearance completes its texture synthesis, so its problems are the appearance's too.
		FName InputsConfigName;
		const UCharacterMaterialEditTextureSynthesisMappings* SynthesisMappings = AppearanceName ? UCharacterMaterialEditTextureSynthesisMappings::Find(ConfigSet, InputsConfigName) : nullptr;
		if (SynthesisMappings)
		{
			SynthesisMappings->ValidateAppearance(*AppearanceName, TextureSynthesis, Errors);
		}
	}

	for (const FText& Error : Errors)
	{
		Context.AddError(Error);
	}
	return Errors.IsEmpty() ? Result : EDataValidationResult::Invalid;
}
#endif

UCharacterMaterialEditConfig* UCharacterMaterialEditConfigSet::FindConfig(FName InToolName) const
{
	const TObjectPtr<UCharacterMaterialEditConfig>* FoundConfig = Configs.Find(InToolName);
	return FoundConfig ? *FoundConfig : nullptr;
}

const UCharacterMaterialAppearance* UCharacterMaterialEditConfigSet::FindAppearance(FName InName) const
{
	const TObjectPtr<UCharacterMaterialAppearance>* FoundAppearance = Appearances.Find(InName);
	return FoundAppearance ? *FoundAppearance : nullptr;
}

void UCharacterMaterialEditConfigSet::LogOverlappingConfigs() const
{
	TMap<FName, TArray<FCharacterMaterialEditParameterTarget>> WrittenByConfig;
	for (const TPair<FName, TObjectPtr<UCharacterMaterialEditConfig>>& ConfigPair : Configs)
	{
		if (!ConfigPair.Value)
		{
			continue;
		}

		TArray<FCharacterMaterialEditParameterTarget>& Written = WrittenByConfig.Add(ConfigPair.Key);
		for (const UCharacterMaterialEditMapping* Mapping : ConfigPair.Value->Mappings)
		{
			if (Mapping)
			{
				Mapping->GetWrittenParameters(Written);
			}
		}
	}

	TArray<FName> ConfigNames;
	WrittenByConfig.GenerateKeyArray(ConfigNames);
	for (int32 FirstIndex = 0; FirstIndex < ConfigNames.Num(); ++FirstIndex)
	{
		for (int32 SecondIndex = FirstIndex + 1; SecondIndex < ConfigNames.Num(); ++SecondIndex)
		{
			const TArray<FCharacterMaterialEditParameterTarget>& SecondWritten = WrittenByConfig[ConfigNames[SecondIndex]];
			for (const FCharacterMaterialEditParameterTarget& Target : WrittenByConfig[ConfigNames[FirstIndex]])
			{
				if (!Target.Parameter.IsNone() && SecondWritten.Contains(Target))
				{
					UE_LOGF(LogCharacterEditTools, Warning,
						"Material edit config set '%ls': configs '%ls' and '%ls' both write parameter '%ls' on '%ls' slot '%ls'; the one applied later wins.",
						*GetName(), *ConfigNames[FirstIndex].ToString(), *ConfigNames[SecondIndex].ToString(),
						*Target.Parameter.ToString(), *Target.Slot.MeshName.ToString(), *Target.Slot.MaterialSlotName.ToString());
				}
			}
		}
	}
}

TArray<FName> UCharacterMaterialEditConfigSet::GetReferenceMeshSlotNames(FName InMeshName) const
{
	TArray<FName> SlotNames;
	const FCharacterMaterialReferenceMesh* ReferenceMesh = ReferenceMeshes.Find(InMeshName);
	if (!ReferenceMesh)
	{
		return SlotNames;
	}

#if WITH_EDITOR
	// The cached keys only refresh when Mesh is edited, so a reimport that adds a slot would not show up. Slot names
	// are the mesh's own only in SlotNames mode; index mode keys are logical names the mesh doesn't hold.
	const USkinnedAsset* SkinnedAsset = ReferenceMesh->SlotReferenceMode == ECharacterMaterialSlotReferenceMode::SlotNames
		? ReferenceMesh->Mesh.LoadSynchronous()
		: nullptr;
	if (IsValid(SkinnedAsset))
	{
		for (const FSkeletalMaterial& SkeletalMaterial : SkinnedAsset->GetMaterials())
		{
			SlotNames.AddUnique(SkeletalMaterial.MaterialSlotName);
		}
		return SlotNames;
	}
#endif

	ReferenceMesh->SlotMaterials.GenerateKeyArray(SlotNames);
	return SlotNames;
}

TArray<FName> UCharacterMaterialEditConfigSet::GetReferenceMeshNames() const
{
	TArray<FName> MeshNames;
	ReferenceMeshes.GenerateKeyArray(MeshNames);
	return MeshNames;
}

TArray<FName> UCharacterMaterialEditConfigSet::GetAppearanceNames() const
{
	TArray<FName> AppearanceNames;
	Appearances.GenerateKeyArray(AppearanceNames);
	return AppearanceNames;
}

#undef LOCTEXT_NAMESPACE
