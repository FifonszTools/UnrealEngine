// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// What a live mesh component in memory gives (the override materials its Mass mesh path builds, its material values), for the entity metadata
// tests to compare the metadata's readers with. In the Component module because they call its private Mass implementation.

#include "MetaData/Tests/MeshComponentMetaDataLiveMirrors.h"
#include "MetaData/MeshComponentMetaData.h"
#include "MetaData/MeshComponentMetaDataInternal.h"

#if WITH_EDITORONLY_DATA && WITH_DEV_AUTOMATION_TESTS

#include "Assets/AssetTypes.h"
#include "Colors/VerseColor.h"
#include "Mesh/MassEngineMeshFragments.h"
#include "MeshEntityComponent.h"
#include "MeshEntityComponentImpl_Mass.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "MetaData/MeshMaterialSlots.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "MetaData/Rules/EntityMetaDataRecordRules.h"
#include "MetaData/MeshComponentMetaDataMaterialsInternal.h"
#include "MetaData/Record/EntityMetaDataAssetPaths.h"

namespace UE::EntityMetaData
{

bool Read::BuildLiveMeshOverrideMaterials(TNotNull<const verse::mesh_component*> InComponent, TArray<TObjectPtr<UMaterialInterface>>& OutMaterials)
{
	FMassOverrideMaterialsFragment Fragment;
	const bool bHasExplicitOverrides = FMeshEntityComponentImpl_Mass::BuildOverrideMaterialsFragment(InComponent, Fragment);
	OutMaterials.Reset(Fragment.OverrideMaterials.Num());
	for (const TWeakObjectPtr<UMaterialInterface>& Material : Fragment.OverrideMaterials)
	{
		OutMaterials.Add(Material.Get());
	}
	return bHasExplicitOverrides;
}

void Read::BuildLiveMeshComponentMaterials(TNotNull<const verse::mesh_component*> InComponent, FEntityMetaDataMeshComponentMaterials& Out)
{
	Out = FEntityMetaDataMeshComponentMaterials();
	const verse::mesh_component* Mesh = InComponent;
	for (const FProperty* SlotField : Generated::GetSubObjectFields(*Mesh->GetClass()))
	{
		if (!UE::SceneGraph::MeshMaterialSlots::IsSlotField(*SlotField))
		{
			continue;
		}
		const FObjectProperty* ObjectField = CastField<FObjectProperty>(SlotField);
		const verse::material* Wrapper = ObjectField != nullptr ? Cast<verse::material>(ObjectField->GetObjectPropertyValue_InContainer(Mesh)) : nullptr;
		if (Wrapper == nullptr)
		{
			continue;
		}
		FEntityMetaDataMeshMaterialSlot& Slot = Out.Slots.AddDefaulted_GetRef();
		Slot.SlotName = Rules::GetVerseNameOfRecordKey(SlotField->GetFName());
		Slot.Material = Record::GetEffectiveAssetPath(Wrapper);
		Slot.MaterialClass = FSoftClassPath(Wrapper->GetClass());
		for (TFieldIterator<FProperty> It(Wrapper->GetClass()); It; ++It)
		{
			if (!MaterialReflectionMirror::IsMaterialParameterProperty(**It))
			{
				continue;
			}
			const FName ParameterName = MaterialReflectionMirror::GetMaterialParameterName(**It);
			const void* Value = It->ContainerPtrToValuePtr<void>(Wrapper);
			if (const FDoubleProperty* Scalar = CastField<FDoubleProperty>(*It))
			{
				Slot.ScalarParameters.Add(ParameterName, Scalar->GetPropertyValue(Value));
			}
			else if (const FStructProperty* Struct = CastField<FStructProperty>(*It))
			{
				Slot.ColorParameters.Add(ParameterName, Struct->Struct->GetFName() == StaticStruct<verse::color>()->GetFName() ? verse::Colors::ToFLinearColor(*static_cast<const verse::color*>(Value)) : verse::Colors::ToFLinearColor(*static_cast<const verse::color_alpha*>(Value)));
			}
			else if (const FObjectProperty* Texture = CastField<FObjectProperty>(*It))
			{
				const FSoftObjectPath TexturePath = Record::GetEffectiveAssetPath(Texture->GetObjectPropertyValue(Value));
				// As the reader adds it (AddTextureParameter): an empty path does not replace a texture an earlier field of the same parameter set
				if (!TexturePath.IsNull() || !Slot.TextureParameters.Contains(ParameterName))
				{
					Slot.TextureParameters.Add(ParameterName, TexturePath);
				}
			}
		}
	}
}

} // namespace UE::EntityMetaData

#endif // WITH_EDITORONLY_DATA && WITH_DEV_AUTOMATION_TESTS
