// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The material part of the mesh component's entity metadata readers (editor only):
//   - the slot materials and parameters read from a composed record (BuildMeshComponentMaterials);
//   - the material instances the runtime would build from them (BuildMaterialInstances).
// Copies of the runtime's material reflection (VerseMaterialReflection, verse::material) are in UE::EntityMetaData::MaterialReflectionMirror.

#include "MetaData/MeshComponentMetaDataMaterials.h"
#include "MetaData/MeshComponentMetaData.h"
#include "MetaData/MeshComponentMetaDataInternal.h"

#if WITH_EDITORONLY_DATA

#include "Assets/AssetTypes.h"
#include "Assets/VerseMaterialReflection.h"
#include "Colors/VerseColor.h"
#include "Engine/Texture.h"
#include "HAL/IConsoleManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "MeshEntityComponent.h"
#include "PropertyInterface/VerseReplicatedPropertyBundle.h"
#include "MeshEntityComponentImpl_Mass.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "MetaData/MeshMaterialSlots.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "MetaData/Rules/EntityMetaDataRecordRules.h"
#include "MetaData/MeshComponentMetaDataMaterialsInternal.h"
#include "MetaData/MeshComponentMetaDataReaders.h"
#include "MetaData/Record/EntityMetaDataAssetPaths.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMVerseClass.h"

namespace UE::EntityMetaData
{

using MaterialReflectionMirror::GetMaterialParameterName;
using MaterialReflectionMirror::IsMaterialParameterProperty;

/** Loads the object a path names, if it is not in memory already. */
template <typename T>
static T* LoadRecordedPath(const FSoftObjectPath& InPath)
{
	if (InPath.IsNull())
	{
		return nullptr;
	}
	if (UObject* Resolved = InPath.ResolveObject())
	{
		return Cast<T>(Resolved);
	}
	return Cast<T>(InPath.TryLoad());
}

/**
 * The asset path a recorded field holds.
 *
 * Results:
 *   - a soft object reference: recorded as it is;
 *   - a Verse asset subobject, recorded as its value (a generated struct holding the asset's path, GetAssetPathValue): its path as loaded
 *     at any depth;
 *   - empty otherwise.
 */
static FSoftObjectPath GetRecordedAssetPath(const FProperty& InField, const void* InValue)
{
	if (const FSoftObjectProperty* Path = CastField<FSoftObjectProperty>(&InField))
	{
		return Path->GetPropertyValue(InValue).ToSoftObjectPath();
	}
	const FStructProperty* Struct = CastField<FStructProperty>(&InField);
	return Struct != nullptr && Struct->Struct != nullptr ? Record::GetAssetPathValue(*Struct->Struct, InValue) : FSoftObjectPath();
}

FName MaterialReflectionMirror::GetMaterialParameterName(const FProperty& InField)
{
	const FName PublicName = verse::MaterialReflection::GetAccessorStoragePublicName(&InField);
	return PublicName.IsNone() ? ::Verse::Names::UEPropToVerseFName(InField.GetFName()) : PublicName;
}

bool MaterialReflectionMirror::IsMaterialParameterProperty(const FProperty& InProperty)
{
	if (CastField<FDoubleProperty>(&InProperty) != nullptr)
	{
		return true;
	}
	if (const FStructProperty* StructProperty = CastField<FStructProperty>(&InProperty))
	{
		const FName StructName = StructProperty->Struct != nullptr ? StructProperty->Struct->GetFName() : NAME_None;
		return StructName == StaticStruct<verse::color>()->GetFName() || StructName == StaticStruct<verse::color_alpha>()->GetFName();
	}
	if (const FObjectProperty* ObjectProperty = CastField<FObjectProperty>(&InProperty))
	{
		return ObjectProperty->PropertyClass == verse::texture::StaticClass();
	}
	return false;
}

void MaterialReflectionMirror::GetPropertyBundleFields(const UClass& InWrapperClass, TArray<FName>& OutFields)
{
	OutFields.Reset();
	for (TFieldIterator<FObjectProperty> It(&InWrapperClass); It; ++It)
	{
		if (It->PropertyClass != nullptr && It->PropertyClass->IsChildOf(verse::replicated_property_bundle::StaticClass()))
		{
			OutFields.Add(It->GetFName());
		}
	}
}

/**
 * The alpha rule of the parameter InParameterName of the material wrapper class InWrapperClass (null when unknown).
 *
 * Results:
 *   - bOutColorWithoutAlpha: the parameter is a color without alpha (the runtime's alpha rule applies to those);
 *   - bOutPreserveAlpha: its property asks to keep the material's alpha.
 *
 * Why the wrapper class's field: the property is the field that sets the parameter (GetMaterialParameterName), as the runtime takes the
 * rule from that field.
 *
 * Edge cases:
 *   - a parameter stored behind accessors is found by its storage property, whose name is not the parameter's;
 *   - several color fields set the same parameter (interfaces sharing a public name): the runtime writes each in field order and the last
 *     wins, so the rule is the last such field's, none when that field is a color with alpha.
 */
static void GetColorAlphaRule(const UClass* InWrapperClass, FName InParameterName, bool& bOutColorWithoutAlpha, bool& bOutPreserveAlpha)
{
	bOutColorWithoutAlpha = false;
	bOutPreserveAlpha = false;
	if (InWrapperClass == nullptr)
	{
		return;
	}
	const FStructProperty* LastColorField = nullptr;
	for (TFieldIterator<FProperty> It(InWrapperClass); It; ++It)
	{
		const FStructProperty* Struct = CastField<FStructProperty>(*It);
		if (Struct != nullptr && Struct->Struct != nullptr && IsMaterialParameterProperty(*Struct) && GetMaterialParameterName(*Struct) == InParameterName)
		{
			LastColorField = Struct;
		}
	}
	if (LastColorField != nullptr && LastColorField->Struct->GetFName() == StaticStruct<verse::color>()->GetFName())
	{
		bOutColorWithoutAlpha = true;
		bOutPreserveAlpha = verse::MaterialReflection::ShouldPreserveColorAlpha(LastColorField);
	}
}

/**
 * Whether the runtime gives a wrapper of InWrapperClass its own material instance (verse::material's constructor).
 *
 * Results, true when:
 *   - Verse.Material.AlwaysUseMIDs is set;
 *   - or a Verse class between InWrapperClass and verse::material declares a property.
 * The wrapper then draws its MID, over its material (parentless when it has none), even with no recorded parameter.
 */
static bool DoesWrapperClassUseMID(const UClass& InWrapperClass)
{
	// Looked up once: the runtime's variable is registered by the VerseAssets module, loaded before any material wrapper exists
	static const IConsoleVariable* AlwaysUseMIDs = IConsoleManager::Get().FindConsoleVariable(TEXT("Verse.Material.AlwaysUseMIDs"));
	if (AlwaysUseMIDs != nullptr && AlwaysUseMIDs->GetBool())
	{
		return true;
	}
	for (const UVerseClass* Class = Cast<UVerseClass>(&InWrapperClass); Class != nullptr && Class != verse::material::StaticClass(); Class = Cast<UVerseClass>(Class->GetSuperClass()))
	{
		if (TFieldIterator<FProperty>(Class, EFieldIteratorFlags::ExcludeSuper))
		{
			return true;
		}
	}
	return false;
}

/**
 * The MID the runtime builds for the slot's wrapper (verse::material::InitializeMID).
 *
 * Results:
 *   - over the slot's material, with every slot parameter set;
 *   - with no material (InSlotMaterial null): a MID with no parent and no parameters, as the runtime leaves it.
 */
static UMaterialInstanceDynamic* MakeSlotMID(const FEntityMetaDataMeshMaterialSlot& InSlot, UMaterialInterface* InSlotMaterial, UObject* InOuter)
{
	UMaterialInstanceDynamic* MID = UMaterialInstanceDynamic::Create(InSlotMaterial, InOuter != nullptr ? InOuter : GetTransientPackage());
	// Never saved with its outer (the reader may be given a persistent one), as verse::material flags the live component's instances
	MID->SetFlags(RF_Transient | RF_DuplicateTransient);
	// The runtime initializes the MID and sets its parameters only over a loaded material; a parentless MID draws the default surface
	// material (UMaterialInstance::GetMaterial)
	if (InSlotMaterial == nullptr)
	{
		return MID;
	}
	for (const TPair<FName, double>& Parameter : InSlot.ScalarParameters)
	{
		MID->SetScalarParameterValue(Parameter.Key, float(Parameter.Value));
	}
	// A color without alpha writes 1, or keeps the material's when the content asks, through the runtime's own function.
	//   - the class is found in memory, following class redirects as loading does: the slot has values only when its generated struct was
	//     made from that class;
	//   - when the class is unknown, no rule applies, as the runtime applies none to an unknown property.
	const UClass* WrapperClass = Generated::FindClassOfPath(InSlot.MaterialClass);
	for (const TPair<FName, FLinearColor>& Parameter : InSlot.ColorParameters)
	{
		FLinearColor Color = Parameter.Value;
		bool bColorWithoutAlpha = false;
		bool bPreserveAlpha = false;
		GetColorAlphaRule(WrapperClass, Parameter.Key, bColorWithoutAlpha, bPreserveAlpha);
		if (bColorWithoutAlpha)
		{
			verse::MaterialReflection::ConditionallySetColorAlphaFromMaterial(MID, bPreserveAlpha, Parameter.Key, Color);
		}
		MID->SetVectorParameterValue(Parameter.Key, Color);
	}
	for (const TPair<FName, FSoftObjectPath>& Parameter : InSlot.TextureParameters)
	{
		if (UTexture* Texture = LoadRecordedPath<UTexture>(Parameter.Value))
		{
			MID->SetTextureParameterValue(Parameter.Key, Texture);
		}
	}
	return MID;
}

/**
 * Adds the texture parameter InParameterName at InPath to OutSlot.
 *
 * Edge case: several fields set the same parameter and a later one holds no texture: the earlier texture is kept, as MakeSlotMID and the
 * runtime skip a null texture and leave the parameter at the value set before it.
 */
static void AddTextureParameter(FName InParameterName, const FSoftObjectPath& InPath, FEntityMetaDataMeshMaterialSlot& OutSlot)
{
	if (InPath.IsNull() && OutSlot.TextureParameters.Contains(InParameterName))
	{
		return;
	}
	OutSlot.TextureParameters.Add(InParameterName, InPath);
}

/**
 * Adds one parameter of a material wrapper's value (a field of its generated struct) to OutSlot, by kind, at its value.
 *
 * Results:
 *   - a scalar;
 *   - a color (with alpha 1 for a color without alpha);
 *   - a texture (its path; an empty path does not replace a texture an earlier field of the same parameter set, AddTextureParameter);
 *   - a field of another kind adds nothing.
 */
static void AddMaterialParameter(const FProperty& InField, const void* InValue, FEntityMetaDataMeshMaterialSlot& OutSlot)
{
	const FName ParameterName = MaterialReflectionMirror::GetMaterialParameterName(InField);
	if (const FDoubleProperty* Scalar = CastField<FDoubleProperty>(&InField))
	{
		OutSlot.ScalarParameters.Add(ParameterName, Scalar->GetPropertyValue(InValue));
	}
	else if (const FStructProperty* Struct = CastField<FStructProperty>(&InField); Struct != nullptr && Struct->Struct != nullptr)
	{
		// Compared by name, as the runtime compares them (VerseMaterialReflection's SetMaterialParametersFromProperty)
		if (Struct->Struct->GetFName() == StaticStruct<verse::color>()->GetFName())
		{
			OutSlot.ColorParameters.Add(ParameterName, verse::Colors::ToFLinearColor(*static_cast<const verse::color*>(InValue)));
		}
		else if (Struct->Struct->GetFName() == StaticStruct<verse::color_alpha>()->GetFName())
		{
			OutSlot.ColorParameters.Add(ParameterName, verse::Colors::ToFLinearColor(*static_cast<const verse::color_alpha*>(InValue)));
		}
		else
		{
			// A texture parameter holding a Verse texture subobject, recorded as its value
			AddTextureParameter(ParameterName, GetRecordedAssetPath(InField, InValue), OutSlot);
		}
	}
	else if (CastField<FSoftObjectProperty>(&InField) != nullptr)
	{
		// A texture parameter, recorded as the texture's path
		AddTextureParameter(ParameterName, GetRecordedAssetPath(InField, InValue), OutSlot);
	}
}

bool Read::IsMeshMaterialField(const UClass& InMeshComponentClass, FName InField)
{
	const FProperty* Property = InMeshComponentClass.FindPropertyByName(InField);
	return Property != nullptr && UE::SceneGraph::MeshMaterialSlots::IsSlotField(*Property);
}

bool Read::BuildMeshComponentMaterials(const FEntityMetaDataComposedRecord& InRecord, FEntityMetaDataMeshComponentMaterials& Out)
{
	Out = FEntityMetaDataMeshComponentMaterials();
	// A class that draws a mesh of its own (DrawsMeshAsset false) gets the slots the record holds: the "MeshMaterials" reader reads such a
	// class Unavailable before this runs (DrawsMeshAsset, SetMeshNotFromAsset)
	const FEntityMetaDataComposedComponent* Component = InRecord.FindComponentOfKeyType<verse::mesh_component>();
	if (Component == nullptr || Component->Class == nullptr || Component->Payload.GetScriptStruct() == nullptr)
	{
		return false;
	}
	const FEntityMetaDataComponentHeader* Header = Component->Header.GetPtrOrNull();
	const FName AssetPathField = Generated::GetAssetPathFieldName();
	for (const FProperty* SlotField : Generated::GetSubObjectFields(*Component->Class))
	{
		if (!UE::SceneGraph::MeshMaterialSlots::IsSlotField(*SlotField))
		{
			continue;
		}
		// The slot's wrapper is the subobject at the slot field's path; an empty slot has none
		const FEntityMetaDataRecordPath SlotPath(SlotField->GetFName());
		const UScriptStruct* WrapperType = nullptr;
		const void* WrapperValue = Component->FindSubObjectValue(SlotPath, &WrapperType);
		if (WrapperValue == nullptr || WrapperType == nullptr)
		{
			continue;
		}
		FEntityMetaDataMeshMaterialSlot& Slot = Out.Slots.AddDefaulted_GetRef();
		// The slot's Verse name as the live component reads it (mesh_component's slot lookup decodes the field name the same way): not
		// Rules::GetVerseNameOfRecordKey, which also strips an accessor's "__Internal" suffix, so a slot named so would map to another slot
		Slot.SlotName = ::Verse::Names::UEPropToVerseFName(SlotField->GetFName());
		Slot.Material = Record::GetAssetPathValue(*WrapperType, WrapperValue);
		if (const FSoftClassPath* WrapperClass = Header != nullptr ? Header->FindSubObjectClassPath(SlotPath) : nullptr)
		{
			Slot.MaterialClass = *WrapperClass;
		}
		for (TFieldIterator<FProperty> It(WrapperType); It; ++It)
		{
			if (It->GetFName() != AssetPathField)
			{
				AddMaterialParameter(**It, It->ContainerPtrToValuePtr<void>(WrapperValue), Slot);
			}
		}
	}
	return true;
}

void Read::GetUnrecordedMaterialParameterFields(const FEntityMetaDataComposedRecord& InRecord, TArray<FEntityMetaDataRecordPath>& OutFields)
{
	OutFields.Reset();
	const FEntityMetaDataComposedComponent* Component = InRecord.FindComponentOfKeyType<verse::mesh_component>();
	if (Component == nullptr || Component->Class == nullptr || Component->Payload.GetScriptStruct() == nullptr)
	{
		return;
	}
	const FEntityMetaDataComponentHeader* Header = Component->Header.GetPtrOrNull();
	TArray<FName> BundleFields;
	for (const FProperty* SlotField : Generated::GetSubObjectFields(*Component->Class))
	{
		if (!UE::SceneGraph::MeshMaterialSlots::IsSlotField(*SlotField))
		{
			continue;
		}
		// The slot's wrapper, as BuildMeshComponentMaterials finds it; an empty slot has none
		const FEntityMetaDataRecordPath SlotPath(SlotField->GetFName());
		const UScriptStruct* WrapperType = nullptr;
		if (Component->FindSubObjectValue(SlotPath, &WrapperType) == nullptr || WrapperType == nullptr)
		{
			continue;
		}
		// The wrapper's class as compose decided it, else its generated struct's source class: in memory either way when the slot has values
		const FSoftClassPath* WrapperClassPath = Header != nullptr ? Header->FindSubObjectClassPath(SlotPath) : nullptr;
		const UClass* WrapperClass = WrapperClassPath != nullptr ? Generated::FindClassOfPath(*WrapperClassPath) : nullptr;
		if (WrapperClass == nullptr)
		{
			WrapperClass = Generated::GetGeneratedStructSourceClass(*WrapperType);
		}
		if (WrapperClass == nullptr)
		{
			continue;
		}
		MaterialReflectionMirror::GetPropertyBundleFields(*WrapperClass, BundleFields);
		// "<slot field>.<bundle field>", the value's record path: never one name, a path has no length limit
		for (const FName BundleField : BundleFields)
		{
			OutFields.Add(SlotPath.Join(BundleField));
		}
	}
}

bool Read::BuildMaterialInstances(const FEntityMetaDataMeshComponentMaterials& InMaterials, const UObject& InMeshAsset, UObject* InMIDOuter, TArray<TObjectPtr<UMaterialInterface>>& OutMaterials)
{
	OutMaterials.Reset();
	const int32 NumSlots = UE::SceneGraph::MeshMaterialSlots::GetNumSlots(InMeshAsset);
	OutMaterials.SetNum(NumSlots);
	for (const FEntityMetaDataMeshMaterialSlot& Slot : InMaterials.Slots)
	{
		// A slot the mesh no longer has is skipped, as RefreshMaterialCache skips it
		const int32 SlotIndex = UE::SceneGraph::MeshMaterialSlots::GetSlotIndex(InMeshAsset, Slot.SlotName);
		if (SlotIndex < 0 || SlotIndex >= NumSlots)
		{
			continue;
		}
		UMaterialInterface* Material = LoadRecordedPath<UMaterialInterface>(Slot.Material);
		// A MID when the runtime gives the wrapper one (DoesWrapperClassUseMID). A wrapper class not in memory: the slot has parameters only
		// when its generated struct was made from that class, which then declares them
		const UClass* WrapperClass = Generated::FindClassOfPath(Slot.MaterialClass);
		const bool bUsesMID = WrapperClass != nullptr ? DoesWrapperClassUseMID(*WrapperClass) : Slot.HasParameters();
		OutMaterials[SlotIndex] = bUsesMID ? MakeSlotMID(Slot, Material, InMIDOuter) : Material;
	}

	// Same "unassigned" rule as the runtime cache: a slot left on the default surface material is not an override.
	return FMeshEntityComponentImpl_Mass::NullOutUnassignedDefaultMaterials(OutMaterials);
}

} // namespace UE::EntityMetaData

#endif // WITH_EDITORONLY_DATA
