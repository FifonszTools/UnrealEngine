// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "UObject/NameTypes.h"

namespace UE::MeshBuild
{

/** The names of a mesh's material slots. */
struct FMaterialSlotNames
{
	/**
	 * Gives every material slot a non-empty, unique imported slot name, and a slot name where it has none. An empty
	 * imported name is taken from the slot name, else from the material's name, else "MaterialSlot"; a repeated one gets
	 * a "_N" suffix. MaterialSlotType is a mesh material slot such as FStaticMaterial or FSkeletalMaterial: it has
	 * ImportedMaterialSlotName, MaterialSlotName and MaterialInterface.
	 */
	template<class MaterialSlotType>
	static void Fixup(TArray<MaterialSlotType>& MaterialSlots)
	{
		TArray<FName> UniqueImportedMaterialSlotNames;

		for (MaterialSlotType& MaterialSlot : MaterialSlots)
		{
			if (MaterialSlot.ImportedMaterialSlotName == NAME_None)
			{
				if (MaterialSlot.MaterialSlotName != NAME_None)
				{
					MaterialSlot.ImportedMaterialSlotName = MaterialSlot.MaterialSlotName;
				}
				else if (MaterialSlot.MaterialInterface != nullptr)
				{
					MaterialSlot.ImportedMaterialSlotName = MaterialSlot.MaterialInterface->GetFName();
				}
				else
				{
					MaterialSlot.ImportedMaterialSlotName = FName(TEXT("MaterialSlot"));
				}
			}

			FString BaseMaterialSlotName = MaterialSlot.ImportedMaterialSlotName.ToString();
			FString UniqueName = BaseMaterialSlotName;
			int32 UniqueIndex = 1;
			while (UniqueImportedMaterialSlotNames.Contains(FName(*UniqueName)))
			{
				UniqueName = FString::Printf(TEXT("%s_%d"), *BaseMaterialSlotName, UniqueIndex);
				UniqueIndex++;
			}
			MaterialSlot.ImportedMaterialSlotName = FName(*UniqueName);
			UniqueImportedMaterialSlotNames.Add(MaterialSlot.ImportedMaterialSlotName);
			if (MaterialSlot.MaterialSlotName == NAME_None)
			{
				MaterialSlot.MaterialSlotName = MaterialSlot.ImportedMaterialSlotName;
			}
		}
	}
};

} // namespace UE::MeshBuild
