// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PackedMeshReflection.h"

#include "AssetRegistry/AssetData.h"
#include "Containers/Set.h"
#include "HAL/IConsoleManager.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
#include "PackedMesh.h"
#include "PackedMeshLog.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Templates/TypeHash.h"
#include "ULangUEUtils.h"
#include "UObject/TopLevelAssetPath.h"
#include "VersePackedMesh.h"

namespace verse::MeshReflection
{
	static bool bEnablePackedMeshVerseReflection = true;
	static FAutoConsoleVariableRef CVarEnablePackedMeshVerseReflection(TEXT("SceneGraph.PackedMesh.EnableVerseReflection"), bEnablePackedMeshVerseReflection, TEXT("Reflect standalone packed meshes as mesh_component subclasses in the Verse asset digest."));

	static bool bFilterOutPackedMeshPropertyNamedMesh = true;
	static FAutoConsoleVariableRef CVarFilterOutPackedMeshPropertyNamedMesh(TEXT("SceneGraph.PackedMesh.FilterOutPropertyNamedMesh"), bFilterOutPackedMeshPropertyNamedMesh, TEXT("During packed mesh reflection, filter out material slots named 'Mesh' so they cannot collide with the generated Mesh<override> member."));

#if WITH_VERSE_COMPILER

	static const FString PackedMeshMaterialConversionType(TEXT("PackedMeshUniqueMaterial"));

	PackedMeshInstancedReflection::PackedMeshInstancedReflection(const FString& AssetTypeName)
		: MeshInstancedReflection(AssetTypeName)
	{
		// The reflector only ever reads asset registry tags, so the packed mesh itself never needs to be loaded.
		bPreloadAsset = false;
		// Without Scene Graph, Solaris would skip QueryInstancedAsset and emit a plain mesh value for the asset.
		bCanReflectWithoutSceneGraph = true;
	}

	void PackedMeshInstancedReflection::ParseUniqueMaterialsTag(const FString& TagValue, TArray<TPair<FName, FString>>& OutSlots)
	{
		UPackedMesh::DecodeUniqueMaterialsTag(TagValue, OutSlots);
	}

	uLang::CUTF8String PackedMeshInstancedReflection::GetMeshOverrideDeclaration(const uLang::CUTF8String& ObjectPathString) const
	{
		return GetAssetDependencyString(ObjectPathString);
	}

	uint32 PackedMeshInstancedReflection::GetReflectionConfigHash() const
	{
		const uint32 PackedMeshConfigBits =
			(bEnablePackedMeshVerseReflection		? 1u << 0 : 0u) |
			(bFilterOutPackedMeshPropertyNamedMesh	? 1u << 1 : 0u);
		return HashCombine(MeshInstancedReflection::GetReflectionConfigHash(), PackedMeshConfigBits);
	}

	bool PackedMeshInstancedReflection::IsReflectionEnabledForAssetClass() const
	{
		return bEnablePackedMeshVerseReflection;
	}

	const FString& PackedMeshInstancedReflection::GetPropertyAssetClass() const
	{
		static const FString PackedMeshString = verse::packed_mesh::StaticClass()->GetName();
		return PackedMeshString;
	}

	void PackedMeshInstancedReflection::GetAvailableConversions(TArray<FPropertyConversion>& OutAvailableConversions) const
	{
		static TArray<FPropertyConversion> Conversions;
		if (Conversions.IsEmpty())
		{
			Conversions.Add({ PackedMeshMaterialConversionType, "material", "(/Verse.org/Assets:)material" });
		}
		OutAvailableConversions.Append(Conversions);
	}

	void PackedMeshInstancedReflection::OptionalTypeRemapping(const FInstancedAssetQueryInput& Input, FTypeRemap& OutTypeRemapper) const
	{
		OutTypeRemapper.InheritedAssetType = "(/Verse.org/SceneGraph:)mesh_component";
	}

	uLang::CUTF8String PackedMeshInstancedReflection::GetAssetDependencyString(const uLang::CUTF8String& ObjectPathString) const
	{
		return uLang::CUTF8String("Mesh<override>:(/Verse.org/Assets:)mesh = MakeAsset((/Verse.org/Assets:)mesh, \"%s\")", *ObjectPathString);
	}

	Verse::AssetReflection::EMakeAssetType PackedMeshInstancedReflection::GetDefaultMakeAssetType(bool bIsSceneGraphEnabled) const
	{
		return Verse::AssetReflection::EMakeAssetType::None;
	}

	bool PackedMeshInstancedReflection::CanAccessInstancedAsset(const FInstancedAssetQueryInput& Input) const
	{
		if (Input.bIsRedirector)
		{
			// A redirector denied here gets Solaris's default fragment, which emits nothing for a redirector, whereas an
			// allowed one aliases the generated class, so it keeps the real check.
			return MeshInstancedReflection::CanAccessInstancedAsset(Input);
		}

		// Denying an asset here would make Solaris emit its default fragment, a plain mesh value. QueryInstancedAsset runs
		// the real check instead. Exposure is unchanged: Solaris already treats the type as public, so whether the asset is
		// reflected at all still depends only on internal access or an available Verse asset config entry.
		return true;
	}

	void PackedMeshInstancedReflection::QueryInstancedAsset(FInstancedAssetQueryOutput& Output, const FInstancedAssetQueryInput& Input) const
	{
		// Packed meshes are Scene Graph only, and a project without instanced access gets nothing rather than a mesh value.
		if (!Input.bIsSceneGraphEnabled || !MeshInstancedReflection::CanAccessInstancedAsset(Input))
		{
			return;
		}

		// Entity-owned packed meshes are internal assets produced for a specific entity (e.g. MapConverter or PCG) and must not be reflected into Verse.
		FString OwnerEntityTag;
		if (Input.Asset.Data.GetTagValue(UPackedMesh::OwnerEntityTagName, OwnerEntityTag) && !OwnerEntityTag.IsEmpty())
		{
			return;
		}

		MeshInstancedReflection::QueryInstancedAsset(Output, Input);
	}

	void PackedMeshInstancedReflection::AddRedirectorFragments(FInstancedAssetQueryOutput& Output, const FInstancedAssetQueryInput& Input) const
	{
		if (IsReflectionEnabledForAssetClass())
		{
			IPropertyReflection::InstancedReflection::AddRedirectorFragments(Output, Input);
		}
	}

	bool PackedMeshInstancedReflection::GetVersePropertiesFromObjectProperties(const FPropertyGeneratorInput& Input, FPropertyGeneratorOutput& Output) const
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(verse::MeshReflection::PackedMeshInstancedReflection::ReflectInstancedAsset);

		Output.bRequiresSceneGraphDependencies = true;

		FString UniqueMaterialsTag;
		if (Input.AssetData == nullptr || !Input.AssetData->GetTagValue(UPackedMesh::UniqueMaterialsTagName, UniqueMaterialsTag))
		{
			// Still generate the component class; it just has no material properties.
			FString NumBatchesTag;
			if (Input.AssetData != nullptr && Input.AssetData->GetTagValue(UPackedMesh::NumBatchesTagName, NumBatchesTag) && FCString::Atoi(*NumBatchesTag) > 0)
			{
				UE_LOGF(LogPackedMesh, Warning, "Packed mesh '%ls' has batches but no UniqueMaterials tag, so no material fields are reflected for it; resave the asset if it predates the tag", *Input.AssetData->GetObjectPathString());
			}
			return true;
		}

		TArray<TPair<FName, FString>> Slots;
		ParseUniqueMaterialsTag(UniqueMaterialsTag, Slots);

		TSet<uLang::CUTF8String> DuplicateNameCheck;
		for (const FPropertyConversion& Conversion : Input.PropertyConversions)
		{
			if (!Conversion.bIsAccessible || Conversion.PropertyType != PackedMeshMaterialConversionType)
			{
				continue;
			}

			for (const TPair<FName, FString>& Slot : Slots)
			{
				if (Slot.Key.IsNone())
				{
					continue;
				}

				const uLang::CUTF8String VarName = FULangConversionUtils::FNameToULangStr(Slot.Key);

				if (bFilterOutPackedMeshPropertyNamedMesh && Slot.Key.IsEqual("Mesh", ENameCase::CaseSensitive))
				{
					// "Mesh" collides with the Mesh<override> member every mesh_component subclass gets, so it
					// cannot be reflected either; report it the same way as any other unusable identifier.
					Output.ParametersBadIdentifier.Add(VarName);
					continue;
				}
				if (!Slot.Key.IsEqual("Mesh", ENameCase::CaseSensitive) && UPackedMesh::IsReservedSlotName(Slot.Key))
				{
					// Same collision as "Mesh" with the other members every mesh_component subclass already has.
					UE_LOGF(LogPackedMesh, Warning, "Packed mesh '%ls': material slot '%ls' collides with a mesh_component member and is not reflected", *Input.AssetData->GetObjectPathString(), *Slot.Key.ToString());
					Output.ParametersBadIdentifier.Add(VarName);
					continue;
				}

				// GetPathNameSafe writes the text "None" for an unassigned material, unlike the base reflector's
				// live material lookup, which leaves the path empty. Normalize both to the same missing-material case.
				FString MaterialPath = Slot.Value == TEXT("None") ? FString() : Slot.Value;
				if (MaterialPath.IsEmpty())
				{
					if (UMaterialInterface* Fallback = UMaterial::GetDefaultMaterial(MD_Surface))
					{
						MaterialPath = FTopLevelAssetPath(Fallback).ToString();
					}
				}

				if (MaterialPath.IsEmpty())
				{
					continue;
				}

				if (!IsCompatibleNameIdentifier(Input.ReservedWords, Slot.Key.ToString()))
				{
					UE_LOGF(LogPackedMesh, Warning, "Packed mesh '%ls': material slot '%ls' is not a valid Verse identifier and is not reflected", *Input.AssetData->GetObjectPathString(), *Slot.Key.ToString());
					Output.ParametersBadIdentifier.Add(VarName);
					continue;
				}
				if (DuplicateNameCheck.Contains(VarName))
				{
					Output.ParametersDuplicated.Add(VarName);
					continue;
				}
				DuplicateNameCheck.Add(VarName);

				FVerseProperty& VerseProperty = Output.ParametersFound.AddDefaulted_GetRef();
				VerseProperty.Type = Conversion.FullPath;
				VerseProperty.Name = VarName;
				VerseProperty.Value = GetVerseAssetDeclaration(Input, MaterialPath, Conversion.FullPath, true);
				VerseProperty.bIsEditable = true;
			}
		}

		return true;
	}

#endif // WITH_VERSE_COMPILER
}
