// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The readers of the entity metadata a mesh_component writes on save (record rules in MeshComponentMetaData.cpp, material readers in
// MeshComponentMetaDataMaterials.cpp). Editor only.
//   - what a consumer reads from a composed record without the component loaded;
//   - the component's entries in the component reader registry.

#include "MetaData/MeshComponentMetaDataReaders.h"
#include "MetaData/MeshComponentMetaData.h"
#include "MetaData/MeshComponentMetaDataInternal.h"

#if WITH_EDITORONLY_DATA

#include "Assets/AssetTypes.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "MetaData/Read/EntityMetaDataComponentReaders.h"
#include "MetaData/Read/EntityMetaDataReadResult.h"
#include "MetaData/Rules/EntityMetaDataPayloadMapping.h"
#include "MetaData/Rules/EntityMetaDataRecordRules.h"
#include "MetaData/MeshComponentMetaDataMaterials.h"
#include "MetaData/MeshComponentMetaDataMaterialsInternal.h"
#include "MetaData/Record/EntityMetaDataAssetPaths.h"
#include "MeshEntityComponent.h"
#include "VerseVM/VVMNames.h"

namespace UE::EntityMetaData
{

/** Whether the mesh component class whose default object is InDefaults draws the asset of its Mesh wrapper (mesh_component::DrawsMeshAsset). */
static bool DoesClassDrawMeshAsset(const verse::mesh_component& InDefaults)
{
	return InDefaults.DrawsMeshAsset();
}

bool Read::DrawsMeshAsset(const FEntityMetaDataComposedRecord& InRecord)
{
	// Asked of the class default object: a per-class declaration, which needs no initialized component and loads nothing
	const FEntityMetaDataComposedComponent* Component = InRecord.FindComponentOfKeyType<verse::mesh_component>();
	const verse::mesh_component* Defaults = Component != nullptr && Component->Class != nullptr ? Cast<verse::mesh_component>(Component->Class->GetDefaultObject()) : nullptr;
	return Defaults == nullptr || DoesClassDrawMeshAsset(*Defaults);
}

void Read::ReadLiveMeshComponentValues(const verse::mesh_component& InComponent, FEntityMetaDataMeshComponentValues& Out)
{
	// Through the getters the live component's rendering reads: a separate path, so a test comparing the metadata with a live component
	// does not compare the payload mapping with itself
	Out.Enabled = InComponent.GetEnabled();
	Out.TranslucencySortPriority = InComponent.GetTranslucencySortPriority();
	Out.HiddenInGame = InComponent.GetHiddenInGame();
	Out.CastShadow = InComponent.GetCastShadow();
	Out.CastShadowAsTwoSided = InComponent.GetCastShadowAsTwoSided();
	Out.CastHiddenShadow = InComponent.GetCastHiddenShadow();
	Out.CastFarShadow = InComponent.GetCastFarShadow();
	Out.CastInsetShadow = InComponent.GetCastInsetShadow();
	Out.CastContactShadow = InComponent.GetCastContactShadow();
	Out.AffectDynamicIndirectLighting = InComponent.GetAffectDynamicIndirectLighting();
	Out.AffectIndirectLightingWhileHidden = InComponent.GetAffectIndirectLightingWhileHidden();
	Out.ReceivesDecals = InComponent.GetReceivesDecals();
	Out.NeverDistanceCull = InComponent.GetNeverDistanceCull();
	Out.MaxDrawDistance = InComponent.GetMaxDrawDistance();
	Out.RenderCustomDepth = InComponent.GetRenderCustomDepth();
	Out.CustomDepthStencilValue = InComponent.GetCustomDepthStencilValue();
	Out.AffectedByLightingChannel0 = InComponent.GetAffectedByLightingChannel0();
	Out.AffectedByLightingChannel1 = InComponent.GetAffectedByLightingChannel1();
	Out.AffectedByLightingChannel2 = InComponent.GetAffectedByLightingChannel2();
	Out.VisibleInReflections = InComponent.GetVisibleInReflections();
	Out.VisibleInRayTracing = InComponent.GetVisibleInRayTracing();
	Out.EvaluateWorldPositionOffset = InComponent.GetEvaluateWorldPositionOffset();
	Out.WorldPositionOffsetDisableDistanceInternal = InComponent.GetWorldPositionOffsetDisableDistance();
	// By value: detail_mode's values equal EDetailMode's (pinned in MeshMassVisualization.h)
	Out.DetailMode = static_cast<EDetailMode>(InComponent.GetDetailMode());
	Out.VisibleInternal = InComponent.IsVisible();
}

void Read::SetMeshNotFromAsset(Read::FReadResult& OutResult)
{
	OutResult.Status = Read::EReadStatus::Unavailable;
	OutResult.Issues |= EIssue::MeshNotFromAsset;
	OutResult.ResetStaleEntries();
}

bool Read::BuildMeshComponentValues(const FEntityMetaDataComposedRecord& InRecord, FEntityMetaDataMeshComponentValues& Out, TArray<FName>* OutStaleSources)
{
	const FEntityMetaDataComposedComponent* Component = InRecord.FindComponentOfKeyType<verse::mesh_component>();
	const verse::mesh_component* Defaults = Component != nullptr && Component->Class != nullptr ? Cast<verse::mesh_component>(Component->Class->GetDefaultObject()) : nullptr;
	// No mesh component, or its class is not in memory: no class defaults to seed the values from
	if (Defaults == nullptr)
	{
		return false;
	}
	// A mapping that no longer fits would leave a field at its seed
	if (!Rules::IsMeshVisualizationMappingUsable())
	{
		return false;
	}

	// A component whose values could not be read (no payload, FEntityMetaDataComposedComponent::Header unset): nothing describes it
	const UScriptStruct* PayloadStruct = Component->Payload.GetScriptStruct();
	const UE::EntityMetaData::Rules::FPayloadMapping* Mapping = UE::EntityMetaData::Rules::FindPayloadMapping(UE::EntityMetaData::Rules::GetMeshVisualizationMappingName());
	if (PayloadStruct == nullptr || Mapping == nullptr)
	{
		return false;
	}

	// The seed is the component's value with no override at any inheritance level: its generated class's defaults, which Verse derived
	// from the mesh asset.
	//   - the payload holds the complete value of every source it has a field for;
	//   - built aside so the output stays untouched when nothing can be applied.
	FEntityMetaDataMeshComponentValues Values;
	ReadLiveMeshComponentValues(*Defaults, Values);
	const UE::EntityMetaData::Rules::FPayloadMappingApplyResult Applied = Mapping->ApplyTo(*PayloadStruct, Component->Payload.GetMemory(), Values);
	if (Applied.bNotApplied)
	{
		return false;
	}
	if (OutStaleSources != nullptr)
	{
		for (const FName Source : Applied.FailedSources)
		{
			OutStaleSources->AddUnique(Source);
		}
	}
	// Empty for a class that draws a mesh of its own (DrawsMeshAsset false): its wrapper's asset is not what it draws. The other values are
	// what the record holds; the "Mesh" reader reads such a class Unavailable before this runs (SetMeshNotFromAsset)
	Values.MeshAsset = UE::EntityMetaData::Read::GetMeshAssetPathFromRecord(InRecord);
	Out = MoveTemp(Values);
	return true;
}

void Read::ReadLiveMeshComponentCollision(const verse::mesh_component& InComponent, FEntityMetaDataMeshComponentCollision& Out)
{
	Out.CollidableInternal = InComponent.IsCollidable();
	Out.QueryableInternal = InComponent.IsQueryable(Eaccessor{});
	Out.CanAffectNavigationInternal = InComponent.CanAffectNavigation();
}

bool Read::BuildMeshComponentCollision(const FEntityMetaDataComposedRecord& InRecord, FEntityMetaDataMeshComponentCollision& Out, TArray<FName>* OutStaleSources)
{
	// The steps of BuildMeshComponentValues, with the collision mapping
	const FEntityMetaDataComposedComponent* Component = InRecord.FindComponentOfKeyType<verse::mesh_component>();
	const verse::mesh_component* Defaults = Component != nullptr && Component->Class != nullptr ? Cast<verse::mesh_component>(Component->Class->GetDefaultObject()) : nullptr;
	if (Defaults == nullptr || !Rules::IsMeshCollisionMappingUsable())
	{
		return false;
	}

	const UScriptStruct* PayloadStruct = Component->Payload.GetScriptStruct();
	const Rules::FPayloadMapping* Mapping = Rules::FindPayloadMapping(Rules::GetMeshCollisionMappingName());
	if (PayloadStruct == nullptr || Mapping == nullptr)
	{
		return false;
	}

	FEntityMetaDataMeshComponentCollision Values;
	ReadLiveMeshComponentCollision(*Defaults, Values);
	const Rules::FPayloadMappingApplyResult Applied = Mapping->ApplyTo(*PayloadStruct, Component->Payload.GetMemory(), Values);
	if (Applied.bNotApplied)
	{
		return false;
	}
	if (OutStaleSources != nullptr)
	{
		for (const FName Source : Applied.FailedSources)
		{
			OutStaleSources->AddUnique(Source);
		}
	}
	Out = Values;
	return true;
}

FSoftObjectPath Read::GetMeshAssetPathFromRecord(const FEntityMetaDataComposedRecord& InRecord)
{
	// A class drawing a mesh of its own (DrawsMeshAsset false) has no asset path: its wrapper's asset is not what it draws.
	// Otherwise read the composed Mesh subobject's AssetForEditor path (which covers both generated mesh_component subclasses
	// seeded from CDO defaults and plain mesh_component instances whose Mesh wrapper points to a standalone UPackedMesh or UStaticMesh).
	const FEntityMetaDataComposedComponent* Component = InRecord.FindComponentOfKeyType<verse::mesh_component>();
	const verse::mesh_component* Defaults = Component != nullptr && Component->Class != nullptr ? Cast<verse::mesh_component>(Component->Class->GetDefaultObject()) : nullptr;
	if (Defaults == nullptr || !DoesClassDrawMeshAsset(*Defaults))
	{
		return FSoftObjectPath();
	}
	if (Component->Payload.GetScriptStruct() != nullptr)
	{
		const FProperty* MeshProperty = Component->Class->FindPropertyByName(::Verse::Names::VersePropToUEFName(TEXT("Mesh")));
		if (MeshProperty == nullptr)
		{
			MeshProperty = Component->Class->FindPropertyByName(GET_MEMBER_NAME_CHECKED(verse::mesh_component, Mesh));
		}
		if (MeshProperty != nullptr)
		{
			const FEntityMetaDataRecordPath MeshPath(MeshProperty->GetFName());
			const UScriptStruct* WrapperType = nullptr;
			if (const void* WrapperValue = Component->FindSubObjectValue(MeshPath, &WrapperType))
			{
				if (WrapperType != nullptr)
				{
					const FSoftObjectPath RecordedPath = Record::GetAssetPathValue(*WrapperType, WrapperValue);
					if (!RecordedPath.IsNull())
					{
						return RecordedPath;
					}
				}
			}
		}
	}
	if (!Defaults->Mesh.Get().IsInitialized())
	{
		return FSoftObjectPath();
	}
	return Record::GetEffectiveAssetPath(Defaults->Mesh.Get().Get());
}

/**
 * Where the FEntityMetaDataMeshComponentValues field InField is read from.
 *
 * Results:
 *   - OutSources: the mesh_component property of the field's name (Mesh for MeshAsset; otherwise the property copied by
 *     the "MeshComponentVisualization" payload mapping);
 *   - bOutFromClass: false for MeshAsset (Mesh is recorded in the payload), true only for any other excluded field.
 */
static void GetMeshFieldSources(FStringView InField, TArray<FName>& OutSources, bool& bOutFromClass)
{
	OutSources.Reset();
	bOutFromClass = false;
	const FName FieldName(InField);
	if (FieldName == GET_MEMBER_NAME_CHECKED(FEntityMetaDataMeshComponentValues, MeshAsset))
	{
		OutSources.Add(GET_MEMBER_NAME_CHECKED(verse::mesh_component, Mesh));
		return;
	}
	if (const Rules::FPayloadMapping* Mapping = Rules::FindPayloadMapping(Rules::GetMeshVisualizationMappingName()))
	{
		if (Mapping->ExcludedFields.Contains(FieldName))
		{
			bOutFromClass = true;
			return;
		}
	}
	OutSources.Add(FieldName);
}

/**
 * The "Mesh" component reader's own rules (FComponentReader::RefineStatus).
 *
 * Steps, in this order:
 *   - Unavailable with MeshNotFromAsset for a class that draws a mesh of its own (SetMeshNotFromAsset);
 *   - Unavailable with RecordMappingDrift when the "MeshComponentVisualization" mapping no longer fits FEntityMetaDataMeshComponentValues or
 *     the component (IsMeshVisualizationMappingUsable): a field could keep its seed.
 */
static void RefineMeshStatus(const FEntityMetaDataComposedRecord& InRecord, const FEntityMetaDataComposedComponent&, Read::FReadResult& InOutResult)
{
	if (!Read::DrawsMeshAsset(InRecord))
	{
		Read::SetMeshNotFromAsset(InOutResult);
		return;
	}
	if (!Rules::IsMeshVisualizationMappingUsable())
	{
		// A field could keep its seed
		InOutResult.Status = Read::EReadStatus::Unavailable;
		InOutResult.Issues |= EIssue::RecordMappingDrift;
		InOutResult.ResetStaleEntries();
	}
}

/**
 * The "MeshMaterials" component reader's own rules (FComponentReader::RefineStatus).
 *
 * Steps, in this order:
 *   - Unavailable with MeshNotFromAsset for a class that draws a mesh of its own (SetMeshNotFromAsset);
 *   - Unavailable with UnrecordedValueSet, each record path "<SlotField>.<BundleField>" in UnavailableFields, when a slot's wrapper holds a property
 *     bundle.
 *
 * Why the bundle rule: the runtime sets its members on the slot's MID, but the record does not hold them, so the slot's values would lack
 * them (GetUnrecordedMaterialParameterFields, KEB_MaterialBundleMembersNotRecorded).
 */
static void RefineMeshMaterialsStatus(const FEntityMetaDataComposedRecord& InRecord, const FEntityMetaDataComposedComponent&, Read::FReadResult& InOutResult)
{
	if (!Read::DrawsMeshAsset(InRecord))
	{
		Read::SetMeshNotFromAsset(InOutResult);
		return;
	}
	TArray<FEntityMetaDataRecordPath> Unrecorded;
	Read::GetUnrecordedMaterialParameterFields(InRecord, Unrecorded);
	if (!Unrecorded.IsEmpty())
	{
		InOutResult.Status = Read::EReadStatus::Unavailable;
		InOutResult.Issues |= EIssue::UnrecordedValueSet;
		InOutResult.ResetStaleEntries();
		InOutResult.UnavailableFields.Append(Unrecorded);
	}
}

/**
 * The "Mesh" component reader, of FEntityMetaDataMeshComponentValues.
 *
 * Results:
 *   - FindComponent: the record's mesh component (FindComponentOfKeyType of verse::mesh_component);
 *   - Read: BuildMeshComponentValues, with the stale sources it reports;
 *   - GetFieldSources: each field from the sources the "MeshComponentVisualization" payload mapping gives it, MeshAsset from the
 *     component's class (GetMeshFieldSources);
 *   - IsFieldUsed: the visualization fields (IsMeshVisualizationField);
 *   - RefineStatus: SetMeshNotFromAsset for a class that draws a mesh of its own, then RecordMappingDrift when the mapping no longer fits (RefineMeshStatus).
 *
 * Who calls each member:
 *   - ReadComponentValues: GetValuesStruct, FindComponent, IsFieldUsed, RefineStatus, Read;
 *   - the viewer's grid: GetFieldSources, and GetValuesStruct, FindComponent, Read for the values of each level;
 *   - tools and dumps (the dev commands, the resolved tree dump, the tests' store descriptions): Name, and GetValuesStruct, FindComponent,
 *     Read;
 *   - RegisterComponentReader: Name, to replace the reader of that name (a module reloaded).
 *
 * Why only the "Mesh" reader has GetFieldSources: BuildMeshComponentValues is the only read that reports sources whose values may differ
 * from loading.
 */
static Read::FComponentReader MakeMeshReader()
{
	Read::FComponentReader MeshReader;
	MeshReader.Name = FName(TEXT("Mesh"));
	MeshReader.GetValuesStruct = &FEntityMetaDataMeshComponentValues::StaticStruct;
	MeshReader.FindComponent = [](const FEntityMetaDataComposedRecord& InRecord)
	{
		return InRecord.FindComponentOfKeyType<verse::mesh_component>();
	};
	MeshReader.Read = [](const FEntityMetaDataComposedRecord& InRecord, void* OutValues, TArray<FName>* OutStaleSources)
	{
		return Read::BuildMeshComponentValues(InRecord, *static_cast<FEntityMetaDataMeshComponentValues*>(OutValues), OutStaleSources);
	};
	MeshReader.GetFieldSources = &GetMeshFieldSources;
	MeshReader.IsFieldUsed = [](const UClass&, FName InField)
	{
		return Read::IsMeshVisualizationField(InField);
	};
	MeshReader.RefineStatus = &RefineMeshStatus;
	return MeshReader;
}

/**
 * The "MeshMaterials" component reader, of FEntityMetaDataMeshComponentMaterials.
 *
 * Results:
 *   - FindComponent: the record's mesh component (FindComponentOfKeyType of verse::mesh_component);
 *   - Read: BuildMeshComponentMaterials;
 *   - no GetFieldSources, as its read reports no stale source;
 *   - IsFieldUsed: the material slot fields (IsMeshMaterialField);
 *   - RefineStatus: SetMeshNotFromAsset for a class that draws a mesh of its own, then UnrecordedValueSet for a wrapper holding a property bundle (RefineMeshMaterialsStatus).
 *
 * Who calls each member:
 *   - ReadComponentValues: GetValuesStruct, FindComponent, IsFieldUsed, RefineStatus, Read;
 *   - the viewer's grid: GetValuesStruct, FindComponent, Read for the values of each level;
 *   - tools and dumps (the dev commands, the resolved tree dump, the tests' store descriptions): Name, and GetValuesStruct, FindComponent,
 *     Read;
 *   - RegisterComponentReader: Name, to replace the reader of that name (a module reloaded).
 */
static Read::FComponentReader MakeMaterialsReader()
{
	Read::FComponentReader MaterialsReader;
	MaterialsReader.Name = FName(TEXT("MeshMaterials"));
	MaterialsReader.GetValuesStruct = &FEntityMetaDataMeshComponentMaterials::StaticStruct;
	MaterialsReader.FindComponent = [](const FEntityMetaDataComposedRecord& InRecord)
	{
		return InRecord.FindComponentOfKeyType<verse::mesh_component>();
	};
	MaterialsReader.Read = [](const FEntityMetaDataComposedRecord& InRecord, void* OutValues, TArray<FName>* OutStaleSources)
	{
		return Read::BuildMeshComponentMaterials(InRecord, *static_cast<FEntityMetaDataMeshComponentMaterials*>(OutValues));
	};
	MaterialsReader.IsFieldUsed = &Read::IsMeshMaterialField;
	MaterialsReader.RefineStatus = &RefineMeshMaterialsStatus;
	return MaterialsReader;
}

/**
 * The "MeshCollision" component reader, of FEntityMetaDataMeshComponentCollision.
 *
 * Results:
 *   - Read: BuildMeshComponentCollision, with the stale sources it reports;
 *   - GetFieldSources: each field from the mesh_component property of its name;
 *   - IsFieldUsed: the collision fields (IsMeshCollisionField);
 *   - RefineStatus: RecordMappingDrift when the "MeshComponentCollision" mapping no longer fits. No MeshNotFromAsset: the settings hold
 *     for a class that draws a mesh of its own too.
 */
static Read::FComponentReader MakeCollisionReader()
{
	Read::FComponentReader CollisionReader;
	CollisionReader.Name = FName(TEXT("MeshCollision"));
	CollisionReader.GetValuesStruct = &FEntityMetaDataMeshComponentCollision::StaticStruct;
	CollisionReader.FindComponent = [](const FEntityMetaDataComposedRecord& InRecord)
	{
		return InRecord.FindComponentOfKeyType<verse::mesh_component>();
	};
	CollisionReader.Read = [](const FEntityMetaDataComposedRecord& InRecord, void* OutValues, TArray<FName>* OutStaleSources)
	{
		return Read::BuildMeshComponentCollision(InRecord, *static_cast<FEntityMetaDataMeshComponentCollision*>(OutValues), OutStaleSources);
	};
	CollisionReader.GetFieldSources = [](FStringView InField, TArray<FName>& OutSources, bool& bOutFromClass)
	{
		OutSources.Reset();
		OutSources.Add(FName(InField));
		bOutFromClass = false;
	};
	CollisionReader.IsFieldUsed = [](const UClass&, FName InField)
	{
		return Read::IsMeshCollisionField(InField);
	};
	CollisionReader.RefineStatus = [](const FEntityMetaDataComposedRecord&, const FEntityMetaDataComposedComponent&, Read::FReadResult& InOutResult)
	{
		if (!Rules::IsMeshCollisionMappingUsable())
		{
			InOutResult.Status = Read::EReadStatus::Unavailable;
			InOutResult.Issues |= EIssue::RecordMappingDrift;
			InOutResult.ResetStaleEntries();
		}
	};
	return CollisionReader;
}

/** The mesh component's entries in the registry of component readers, at the module's static initialization. */
static const bool bComponentReadersRegistered = []()
{
	Read::RegisterComponentReader(MakeMeshReader());
	Read::RegisterComponentReader(MakeMaterialsReader());
	Read::RegisterComponentReader(MakeCollisionReader());
	return true;
}();

} // namespace UE::EntityMetaData

#endif // WITH_EDITORONLY_DATA
