// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The entity metadata a mesh_component writes on save (editor only):
//   - what its record holds (the record rules);
//   - the payload mapping its readers read the visualization values with.
// Kept out of MeshEntityComponent.cpp; FMeshComponentRecordMappings is the component's friend, so the non-public property named here
// (VisibleInternal) is checked at compile time; every field, VisibleInternal included, has a property of the same name, which the mapping's
// record validation checks. The readers, which
// read the record without the component loaded, are in MeshComponentMetaDataReaders.cpp; the generic parts (generated structs and values,
// record writer) are in the Entity module.

#include "MetaData/MeshComponentMetaData.h"
#include "MetaData/MeshComponentMetaDataInternal.h"

#if WITH_EDITORONLY_DATA

#include "Assets/AssetTypes.h"
#include "Colors/VerseColor.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "MetaData/Rules/EntityMetaDataRecordRules.h"
#include "MetaData/Rules/EntityMetaDataPayloadMapping.h"
#include "MetaData/Write/EntityMetaDataRecordWriter.h"
#include "MeshEntityComponent.h"
#include "MeshLightingChannels.h"
#include "MetaData/MeshMaterialSlots.h"
#include "MetaData/MeshComponentMetaDataMaterialsInternal.h"

FLightingChannels FEntityMetaDataMeshComponentValues::GetLightingChannels() const
{
	return UE::SceneGraph::MeshVisualization::MakeLightingChannels(AffectedByLightingChannel0, AffectedByLightingChannel1, AffectedByLightingChannel2);
}

float FEntityMetaDataMeshComponentValues::GetMaxDrawDistance() const
{
	// Mirrors mesh_component::GetMaxDrawDistance: NaN and negative values map to 0, which sets no limit
	if (MaxDrawDistance > 0.0)
	{
		return static_cast<float>(FMath::Min(MaxDrawDistance, static_cast<double>(MAX_flt)));
	}
	return 0.0f;
}

int32 FEntityMetaDataMeshComponentValues::GetWorldPositionOffsetDisableDistance() const
{
	// Mirrors mesh_component::GetWorldPositionOffsetDisableDistance: negative values map to 0 (no limit), values above MAX_int32 saturate
	return static_cast<int32>(FMath::Clamp<int64>(WorldPositionOffsetDisableDistanceInternal, 0, MAX_int32));
}

namespace verse
{
	/**
	 * Registers mesh_component's entity metadata payload mappings; a friend of the component, so the one non-public source it names
	 * (VisibleInternal, GetVisibilityProperty) is checked at compile time. Every source, VisibleInternal included, has a payload field of the
	 * same name; the others have no name written here, and the mapping's record validation (registered by the tests) checks them all.
	 */
	struct FMeshComponentRecordMappings
	{
		/** Verse names, matched case-sensitively: a subclass field may differ from a recorded name only by case (TVerseNameKeyFuncs). */
		using FVerseNameSet = TSet<FName, TMapKeyKeyFuncs<UE::EntityMetaData::Rules::TVerseNameKeyFuncs<FName>>>;

		/**
		 * How a reader fills FEntityMetaDataMeshComponentValues from a mesh component's composed payload (BuildMeshComponentValues) or a live
		 * component (ReadLiveMeshComponentValues).
		 *
		 * Results:
		 *   - every field from the component property of the same name and type;
		 *   - except MeshAsset (no property: the reader takes it from the class, GetMeshAssetPathFromRecord).
		 *
		 * Why a plain same-name mapping: FEntityMetaDataMeshComponentValues mirrors mesh_component's properties 1:1; converting values is the
		 * consumer's job.
		 *
		 * Edge cases: same-name fields have no source name to check here. The mapping's record validation (registered by the tests) catches:
		 *   - a rename on either side;
		 *   - a field added to FEntityMetaDataMeshComponentValues without a property of its name.
		 */
		static bool RegisterVisualization()
		{
			(void)GET_MEMBER_NAME_CHECKED(mesh_component, WorldPositionOffsetDisableDistanceInternal);

			UE::EntityMetaData::Rules::FPayloadMapping Mapping;
			Mapping.Name = UE::EntityMetaData::Rules::GetMeshVisualizationMappingName();
			Mapping.GetSourceClass = []() -> const UClass* { return mesh_component::StaticClass(); };
			Mapping.GetDestinationStruct = []() -> const UScriptStruct* { return FEntityMetaDataMeshComponentValues::StaticStruct(); };
			Mapping.Exclude(GET_MEMBER_NAME_CHECKED(FEntityMetaDataMeshComponentValues, MeshAsset));
			UE::EntityMetaData::Rules::RegisterPayloadMapping(MoveTemp(Mapping));
			return true;
		}

		/**
		 * How a reader fills FEntityMetaDataMeshComponentCollision from a mesh component's composed payload (BuildMeshComponentCollision):
		 * every field from the component property of the same name. None of them is public: each is named here, checked at compile time.
		 */
		static bool RegisterCollision()
		{
			(void)GET_MEMBER_NAME_CHECKED(mesh_component, CollidableInternal);
			(void)GET_MEMBER_NAME_CHECKED(mesh_component, QueryableInternal);
			(void)GET_MEMBER_NAME_CHECKED(mesh_component, CanAffectNavigationInternal);

			UE::EntityMetaData::Rules::FPayloadMapping Mapping;
			Mapping.Name = UE::EntityMetaData::Rules::GetMeshCollisionMappingName();
			Mapping.GetSourceClass = []() -> const UClass* { return mesh_component::StaticClass(); };
			Mapping.GetDestinationStruct = []() -> const UScriptStruct* { return FEntityMetaDataMeshComponentCollision::StaticStruct(); };
			UE::EntityMetaData::Rules::RegisterPayloadMapping(MoveTemp(Mapping));
			return true;
		}

		/** Verse names of the properties the override record holds for the component's collision: every source of the collision mapping. */
		static const FVerseNameSet& GetRecordedCollisionProperties()
		{
			static const FVerseNameSet Properties = []()
			{
				TArray<FName> Sources;
				if (const UE::EntityMetaData::Rules::FPayloadMapping* Mapping = UE::EntityMetaData::Rules::FindPayloadMapping(UE::EntityMetaData::Rules::GetMeshCollisionMappingName()))
				{
					Mapping->GetSourceProperties(Sources);
				}
				return FVerseNameSet(Sources);
			}();
			return Properties;
		}

		/** The property the component's mesh wrapper is stored in (for plain mesh_component instances such as packed meshes). */
		static FName GetMeshProperty()
		{
			return GET_MEMBER_NAME_CHECKED(mesh_component, Mesh);
		}

		/** The property the component's visibility is stored in; a hidden mesh draws nothing, whatever its visualization settings say. */
		static FName GetVisibilityProperty()
		{
			return GET_MEMBER_NAME_CHECKED(mesh_component, VisibleInternal);
		}

		/**
		 * Verse names of the properties the override record holds for the component's visualization: every source of the visualization
		 * mapping, and the visibility.
		 *
		 * When: computed on first use, after the mapping has been registered.
		 */
		static const FVerseNameSet& GetRecordedVisualizationProperties()
		{
			static const FVerseNameSet Properties = []()
			{
				TArray<FName> Sources;
				if (const UE::EntityMetaData::Rules::FPayloadMapping* Mapping = UE::EntityMetaData::Rules::FindPayloadMapping(UE::EntityMetaData::Rules::GetMeshVisualizationMappingName()))
				{
					Mapping->GetSourceProperties(Sources);
				}
				Sources.AddUnique(GetVisibilityProperty());
				return FVerseNameSet(Sources);
			}();
			return Properties;
		}
	};

	namespace VisualizationMetaData
	{
		static const bool bMappingRegistered = FMeshComponentRecordMappings::RegisterVisualization();
		static const bool bCollisionMappingRegistered = FMeshComponentRecordMappings::RegisterCollision();
	} // namespace VisualizationMetaData
} // namespace verse

namespace UE::EntityMetaData
{

// This file's registrations (the record rules below, the visualization mapping above) are made when the module loads and never removed: the
// Entity module's registries hold them, with functions of this module, for the whole process.
//   - safe because the Component module, in the same plugin as the Entity module, unloads only at shutdown, where the module manager keeps
//     every DLL in memory;
//   - not safe under the deprecated single-module hot reload, which would free this module's code while the registries still point into it.

/**
 * The record rules of every mesh component class: what a mesh component's override record describes.
 *
 * Results:
 *   - its material slots and, inside each slot's material wrapper, the parameters that reach the MID;
 *   - its visualization properties (the MeshComponentVisualization mapping's sources);
 *   - its visibility.
 * The override system decides which of those this level overrode (the record writer saves deltas of the generated structs,
 * EntityMetaDataComponentLevelCodec.h).
 *
 * Why from the class's properties alone, never its mesh: the rules are also made when a record is read (a class's generated types are
 * built from them), and asking the mesh for its slots (GetUEAsset) would load it.
 *
 * Edge cases:
 *   - every editable slot field is recorded, as loading reads every saved property;
 *   - one with no slot on the mesh draws nothing, which the readers decide from the mesh they are given, as RefreshMaterialCache skips
 *     it (BuildMaterialInstances).
 */
static Rules::FComponentRecordRules MakeMeshComponentRecordRules()
{
	Rules::FComponentRecordRules RecordRules;
	RecordRules.ShouldRecord = [](const UObject& Object, const FProperty& Property)
	{
		if (Object.IsA<verse::mesh_component>())
		{
			// A slot field Verse generates from the mesh asset is editable. One written by hand without @editable is not.
			// A record holds editable properties only, so that one is left out.
			if (UE::SceneGraph::MeshMaterialSlots::IsSlotField(Property))
			{
				return Property.HasAnyPropertyFlags(CPF_Edit);
			}
			const FName VerseName = Rules::GetVerseNameOfRecordKey(Property.GetFName());
			return VerseName.IsEqual(verse::FMeshComponentRecordMappings::GetMeshProperty(), ENameCase::CaseSensitive)
				|| verse::FMeshComponentRecordMappings::GetRecordedVisualizationProperties().Contains(VerseName)
				|| verse::FMeshComponentRecordMappings::GetRecordedCollisionProperties().Contains(VerseName);
		}
		return Object.IsA<verse::material>() && MaterialReflectionMirror::IsMaterialParameterProperty(Property);
	};
	RecordRules.AllowNonEditable = [](const UObject& Object, const FProperty& Property)
	{
		return Object.IsA<verse::mesh_component>()
			&& Rules::GetVerseNameOfRecordKey(Property.GetFName()).IsEqual(verse::FMeshComponentRecordMappings::GetMeshProperty(), ENameCase::CaseSensitive);
	};
	return RecordRules;
}

/**
 * What the entity's override record holds for a mesh component: MakeMeshComponentRecordRules, the same for every mesh component class.
 *
 * Results:
 *   - the entity writes the record (UE::EntityMetaData::Write::ContributeEntityMetaData);
 *   - this declares only the component's part: what a level overrode among its material slots, material parameters, visualization
 *     properties and visibility;
 *   - readers read its values (BuildMeshComponentValues, BuildMeshComponentMaterials, GetMeshAssetPathFromRecord).
 *
 * Edge cases:
 *   - custom primitive data is not part of it: mesh_component::CustomPrimitiveData is not a property, sibling components set it at runtime,
 *     and it is never saved with the component, so loading the package does not bring it back either.
 */
static const bool bRecordRulesRegistered = []()
{
	Rules::RegisterComponentRecordRules([]() -> const UClass* { return verse::mesh_component::StaticClass(); }, [](const UObject&) { return MakeMeshComponentRecordRules(); });
	return true;
}();

bool Rules::IsMeshVisualizationMappingUsable()
{
	return IsPayloadMappingUsable(GetMeshVisualizationMappingName());
}

FName Rules::GetMeshVisualizationMappingName()
{
	// A function-local static: registrations made during static initialization (the mapping here, its record validation in the tests' file)
	// ask for the name whatever their files' initialization order
	static const FName Name(TEXT("MeshComponentVisualization"));
	return Name;
}

bool Read::IsMeshVisualizationField(FName InField)
{
	const FName VerseName = Rules::GetVerseNameOfRecordKey(InField);
	return VerseName.IsEqual(verse::FMeshComponentRecordMappings::GetMeshProperty(), ENameCase::CaseSensitive)
		|| verse::FMeshComponentRecordMappings::GetRecordedVisualizationProperties().Contains(VerseName);
}

bool Rules::IsMeshCollisionMappingUsable()
{
	return IsPayloadMappingUsable(GetMeshCollisionMappingName());
}

FName Rules::GetMeshCollisionMappingName()
{
	// A function-local static, as GetMeshVisualizationMappingName
	static const FName Name(TEXT("MeshComponentCollision"));
	return Name;
}

bool Read::IsMeshCollisionField(FName InField)
{
	return verse::FMeshComponentRecordMappings::GetRecordedCollisionProperties().Contains(Rules::GetVerseNameOfRecordKey(InField));
}

} // namespace UE::EntityMetaData

#endif // WITH_EDITORONLY_DATA
