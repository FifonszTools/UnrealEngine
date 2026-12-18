// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Assets/AssetTypes.h"
#include "Assets/VerseMaterialReflection.h"
#include "Colors/VerseColor.h"
#include "Engine/Texture.h"
#include "Editor.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityClassMetaData.h"
#include "Read/EntityMetaDataReaders.h"
#include "Read/EntityMetaDataNodeReaders.h"
#include "Read/EntityMetaDataReadersPrivate.h"
#include "Read/EntityMetaDataResolvedEntityTree.h"
#include "EntityMetaDataStore.h"
#include "MetaData/Rules/EntityMetaDataRecordRules.h"
#include "Tests/EntityMetaDataTestContent.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "Tests/EntityMetaDataReadTestUtils.h"
#include "EntityPrefab.h"
#include "EntityWorldMetaData.h"
#include "FileHelpers.h"
#include "HAL/FileManager.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "LevelEntity.h"
#include "MetaData/MeshComponentMetaData.h"
#include "MetaData/MeshComponentMetaDataInternal.h"
#include "MetaData/MeshMaterialSlots.h"
#include "MetaData/Tests/EntityMetaDataTestHooks.h"
#include "MetaData/Write/EntityMetaDataRecordWriter.h"
#include "MetaData/MeshComponentMetaDataMaterials.h"
#include "MetaData/MeshComponentMetaDataMaterialsInternal.h"
#include "MetaData/MeshComponentMetaDataReaders.h"
#include "MetaData/Record/EntityMetaDataComponentLevel.h"
#include "MetaData/Tests/EntityMetaDataRecordValidations.h"
#include "MetaData/Tests/EntityMetaDataSimulatedSave.h"
#include "MetaData/Tests/MeshComponentMetaDataLiveMirrors.h"
#include "MetaData/Write/EntityMetaDataBuildRecord.h"
#include "MetaData/Write/EntityMetaDataCaptureComponentLevel.h"
#include "MeshEntityComponent.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "SceneGraphUtil.h"
#include "UObject/OverridableManager.h"
#include "UObject/OverriddenPropertySet.h"
#include "UObject/Package.h"
#include "UObject/PropertyVisitor.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectIterator.h"
#include "VerseVM/VVMNames.h"
#include "VerseAssetEditorUtils.h"
#include "VerseVM/VVMVerseClass.h"
#include "Tests/EntityMetaDataGymReadersTest.h"
#include "Tests/Parity/EntityMetaDataCombinationMatrix.h"
#include "MetaData/Rules/EntityMetaDataPayloadMapping.h"
#include "Materials/MaterialInterface.h"
#include "MeshEntityComponentBaseImpl.h"
#include "MeshMassVisualization.h"
#include "HAL/IConsoleManager.h"
#include "Tests/EntityMetaDataGymLookup.h"
#include "TransformEntityComponent.h"
#include "UObject/EnumProperty.h"

namespace UE::EntityMetaData::Tests::MaterialOverrides
{

/** Helpers shared with the other metadata tests (EntityMetaDataTestUtils.h). */
using UE::EntityMetaData::Tests::Utils::FindMeshComponent;
using UE::EntityMetaData::Tests::Utils::SavePrefab;

/**
 * The component's material slot fields, the way mesh_component::RefreshMaterialCache finds them (ForEachMaterialProperty in
 * MeshEntityComponent.cpp): replicated object properties of a material type, declared on the Verse classes the mesh asset generated,
 * which derive from the native mesh_component (the walk up the class chain stops at the first native-bound class).
 */
static void GetSlotProperties(const verse::mesh_component& InComponent, TArray<const FObjectProperty*>& OutProperties)
{
	for (const UVerseClass* Class = Cast<UVerseClass>(InComponent.GetClass()); Class != nullptr && !Class->IsNativeBound(); Class = Cast<UVerseClass>(Class->GetSuperClass()))
	{
		for (TFieldIterator<FProperty> It(Class, EFieldIteratorFlags::ExcludeSuper); It; ++It)
		{
			const FObjectProperty* ObjectProperty = CastField<FObjectProperty>(*It);
			if (ObjectProperty != nullptr && It->HasAnyPropertyFlags(CPF_Net) && ObjectProperty->PropertyClass->IsChildOf<verse::material>())
			{
				OutProperties.Add(ObjectProperty);
			}
		}
	}
}

static FName SlotNameOf(const FProperty& InSlotProperty)
{
	return ::Verse::Names::UEPropToVerseFName(InSlotProperty.GetFName());
}

/** The material a slot draws when nothing overrides it: the mesh asset's own, or the engine default when the mesh has none for the slot. */
static UMaterialInterface* GetMeshSlotMaterial(const UStaticMesh& InMesh, int32 InSlotIndex)
{
	UMaterialInterface* Material = InMesh.GetMaterial(InSlotIndex);
	return Material != nullptr ? Material : UMaterial::GetDefaultMaterial(MD_Surface);
}

/** The first scalar parameter property of a material wrapper, or null. */
static const FDoubleProperty* FindScalarParameter(const verse::material& InMaterial)
{
	for (TFieldIterator<FProperty> It(InMaterial.GetClass()); It; ++It)
	{
		if (const FDoubleProperty* DoubleProperty = CastField<FDoubleProperty>(*It))
		{
			return DoubleProperty;
		}
	}

	return nullptr;
}

/** The name the runtime gives a material parameter property when it builds the slot's MID (VerseMaterialReflection). */
static FName ParameterNameOf(const FProperty& InProperty)
{
	const FName PublicName = verse::MaterialReflection::GetAccessorStoragePublicName(&InProperty);
	return PublicName.IsNone() ? ::Verse::Names::UEPropToVerseFName(InProperty.GetFName()) : PublicName;
}

/** The first property of a material wrapper holding a Verse color parameter, or null. */
static const FStructProperty* FindColorParameter(const verse::material& InMaterial)
{
	for (TFieldIterator<FProperty> It(InMaterial.GetClass()); It; ++It)
	{
		const FStructProperty* StructProperty = CastField<FStructProperty>(*It);
		if (StructProperty != nullptr && StructProperty->Struct != nullptr && StructProperty->Struct->GetFName() == StaticStruct<verse::color>()->GetFName())
		{
			return StructProperty;
		}
	}
	return nullptr;
}

/** The first property of a material wrapper holding a texture parameter, or null. */
static const FObjectProperty* FindTextureParameter(const verse::material& InMaterial)
{
	for (TFieldIterator<FProperty> It(InMaterial.GetClass()); It; ++It)
	{
		const FObjectProperty* ObjectProperty = CastField<FObjectProperty>(*It);
		if (ObjectProperty != nullptr && ObjectProperty->PropertyClass == verse::texture::StaticClass())
		{
			return ObjectProperty;
		}
	}
	return nullptr;
}

/** The prefab that generated a class (the prefab a placed entity of that class was instanced from), or null. */
static UEntityPrefab* GetPrefab(const UClass* InClass)
{
	return InClass != nullptr ? Cast<UEntityPrefab>(InClass->ClassGeneratedBy) : nullptr;
}

/** Saves the prefabs the map's entities come from, then the map, so every level writes the metadata under test. */
static bool ResaveMapAndPrefabs(UWorld& InWorld, FAutomationTestBase& InTest)
{
	TArray<UEntityPrefab*> Prefabs;
	for (TObjectIterator<verse::entity> It; It; ++It)
	{
		// Only entities saved in the map's own package: the map is saved through its package alone, which would not save an entity stored in
		// its own package (one file per entity)
		if (It->GetPackage() != InWorld.GetPackage() || It->IsTemplate())
		{
			continue;
		}

		// The whole class chain, because a prefab derived from another prefab inherits its levels from both packages.
		for (const UClass* Class = It->GetClass(); Class != nullptr; Class = Class->GetSuperClass())
		{
			if (UEntityPrefab* Prefab = GetPrefab(Class))
			{
				Prefabs.AddUnique(Prefab);
			}
		}
	}

	for (const UEntityPrefab* Prefab : Prefabs)
	{
		InTest.AddInfo(FString::Printf(TEXT("Resaving prefab '%s'."), *Prefab->GetPackage()->GetName()));
	}

	// Prefabs first: saving one drops its class metadata, and the map's store is refreshed after everything is on disk.
	for (UEntityPrefab* Prefab : Prefabs)
	{
		if (!SavePrefab(*Prefab))
		{
			return false;
		}
	}

	return UEditorLoadingAndSavingUtils::SavePackages({ InWorld.GetPackage() }, /*bOnlyDirty*/ false);
}

/** What one slot draws, reduced to what can be compared between the live component and the metadata. */
struct FSlotDrawn
{
	UMaterialInterface* BaseMaterial = nullptr;
	/** The effective value of each scalar parameter the live material wrapper has, by material parameter name. */
	TMap<FName, float> Scalars;
};

/**
 * What a live slot draws: the wrapper's asset, or the mesh's own material when the wrapper names the unassigned default
 * or nothing (FMeshEntityComponentImpl_Mass::NullOutUnassignedDefaultMaterials), with the wrapper's parameter values.
 */
static FSlotDrawn GetLiveSlot(const UStaticMesh& InMesh, int32 InSlotIndex, verse::material* InWrapper)
{
	FSlotDrawn Result;
	UMaterialInterface* Asset = InWrapper != nullptr ? InWrapper->Get<UMaterialInterface>() : nullptr;
	Result.BaseMaterial = Asset != nullptr && Asset != UMaterial::GetDefaultMaterial(MD_Surface) ? Asset : GetMeshSlotMaterial(InMesh, InSlotIndex);

	if (InWrapper != nullptr)
	{
		for (TFieldIterator<FProperty> It(InWrapper->GetClass()); It; ++It)
		{
			if (const FDoubleProperty* DoubleProperty = CastField<FDoubleProperty>(*It))
			{
				Result.Scalars.Add(ParameterNameOf(*DoubleProperty), float(DoubleProperty->GetPropertyValue_InContainer(InWrapper)));
			}
		}
	}

	return Result;
}

/** What the metadata says a slot draws, from the rebuilt array; parameters are read back through the material itself. */
static FSlotDrawn GetMetaDataSlot(const UStaticMesh& InMesh, int32 InSlotIndex, UMaterialInterface* InRebuilt, const TMap<FName, float>& InLiveScalars)
{
	FSlotDrawn Result;
	UMaterialInterface* Drawn = InRebuilt != nullptr ? InRebuilt : GetMeshSlotMaterial(InMesh, InSlotIndex);
	const UMaterialInstanceDynamic* MID = Cast<UMaterialInstanceDynamic>(Drawn);
	Result.BaseMaterial = MID != nullptr ? MID->Parent.Get() : Drawn;

	for (const TPair<FName, float>& Pair : InLiveScalars)
	{
		float Value = 0.f;
		if (Drawn->GetScalarParameterValue(FHashedMaterialParameterInfo(Pair.Key), Value))
		{
			Result.Scalars.Add(Pair.Key, Value);
		}
	}

	return Result;
}

/**
 * The slot-aligned materials the composed record of the entity InStoreEntityId (read through its node of InTree) rebuilds to; one null per slot
 * when the entity has no record. False when the record's materials could not be rebuilt.
 */
static bool RebuildMaterials(const UStaticMesh& InMesh, const UE::EntityMetaData::Read::FResolvedEntityTree& InTree, UE::EntityMetaData::FEntityMetaDataId InStoreEntityId, TArray<TObjectPtr<UMaterialInterface>>& OutMaterials)
{
	using namespace UE::EntityMetaData;

	const FMetaDataUseScope UseScope;
	if (const FEntityMetaDataComposedRecord* Record = Read::FindComposedRecord(InTree, InTree.FindByStoreEntity(InStoreEntityId)))
	{
		// BuildMaterialInstances returns whether any slot is overridden, not whether it built: a record whose slots all draw the mesh's own
		// materials still rebuilds, one null per slot
		FEntityMetaDataMeshComponentMaterials Materials;
		if (!Read::BuildMeshComponentMaterials(*Record, Materials))
		{
			OutMaterials.Reset();
			return false;
		}
		Read::BuildMaterialInstances(Materials, InMesh, nullptr, OutMaterials);
		return true;
	}
	OutMaterials.Reset();
	OutMaterials.SetNum(InMesh.GetStaticMaterials().Num());
	return true;
}

/** How many Verse color parameters CheckColorParameters compared, and how many of them no level overrides on a material whose own alpha is not 1. */
struct FColorsChecked
{
	int32 NumChecked = 0;
	int32 NumUntouchedNotOpaque = 0;
};

/**
 * Compares every Verse color parameter of a live slot wrapper, alpha included, with the material the metadata draws for the slot (InDrawn).
 *
 * The runtime draws the wrapper's MID, which constructing a wrapper builds with every parameter pushed (verse::material InitializeMID,
 * SetMaterialParametersFromProperty). To get that MID, a copy of the wrapper is constructed under the two cvars without which InitializeMID
 * does nothing when nothing can render (-nullrhi), as the KEB_VerseColorReachesMIDOpaque canary does.
 *
 * Why the untouched colors are counted: a Verse color has no alpha, so the MID holds alpha 1 for the color whatever the material's own
 * alpha, overridden or not, unless the material's content keeps its own alpha (KEB_VerseColorReachesMIDOpaque).
 * Example: the test material's MyColorParam has alpha 0. When no level overrides MyColorParam, the MID still holds alpha 1, so a reader
 * that set only the overridden parameters would draw alpha 0 and differ. Such colors (no level overrides them, on a material whose alpha
 * is not 1) are counted in NumUntouchedNotOpaque.
 *
 * A slot whose wrapper names no material or the unassigned default material draws the mesh's own material instead, with no MID: skipped.
 */
static void CheckColorParameters(FAutomationTestBase& InTest, const FString& InWhere, FName InSlotName, verse::material& InWrapper, UMaterialInterface* InDrawn, FColorsChecked& InOutChecked)
{
	UMaterialInterface* Material = InWrapper.Get<UMaterialInterface>();
	if (Material == nullptr || Material == UMaterial::GetDefaultMaterial(MD_Surface) || InDrawn == nullptr)
	{
		return;
	}
	const UE::EntityMetaData::Tests::Utils::FScopedBoolCVar InitMID(UE::EntityMetaData::Tests::Utils::SettingNames::InitMIDOnServer, true);
	const UE::EntityMetaData::Tests::Utils::FScopedBoolCVar SetParameters(UE::EntityMetaData::Tests::Utils::SettingNames::SetInternalMaterialParamsOnServer, true);
	verse::material* Copy = NewObject<verse::material>(GetTransientPackage(), InWrapper.GetClass(), NAME_None, RF_Transient, &InWrapper);
	ON_SCOPE_EXIT
	{
		Copy->MarkAsGarbage();
	};
	const UMaterialInstanceDynamic* LiveMID = Cast<UMaterialInstanceDynamic>(Copy->GetMaterialInterface());
	const UObject* Defaults = InWrapper.GetClass()->GetDefaultObject();
	for (TFieldIterator<FStructProperty> It(InWrapper.GetClass()); It; ++It)
	{
		if (It->Struct == nullptr || It->Struct->GetFName() != StaticStruct<verse::color>()->GetFName())
		{
			continue;
		}
		const FName Parameter = ParameterNameOf(**It);
		FLinearColor LiveValue;
		if (LiveMID == nullptr || !LiveMID->GetVectorParameterValue(FHashedMaterialParameterInfo(Parameter), LiveValue))
		{
			InTest.AddInfo(FString::Printf(TEXT("'%s' slot '%s' color '%s': the runtime builds no MID with it, not compared."), *InWhere, *InSlotName.ToString(), *Parameter.ToString()));
			continue;
		}
		FLinearColor MaterialValue;
		const bool bMaterialHasIt = Material->GetVectorParameterValue(FHashedMaterialParameterInfo(Parameter), MaterialValue);
		const bool bUntouched = It->Identical_InContainer(&InWrapper, Defaults);
		FLinearColor MetaDataValue;
		const bool bDrawnHasIt = InDrawn->GetVectorParameterValue(FHashedMaterialParameterInfo(Parameter), MetaDataValue);
		InTest.AddInfo(FString::Printf(TEXT("'%s' slot '%s' color '%s'%s: material %s, live %s, metadata %s."), *InWhere, *InSlotName.ToString(), *Parameter.ToString(), bUntouched ? TEXT(" (no level overrides it)") : TEXT(""), bMaterialHasIt ? *MaterialValue.ToString() : TEXT("<none>"), *LiveValue.ToString(), bDrawnHasIt ? *MetaDataValue.ToString() : TEXT("<none>")));
		InTest.TestTrue(FString::Printf(TEXT("'%s' slot '%s' color '%s' matches live, alpha included"), *InWhere, *InSlotName.ToString(), *Parameter.ToString()), bDrawnHasIt && MetaDataValue.Equals(LiveValue, KINDA_SMALL_NUMBER));
		++InOutChecked.NumChecked;
		if (bUntouched && bMaterialHasIt && !FMath::IsNearlyEqual(MaterialValue.A, 1.f))
		{
			++InOutChecked.NumUntouchedNotOpaque;
		}
	}
}

/** Compares every slot of one live component against what its entity's metadata rebuilds to. Returns the number of slots checked. */
static int32 CheckComponent(FAutomationTestBase& InTest, const verse::mesh_component& InComponent, const UE::EntityMetaData::Read::FResolvedEntityTree& InTree, UE::EntityMetaData::FEntityMetaDataId InStoreEntityId, FColorsChecked& InOutColors)
{
	using namespace UE::EntityMetaData;

	const UStaticMesh* Mesh = Cast<UStaticMesh>(InComponent.GetUEAsset());
	if (Mesh == nullptr)
	{
		return 0;
	}

	TArray<TObjectPtr<UMaterialInterface>> Rebuilt;
	const FString Where = InTree.GetStore().GetEntityPath(InStoreEntityId).ToString();
	if (!InTest.TestTrue(FString::Printf(TEXT("'%s' rebuilds its materials from its record"), *Where), RebuildMaterials(*Mesh, InTree, InStoreEntityId, Rebuilt)))
	{
		return 0;
	}
	if (!InTest.TestEqual(FString::Printf(TEXT("'%s' rebuilds one material per mesh slot"), *Where), Rebuilt.Num(), Mesh->GetStaticMaterials().Num()))
	{
		return 0;
	}

	TArray<const FObjectProperty*> SlotProperties;
	GetSlotProperties(InComponent, SlotProperties);

	int32 NumChecked = 0;
	for (const FObjectProperty* SlotProperty : SlotProperties)
	{
		const FName SlotName = SlotNameOf(*SlotProperty);
		const int32 SlotIndex = Mesh->GetMaterialIndex(SlotName);
		if (SlotIndex == INDEX_NONE)
		{
			continue;
		}

		verse::material* Wrapper = Cast<verse::material>(SlotProperty->GetObjectPropertyValue_InContainer(&InComponent));
		const FSlotDrawn Live = GetLiveSlot(*Mesh, SlotIndex, Wrapper);
		const FSlotDrawn MetaData = GetMetaDataSlot(*Mesh, SlotIndex, Rebuilt[SlotIndex], Live.Scalars);

		InTest.TestEqual(FString::Printf(TEXT("'%s' slot '%s' draws the same material from metadata as live"), *Where, *SlotName.ToString()), GetPathNameSafe(MetaData.BaseMaterial), GetPathNameSafe(Live.BaseMaterial));

		for (const TPair<FName, float>& Pair : Live.Scalars)
		{
			// A parameter the drawn material does not have cannot affect what is rendered, on either side.
			if (const float* MetaDataValue = MetaData.Scalars.Find(Pair.Key))
			{
				InTest.TestNearlyEqual(FString::Printf(TEXT("'%s' slot '%s' parameter '%s' matches live"), *Where, *SlotName.ToString(), *Pair.Key.ToString()), *MetaDataValue, Pair.Value, KINDA_SMALL_NUMBER);
			}
		}

		if (Wrapper != nullptr)
		{
			CheckColorParameters(InTest, Where, SlotName, *Wrapper, Rebuilt[SlotIndex] != nullptr ? Rebuilt[SlotIndex].Get() : GetMeshSlotMaterial(*Mesh, SlotIndex), InOutColors);
		}

		InTest.AddInfo(FString::Printf(TEXT("'%s' slot '%s': %s%s"), *Where, *SlotName.ToString(), *GetPathNameSafe(Live.BaseMaterial), Live.Scalars.IsEmpty() ? TEXT("") : TEXT(" (with parameters)")));
		++NumChecked;
	}

	return NumChecked;
}

/** Logs what the override system reports for a mesh component's slots and their materials' parameters. */
static void LogOverrideState(FAutomationTestBase& InTest, const verse::mesh_component& InComponent, const FString& InLabel)
{
	InTest.AddInfo(FString::Printf(TEXT("%s: component '%s' tracked=%d archetype='%s' metadata base=%d"), *InLabel, *InComponent.GetPathName(), UE::EntityMetaData::Tests::Utils::IsTrackedByOverrideSystem(InComponent), *GetPathNameSafe(InComponent.GetArchetype()), UE::EntityMetaData::Write::HasMetaDataBase(InComponent)));

	TArray<const FObjectProperty*> SlotProperties;
	GetSlotProperties(InComponent, SlotProperties);
	for (const FObjectProperty* SlotProperty : SlotProperties)
	{
		verse::material* Wrapper = Cast<verse::material>(SlotProperty->GetObjectPropertyValue_InContainer(&InComponent));
		InTest.AddInfo(FString::Printf(TEXT("%s:   slot '%s' op=%d wrapper='%s' class='%s' asset='%s' tracked=%d"), *InLabel, *SlotNameOf(*SlotProperty).ToString(), int32(UE::EntityMetaData::Tests::Utils::GetPropertyOverrideOperation(InComponent, *SlotProperty)), *GetPathNameSafe(Wrapper), *GetNameSafe(Wrapper != nullptr ? Wrapper->GetClass() : nullptr), Wrapper != nullptr ? *UE::EntityMetaData::Tests::Utils::GetWrapperAssetPath(*Wrapper).ToString() : TEXT(""), Wrapper != nullptr && UE::EntityMetaData::Tests::Utils::IsTrackedByOverrideSystem(*Wrapper)));

		if (Wrapper == nullptr)
		{
			continue;
		}

		for (TFieldIterator<FProperty> It(Wrapper->GetClass()); It; ++It)
		{
			if (const FDoubleProperty* DoubleProperty = CastField<FDoubleProperty>(*It))
			{
				InTest.AddInfo(FString::Printf(TEXT("%s:     parameter '%s' (property '%s') = %f op=%d"), *InLabel, *ParameterNameOf(*DoubleProperty).ToString(), *DoubleProperty->GetName(), DoubleProperty->GetPropertyValue_InContainer(Wrapper), int32(UE::EntityMetaData::Tests::Utils::GetPropertyOverrideOperation(*Wrapper, *DoubleProperty))));
			}
		}
	}
}

/** Every entity of the loaded map that draws a static mesh with at least one material slot field, with its record. */
struct FCheckedEntity
{
	verse::entity* Entity = nullptr;
	verse::mesh_component* Mesh = nullptr;
	UE::EntityMetaData::FEntityMetaDataId StoreEntityId;
};

static void GatherEntities(UWorld& InWorld, const UE::EntityMetaData::FEntityMetaDataStore& InStore, TArray<FCheckedEntity>& OutEntities)
{
	for (TObjectIterator<verse::entity> It; It; ++It)
	{
		// Entities of the map, in its package or in their own (one file per entity)
		if (It->GetTypedOuter<UWorld>() != &InWorld || It->IsTemplate())
		{
			continue;
		}

		verse::mesh_component* Mesh = FindMeshComponent(**It);
		if (Mesh == nullptr || Cast<UStaticMesh>(Mesh->GetUEAsset()) == nullptr)
		{
			continue;
		}

		TArray<const FObjectProperty*> SlotProperties;
		GetSlotProperties(*Mesh, SlotProperties);
		if (SlotProperties.IsEmpty())
		{
			continue;
		}

		FCheckedEntity& Checked = OutEntities.AddDefaulted_GetRef();
		Checked.Entity = *It;
		Checked.Mesh = Mesh;
		Checked.StoreEntityId = InStore.FindEntity(FSoftObjectPath(*It));
	}
}

/** R, G and B of a Verse color struct, in declaration order: their property names are Verse-mangled. */
static bool GetColorMembers(const FStructProperty& InColor, const FProperty*& OutR, const FProperty*& OutG, const FProperty*& OutB)
{
	TArray<const FProperty*, TInlineAllocator<3>> Members;
	for (TFieldIterator<FProperty> It(InColor.Struct); It; ++It)
	{
		Members.Add(*It);
	}
	if (Members.Num() < 3)
	{
		return false;
	}
	OutR = Members[0];
	OutG = Members[1];
	OutB = Members[2];
	return true;
}

static FPropertyVisitorPath MakeColorPath(const FStructProperty& InColor, const FProperty* InMember)
{
	TArray<FPropertyVisitorInfo, TInlineAllocator<2>> Infos;
	Infos.Emplace(&InColor);
	if (InMember != nullptr)
	{
		Infos.Emplace(InMember);
	}
	return FPropertyVisitorPath(MakeArrayView(Infos.GetData(), Infos.Num()));
}

/** A color parameter's value and which of its members were overridden. */
struct FColorParameterState
{
	verse::color Value;
	bool bMemberOverridden[3] = {};
};

static FColorParameterState CaptureColorParameter(verse::material& InWrapper, const FStructProperty& InColor, const FProperty* const (&Members)[3])
{
	FColorParameterState State;
	State.Value = *InColor.ContainerPtrToValuePtr<verse::color>(&InWrapper);
	for (int32 Index = 0; Index < 3; ++Index)
	{
		State.bMemberOverridden[Index] = FOverridableManager::Get().GetOverriddenPropertyOperation(&InWrapper, MakeColorPath(InColor, Members[Index])) != EOverriddenPropertyOperation::None;
	}
	return State;
}

/**
 * One of two levels, the truck prefab and an instance of the prefab in the truck map, sets a color parameter whole and the other level sets
 * only the color's G member, the later edit saved last. The metadata must draw what the runtime pushes to the slot's MID.
 *
 * 2 cases:
 *
 * Case 1 - bInPrefabWhole true: the instance sets G and the map is saved, then the prefab sets the whole color and only the prefab is saved.
 *   Drawn: the prefab's whole color with the instance's G over it (the instance is the nearer level and overrides only G).
 *
 * Case 2 - bInPrefabWhole false: the prefab sets G and is saved, then the instance sets the whole color and the map is saved.
 *   Drawn: the instance's whole color alone (the instance overrides the whole color, so the prefab's G does not show).
 *
 * Each case runs on a truck map of its own, generated in a folder of its own (PrepareTruckMap).
 */
static bool RunColorWholeAndMemberCase(FAutomationTestBase& InTest, bool bInPrefabWhole)
{
	using namespace UE::EntityMetaData;

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(InTest, bInPrefabWhole ? TEXT("ColorWholeAndMemberOverrides_PrefabWhole") : TEXT("ColorWholeAndMemberOverrides_InstanceWhole"));
	UE::EntityMetaData::Tests::Content::FTruckMapContent Truck;
	if (!UE::EntityMetaData::Tests::Content::PrepareTruckMap(InTest, TestContent.GetPackagePath(), Truck))
	{
		return true;
	}

	FEditorFileUtils::LoadMap(Truck.MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	UWorld* World = GEditor != nullptr ? GEditor->GetEditorWorldContext().World() : nullptr;
	if (!InTest.TestNotNull(TEXT("The test map loaded"), World) || !InTest.TestTrue(TEXT("The map and its prefabs were resaved"), ResaveMapAndPrefabs(*World, InTest)))
	{
		return false;
	}

	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	if (!InTest.TestNotNull(TEXT("The test world has entity metadata"), WorldMetaData) || !InTest.TestNotNull(TEXT("Class metadata is available"), ClassMetaData))
	{
		return false;
	}
	WorldMetaData->Refresh();
	const FEntityMetaDataStore& Store = WorldMetaData->GetStore();

	// A prefab instance that did not replace the slot's material, with a color parameter the instance does not override yet.
	TArray<FCheckedEntity> Entities;
	GatherEntities(*World, Store, Entities);
	UEntityPrefab* Prefab = nullptr;
	const FObjectProperty* SlotProperty = nullptr;
	const FStructProperty* Color = nullptr;
	FString InstanceWrapperPath;
	FString EntityPath;
	for (const FCheckedEntity& Checked : Entities)
	{
		UEntityPrefab* CheckedPrefab = GetPrefab(Checked.Entity->GetClass());
		if (CheckedPrefab == nullptr || CheckedPrefab->GeneratedClass == nullptr)
		{
			continue;
		}
		TArray<const FObjectProperty*> SlotProperties;
		GetSlotProperties(*Checked.Mesh, SlotProperties);
		for (const FObjectProperty* Candidate : SlotProperties)
		{
			verse::material* Wrapper = Cast<verse::material>(Candidate->GetObjectPropertyValue_InContainer(Checked.Mesh));
			const FStructProperty* CandidateColor = Wrapper != nullptr ? FindColorParameter(*Wrapper) : nullptr;
			if (CandidateColor != nullptr && UE::EntityMetaData::Tests::Utils::GetPropertyOverrideOperation(*Checked.Mesh, *Candidate) != EOverriddenPropertyOperation::Replace && UE::EntityMetaData::Tests::Utils::GetPropertyOverrideOperation(*Wrapper, *CandidateColor) == EOverriddenPropertyOperation::None)
			{
				Prefab = CheckedPrefab;
				SlotProperty = Candidate;
				Color = CandidateColor;
				InstanceWrapperPath = Wrapper->GetPathName();
				EntityPath = Checked.Entity->GetPathName();
				break;
			}
		}
		if (Color != nullptr)
		{
			break;
		}
	}
	if (!InTest.TestNotNull(TEXT("A prefab instance of the truck map has an unreplaced slot whose material has a color parameter it does not override"), Color))
	{
		return false;
	}

	const FProperty* Members[3] = {};
	if (!InTest.TestTrue(TEXT("The color parameter has R, G and B members"), GetColorMembers(*Color, Members[0], Members[1], Members[2])))
	{
		return false;
	}
	const FName ColorName = ParameterNameOf(*Color);
	const FName SlotName = SlotNameOf(*SlotProperty);

	auto FindInstanceWrapper = [&InstanceWrapperPath]() { return FindObject<verse::material>(nullptr, *InstanceWrapperPath); };
	auto FindTemplateWrapper = [Prefab, SlotProperty]() -> verse::material*
	{
		verse::entity* Template = Prefab->GeneratedClass != nullptr ? Prefab->GeneratedClass->GetDefaultObject<verse::entity>() : nullptr;
		verse::mesh_component* TemplateMesh = Template != nullptr ? FindMeshComponent(*Template) : nullptr;
		const FObjectProperty* TemplateSlot = TemplateMesh != nullptr ? CastField<FObjectProperty>(TemplateMesh->GetClass()->FindPropertyByName(SlotProperty->GetFName())) : nullptr;
		return TemplateSlot != nullptr ? Cast<verse::material>(TemplateSlot->GetObjectPropertyValue_InContainer(TemplateMesh)) : nullptr;
	};

	verse::material* InstanceWrapper = FindInstanceWrapper();
	verse::material* TemplateWrapper = FindTemplateWrapper();
	if (!InTest.TestNotNull(TEXT("The instance's wrapper was found"), InstanceWrapper) || !InTest.TestNotNull(TEXT("The prefab's wrapper was found"), TemplateWrapper))
	{
		return false;
	}

	const FColorParameterState TemplateState = CaptureColorParameter(*TemplateWrapper, *Color, Members);
	auto Shift = [](double Value, double Delta) { return Value < 0.5 ? Value + Delta : Value - Delta; };
	const verse::color WholeValue{ Shift(TemplateState.Value.R, 0.35), Shift(TemplateState.Value.G, 0.25), Shift(TemplateState.Value.B, 0.15) };
	const double MemberValue = Shift(TemplateState.Value.G, 0.4);

	auto SaveMap = [World]() { return UEditorLoadingAndSavingUtils::SavePackages({ World->GetPackage() }, /*bOnlyDirty*/ false); };

	auto SetWhole = [&](verse::material& Wrapper) { UE::EntityMetaData::Tests::Utils::EditLikeDetailsPanel({ Color }, [&]() { *Color->ContainerPtrToValuePtr<verse::color>(&Wrapper) = WholeValue; }, Wrapper); };
	auto SetMemberG = [&](verse::material& Wrapper) { UE::EntityMetaData::Tests::Utils::EditLikeDetailsPanel({ Color, Members[1] }, [&]() { Color->ContainerPtrToValuePtr<verse::color>(&Wrapper)->G = MemberValue; }, Wrapper); };

	verse::color ExpectedColor;
	if (bInPrefabWhole)
	{
		// The instance sets G first, then the prefab sets the whole color and only the prefab is saved.
		SetMemberG(*InstanceWrapper);
		if (!InTest.TestTrue(TEXT("The map was saved with the instance's G"), SaveMap()))
		{
			return false;
		}
		SetWhole(*TemplateWrapper);
		if (!InTest.TestTrue(TEXT("The prefab was saved with its whole color"), SavePrefab(*Prefab)))
		{
			return false;
		}
		ExpectedColor = verse::color{ WholeValue.R, MemberValue, WholeValue.B };
	}
	else
	{
		// The prefab sets G first, then the instance sets the whole color and the map is saved.
		SetMemberG(*TemplateWrapper);
		if (!InTest.TestTrue(TEXT("The prefab was saved with its G"), SavePrefab(*Prefab)))
		{
			return false;
		}
		InstanceWrapper = FindInstanceWrapper();
		if (!InTest.TestNotNull(TEXT("The instance's wrapper is found again"), InstanceWrapper))
		{
			return false;
		}
		SetWhole(*InstanceWrapper);
		if (!InTest.TestTrue(TEXT("The map was saved with the instance's whole color"), SaveMap()))
		{
			return false;
		}
		ExpectedColor = WholeValue;
	}
	WorldMetaData->Refresh();

	const FEntityMetaDataId StoreEntityId = Store.FindEntity(FSoftObjectPath(EntityPath));
	InstanceWrapper = FindInstanceWrapper();
	verse::mesh_component* InstanceMesh = InstanceWrapper != nullptr ? Cast<verse::mesh_component>(InstanceWrapper->GetOuter()) : nullptr;
	const UStaticMesh* Mesh = InstanceMesh != nullptr ? Cast<UStaticMesh>(InstanceMesh->GetUEAsset()) : nullptr;
	const int32 SlotIndex = Mesh != nullptr ? Mesh->GetMaterialIndex(SlotName) : INDEX_NONE;
	if (!InTest.TestTrue(TEXT("The instance has a metadata record"), StoreEntityId.IsSet()) || !InTest.TestTrue(TEXT("The instance's slot is on its mesh"), SlotIndex != INDEX_NONE))
	{
		return false;
	}
	if (!InTest.TestNotNull(TEXT("The instance's mesh"), Mesh))
	{
		return false;
	}

	TArray<TObjectPtr<UMaterialInterface>> Rebuilt;
	const UE::EntityMetaData::Read::FResolvedEntityTree* EntityTree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(World);
	if (!InTest.TestNotNull(TEXT("The world's resolved entity tree"), EntityTree) || !InTest.TestTrue(FString::Printf(TEXT("'%s' rebuilds its materials, its slot among them"), *EntityPath), RebuildMaterials(*Mesh, *EntityTree, StoreEntityId, Rebuilt) && Rebuilt.IsValidIndex(SlotIndex)))
	{
		return false;
	}
	UMaterialInterface* Drawn = Rebuilt[SlotIndex] != nullptr ? Rebuilt[SlotIndex].Get() : GetMeshSlotMaterial(*Mesh, SlotIndex);
	// What the runtime pushes to the slot's MID for this Verse color (VerseMaterialReflection's SetMaterialParametersFromProperty): alpha 1,
	// or the material's for content that keeps it (KEB_VerseColorReachesMIDOpaque)
	const UMaterialInstance* DrawnInstance = Cast<UMaterialInstance>(Drawn);
	const FLinearColor Expected = UE::EntityMetaData::Tests::Utils::GetVerseColorOnMaterial(verse::Colors::ToFLinearColor(ExpectedColor), Color, DrawnInstance != nullptr ? DrawnInstance->Parent.Get() : nullptr, ColorName);
	FLinearColor Actual;
	if (InTest.TestTrue(FString::Printf(TEXT("'%s' draws a material with vector parameter '%s'"), *EntityPath, *ColorName.ToString()), Drawn->GetVectorParameterValue(FHashedMaterialParameterInfo(ColorName), Actual)))
	{
		InTest.TestTrue(FString::Printf(TEXT("'%s' (%s): expected %s, got %s"), *EntityPath, bInPrefabWhole ? TEXT("prefab whole, instance G") : TEXT("prefab G, instance whole"), *Expected.ToString(), *Actual.ToString()), Actual.Equals(Expected, KINDA_SMALL_NUMBER));
	}
	return true;
}

} // namespace UE::EntityMetaData::Tests::MaterialOverrides

/**
 * Material slot and material parameter overrides reach the metadata in source form, and the metadata rebuilds exactly the materials the
 * live components draw.
 *
 * The content is the truck map, generated in the test's own folder (PrepareTruckMap): two instances of the truck prefab, whose mesh's Tan
 * slot holds a wrapper of the test material (scalar, color and texture parameters). The first instance, Truck_Instance, overrides the
 * scalar MyScalarParam (2, over the prefab's 0.6); the second, Truck_Instance2, replaces the wrapper of its Base slot.
 *
 * Step 1 - resaves the map and the prefabs it places, then compares slot by slot what each live component draws with what the array
 * BuildMaterialInstances builds from the composed record's material values:
 *   - the material (the slot field, with the unassigned default mapped to the mesh's own material);
 *   - each scalar parameter's effective value;
 *   - each Verse color parameter's value, alpha included, against the MID the runtime builds for the wrapper (CheckColorParameters). At least
 *     one compared color must be one no level overrides on a material whose own alpha is not 1, the case of KEB_VerseColorReachesMIDOpaque
 *     (the test material's MyColorParam has alpha 0).
 *
 * Step 2 - edits one scalar parameter on the prefab and saves only the prefab, without resaving the map: an instance that did not override
 * that parameter must draw the prefab's new value, and an instance that did must keep its own value.
 *
 * Step 3 - sets the prefab's parameter back, then overrides a vector and a texture parameter on an instance that did not replace the slot's
 * wrapper, and saves the map: the material rebuilt for that instance holds both overrides.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataMaterialOverridesTest, UE_ENTITY_METADATA_MANUAL_TESTS ".MaterialOverrides", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataMaterialOverridesTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	// The truck map keeps its entities in its own package, which is the package these tests save
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS_WITH(/*bOneFilePerEntity*/ false, /*bVerseMaterialsWithoutRendering*/ true);
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::MaterialOverrides;

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("MaterialOverrides"));
	UE::EntityMetaData::Tests::Content::FTruckMapContent Truck;
	if (!UE::EntityMetaData::Tests::Content::PrepareTruckMap(*this, TestContent.GetPackagePath(), Truck))
	{
		return true;
	}

	FEditorFileUtils::LoadMap(Truck.MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);

	UWorld* World = GEditor != nullptr ? GEditor->GetEditorWorldContext().World() : nullptr;
	UTEST_NOT_NULL("The test map loaded", World);

	UTEST_TRUE("The map and its prefabs were resaved", ResaveMapAndPrefabs(*World, *this));

	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("The test world has entity metadata", WorldMetaData);
	WorldMetaData->Refresh();

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata is available to resolve against", ClassMetaData);

	const FEntityMetaDataStore& Store = WorldMetaData->GetStore();

	TArray<FCheckedEntity> Entities;
	GatherEntities(*World, Store, Entities);
	UTEST_TRUE("The map places at least one mesh with material slot fields", !Entities.IsEmpty());

	for (const FCheckedEntity& Checked : Entities)
	{
		LogOverrideState(*this, *Checked.Mesh, TEXT("instance"));
		for (const UClass* Class = Checked.Entity->GetClass(); Class != nullptr; Class = Class->GetSuperClass())
		{
			if (UEntityPrefab* Prefab = GetPrefab(Class))
			{
				verse::entity* PrefabTemplate = Prefab->GeneratedClass != nullptr ? Prefab->GeneratedClass->GetDefaultObject<verse::entity>() : nullptr;
				if (verse::mesh_component* PrefabMesh = PrefabTemplate != nullptr ? FindMeshComponent(*PrefabTemplate) : nullptr)
				{
					LogOverrideState(*this, *PrefabMesh, FString::Printf(TEXT("prefab %s"), *Prefab->GetName()));
				}
			}
		}
	}

	int32 NumSlots = 0;
	FColorsChecked Colors;
	Read::FResolvedEntityTree* Tree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(World);
	UTEST_NOT_NULL("The map has a resolved entity tree", Tree);
	for (const FCheckedEntity& Checked : Entities)
	{
		if (!TestTrue(FString::Printf(TEXT("'%s' has a metadata record"), *Checked.Entity->GetPathName()), Checked.StoreEntityId.IsSet()))
		{
			continue;
		}

		TestTrue(FString::Printf(TEXT("'%s' metadata is usable (%s)"), *Checked.Entity->GetPathName(), *LexToString(Store.GetEntityIssues(Checked.StoreEntityId))), Store.IsEntityUsable(Checked.StoreEntityId));
		NumSlots += CheckComponent(*this, *Checked.Mesh, *Tree, Checked.StoreEntityId, Colors);
	}
	AddInfo(FString::Printf(TEXT("Checked %d slots on %d entities; %d color parameters, %d of them overridden by no level on a material whose alpha is not 1."), NumSlots, Entities.Num(), Colors.NumChecked, Colors.NumUntouchedNotOpaque));
	TestTrue(TEXT("KEB_VerseColorReachesMIDOpaque: a color parameter no level overrides, on a material whose alpha is not 1, was compared with the runtime"), Colors.NumUntouchedNotOpaque > 0);

	// Propagation: a prefab edit reaches the instances that did not override it, with no map resave.
	UEntityPrefab* Prefab = nullptr;
	for (const FCheckedEntity& Checked : Entities)
	{
		if ((Prefab = GetPrefab(Checked.Entity->GetClass())) != nullptr)
		{
			break;
		}
	}
	UTEST_NOT_NULL("An entity of the truck map is a prefab instance", Prefab);
	UTEST_NOT_NULL("The prefab has its generated class", Prefab->GeneratedClass.Get());

	verse::entity* Template = Prefab->GeneratedClass->GetDefaultObject<verse::entity>();
	verse::mesh_component* TemplateMesh = Template != nullptr ? FindMeshComponent(*Template) : nullptr;
	UTEST_NOT_NULL("The truck prefab's root has a mesh component", TemplateMesh);

	// The first slot of the template whose material has a scalar parameter.
	const FObjectProperty* EditedSlot = nullptr;
	verse::material* TemplateWrapper = nullptr;
	const FDoubleProperty* EditedParameter = nullptr;
	{
		TArray<const FObjectProperty*> SlotProperties;
		GetSlotProperties(*TemplateMesh, SlotProperties);
		for (const FObjectProperty* SlotProperty : SlotProperties)
		{
			verse::material* Wrapper = Cast<verse::material>(SlotProperty->GetObjectPropertyValue_InContainer(TemplateMesh));
			if (const FDoubleProperty* Parameter = Wrapper != nullptr ? FindScalarParameter(*Wrapper) : nullptr)
			{
				EditedSlot = SlotProperty;
				TemplateWrapper = Wrapper;
				EditedParameter = Parameter;
				break;
			}
		}
	}
	UTEST_NOT_NULL("A slot of the truck prefab has a material with a scalar parameter", EditedParameter);

	const FName EditedSlotName = SlotNameOf(*EditedSlot);
	const FName EditedParameterName = ParameterNameOf(*EditedParameter);
	const double OriginalValue = EditedParameter->GetPropertyValue_InContainer(TemplateWrapper);
	const double EditedValue = OriginalValue + 0.375;
	const FPropertyVisitorPath ParameterPath{ FPropertyVisitorInfo(EditedParameter) };
	const bool bWasOverridden = UE::EntityMetaData::Tests::Utils::GetPropertyOverrideOperation(*TemplateWrapper, *EditedParameter) != EOverriddenPropertyOperation::None;
	AddInfo(FString::Printf(TEXT("Editing '%s' slot '%s' parameter '%s' on the prefab: %f -> %f (overridden on the prefab before: %s)."), *Prefab->GetPathName(), *EditedSlotName.ToString(), *EditedParameterName.ToString(), OriginalValue, EditedValue, bWasOverridden ? TEXT("yes") : TEXT("no")));

	// Saving a prefab compiles it, which reinstances its class default object and every placed instance, so nothing held
	// across a save is valid afterwards: the template's material wrapper and the map's entities are found again each time.
	auto FindTemplateWrapper = [Prefab, EditedSlot]() -> verse::material*
	{
		verse::entity* CurrentTemplate = Prefab->GeneratedClass != nullptr ? Prefab->GeneratedClass->GetDefaultObject<verse::entity>() : nullptr;
		verse::mesh_component* CurrentMesh = CurrentTemplate != nullptr ? FindMeshComponent(*CurrentTemplate) : nullptr;
		return CurrentMesh != nullptr ? Cast<verse::material>(EditedSlot->GetObjectPropertyValue_InContainer(CurrentMesh)) : nullptr;
	};

	auto SetAndSave = [&](double Value, bool bOverride) -> bool
	{
		TemplateWrapper = FindTemplateWrapper();
		if (TemplateWrapper == nullptr)
		{
			return false;
		}

		EditedParameter->SetPropertyValue_InContainer(TemplateWrapper, Value);
		if (bOverride)
		{
			FOverridableManager::Get().OverrideProperty(TemplateWrapper, ParameterPath);
		}
		else
		{
			FOverridableManager::Get().ClearOverriddenProperty(TemplateWrapper, ParameterPath);
		}
		return SavePrefab(*Prefab);
	};

	UTEST_TRUE("The prefab parameter was changed and the prefab saved", SetAndSave(EditedValue, true));

	// The save above reinstanced the placed entities; see FindTemplateWrapper. The tree is flushed with the store's changes the save made
	Entities.Reset();
	GatherEntities(*World, Store, Entities);
	Tree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(World);
	UTEST_NOT_NULL("The map has a resolved entity tree after the prefab save", Tree);

	if (verse::material* SavedWrapper = FindTemplateWrapper())
	{
		TestNearlyEqual(TEXT("The prefab's edit survived the compile its save triggered"), EditedParameter->GetPropertyValue_InContainer(SavedWrapper), EditedValue, double(KINDA_SMALL_NUMBER));
	}

	int32 NumFollowing = 0;
	int32 NumKeeping = 0;
	for (const FCheckedEntity& Checked : Entities)
	{
		if (!Checked.StoreEntityId.IsSet() || GetPrefab(Checked.Entity->GetClass()) != Prefab)
		{
			AddInfo(FString::Printf(TEXT("'%s' skipped: record %d, prefab '%s'."), *Checked.Entity->GetPathName(), Checked.StoreEntityId.Index, *GetPathNameSafe(GetPrefab(Checked.Entity->GetClass()))));
			continue;
		}

		const UStaticMesh* Mesh = Cast<UStaticMesh>(Checked.Mesh->GetUEAsset());
		const FObjectProperty* InstanceSlot = CastField<FObjectProperty>(Checked.Mesh->GetClass()->FindPropertyByName(EditedSlot->GetFName()));
		verse::material* InstanceWrapper = InstanceSlot != nullptr ? Cast<verse::material>(InstanceSlot->GetObjectPropertyValue_InContainer(Checked.Mesh)) : nullptr;
		const int32 SlotIndex = Mesh != nullptr ? Mesh->GetMaterialIndex(EditedSlotName) : INDEX_NONE;
		if (InstanceWrapper == nullptr || SlotIndex == INDEX_NONE)
		{
			AddInfo(FString::Printf(TEXT("'%s' skipped: slot property %d, wrapper '%s', slot index %d."), *Checked.Entity->GetPathName(), InstanceSlot != nullptr, *GetPathNameSafe(InstanceWrapper), SlotIndex));
			continue;
		}

		// The instance keeps its own value when it replaced the slot's material or overrode this parameter; otherwise it
		// inherits the prefab's new one. The prefab save reinstanced the placed entities (gathered again above); the live
		// instance's value read here is what an overriding instance keeps.
		const bool bSlotReplaced = UE::EntityMetaData::Tests::Utils::GetPropertyOverrideOperation(*Checked.Mesh, *InstanceSlot) == EOverriddenPropertyOperation::Replace;
		const FDoubleProperty* InstanceParameter = CastField<FDoubleProperty>(InstanceWrapper->GetClass()->FindPropertyByName(EditedParameter->GetFName()));
		const bool bParameterOverridden = InstanceParameter != nullptr && UE::EntityMetaData::Tests::Utils::GetPropertyOverrideOperation(*InstanceWrapper, *InstanceParameter) != EOverriddenPropertyOperation::None;
		const bool bKeepsOwn = bSlotReplaced || bParameterOverridden;
		const double Expected = bKeepsOwn ? (InstanceParameter != nullptr ? InstanceParameter->GetPropertyValue_InContainer(InstanceWrapper) : OriginalValue) : EditedValue;

		TArray<TObjectPtr<UMaterialInterface>> Rebuilt;
		if (!TestTrue(FString::Printf(TEXT("'%s' rebuilds its materials, the edited slot among them"), *Checked.Entity->GetPathName()), RebuildMaterials(*Mesh, *Tree, Checked.StoreEntityId, Rebuilt) && Rebuilt.IsValidIndex(SlotIndex)))
		{
			continue;
		}
		UMaterialInterface* Drawn = Rebuilt[SlotIndex] != nullptr ? Rebuilt[SlotIndex].Get() : GetMeshSlotMaterial(*Mesh, SlotIndex);

		float Actual = 0.f;
		const bool bFound = Drawn->GetScalarParameterValue(FHashedMaterialParameterInfo(EditedParameterName), Actual);
		const FString Where = Checked.Entity->GetPathName();
		// An instance that replaced the slot with a material lacking the parameter keeps drawing that material, so the
		// parameter must be absent from what the metadata rebuilds as well.
		if (InstanceParameter == nullptr)
		{
			TestFalse(FString::Printf(TEXT("'%s' draws its own material, which has no parameter '%s'"), *Where, *EditedParameterName.ToString()), bFound);
		}
		else if (TestTrue(FString::Printf(TEXT("'%s' draws a material with parameter '%s'"), *Where, *EditedParameterName.ToString()), bFound))
		{
			TestNearlyEqual(FString::Printf(TEXT("'%s' %s the prefab's edit"), *Where, bKeepsOwn ? TEXT("keeps its own value against") : TEXT("follows")), double(Actual), Expected, double(KINDA_SMALL_NUMBER));
		}
		(bKeepsOwn ? NumKeeping : NumFollowing) += 1;
	}
	AddInfo(FString::Printf(TEXT("After the prefab edit: %d instances follow it, %d keep their own value."), NumFollowing, NumKeeping));
	TestTrue(TEXT("An instance that did not override the parameter was compared after the prefab edit"), NumFollowing > 0);
	TestTrue(TEXT("An instance that overrode the parameter was compared after the prefab edit"), NumKeeping > 0);

	UTEST_TRUE("The prefab's parameter was set back", SetAndSave(OriginalValue, bWasOverridden));

	// Every material parameter kind: scalar (checked above), vector and texture. Texture parameters are not editable in the
	// details panel, so both are overridden here the way an edit would record them: new value, then marked overridden.
	Entities.Reset();
	GatherEntities(*World, Store, Entities);

	verse::mesh_component* EditedMesh = nullptr;
	verse::material* EditedWrapper = nullptr;
	for (const FCheckedEntity& Checked : Entities)
	{
		const FObjectProperty* InstanceSlot = CastField<FObjectProperty>(Checked.Mesh->GetClass()->FindPropertyByName(EditedSlot->GetFName()));
		verse::material* Wrapper = InstanceSlot != nullptr ? Cast<verse::material>(InstanceSlot->GetObjectPropertyValue_InContainer(Checked.Mesh)) : nullptr;
		if (Wrapper != nullptr && GetPrefab(Checked.Entity->GetClass()) == Prefab && UE::EntityMetaData::Tests::Utils::GetPropertyOverrideOperation(*Checked.Mesh, *InstanceSlot) != EOverriddenPropertyOperation::Replace)
		{
			EditedMesh = Checked.Mesh;
			EditedWrapper = Wrapper;
			break;
		}
	}
	const FStructProperty* ColorParameter = EditedWrapper != nullptr ? FindColorParameter(*EditedWrapper) : nullptr;
	const FObjectProperty* TextureParameter = EditedWrapper != nullptr ? FindTextureParameter(*EditedWrapper) : nullptr;
	UTEST_NOT_NULL("An instance's slot material has a vector parameter (the test material's MyColorParam)", ColorParameter);
	UTEST_NOT_NULL("An instance's slot material has a texture parameter (the test material's MyTextureParam)", TextureParameter);

	const FName ColorName = ParameterNameOf(*ColorParameter);
	const FName TextureName = ParameterNameOf(*TextureParameter);
	const FLinearColor EditedColor(0.25f, 0.5f, 0.75f, 1.f);
	// Not the engine's DefaultTexture: that is what an unset texture parameter defaults to, so it would not show an override.
	const FSoftObjectPath EditedTexturePath(TEXT("/Engine/EngineResources/WhiteSquareTexture.WhiteSquareTexture"));

	const FPropertyVisitorPath ColorPath{ FPropertyVisitorInfo(ColorParameter) };
	const FPropertyVisitorPath TexturePath{ FPropertyVisitorInfo(TextureParameter) };

	AddInfo(FString::Printf(TEXT("Overriding '%s' and '%s' on '%s'."), *ColorName.ToString(), *TextureName.ToString(), *EditedWrapper->GetPathName()));

	auto SaveMap = [World]()
	{
		return UEditorLoadingAndSavingUtils::SavePackages({ World->GetPackage() }, /*bOnlyDirty*/ false);
	};

	*ColorParameter->ContainerPtrToValuePtr<verse::color>(EditedWrapper) = verse::Colors::ToColor(EditedColor);
	FOverridableManager::Get().OverrideProperty(EditedWrapper, ColorPath);

	verse::texture* EditedTexture = NewObject<verse::texture>(EditedWrapper, verse::texture::StaticClass(), NAME_None, EditedWrapper->GetMaskedFlags(RF_PropagateToSubObjects));
	EditedTexture->SetAssetPath(EditedTexturePath.ToString());
	TextureParameter->SetObjectPropertyValue_InContainer(EditedWrapper, EditedTexture);
	FOverridableManager::Get().OverrideProperty(EditedWrapper, TexturePath);

	UTEST_TRUE("The map was saved with the vector and texture overrides", SaveMap());
	WorldMetaData->Refresh();

	const UE::EntityMetaData::FEntityMetaDataId EditedRecord = Store.FindEntity(FSoftObjectPath(EditedMesh->GetEntity()));
	UTEST_TRUE("The edited instance has a metadata record", EditedRecord.IsSet());

	const UStaticMesh* EditedStaticMesh = Cast<UStaticMesh>(EditedMesh->GetUEAsset());
	UTEST_NOT_NULL("The edited instance's static mesh", EditedStaticMesh);
	const int32 SlotIndex = EditedStaticMesh->GetMaterialIndex(EditedSlotName);
	UTEST_TRUE("The edited slot is on the mesh", SlotIndex != INDEX_NONE);
	UTexture* ExpectedTexture = Cast<UTexture>(EditedTexturePath.TryLoad());
	UTEST_NOT_NULL("The texture the test assigns exists", ExpectedTexture);

	TArray<TObjectPtr<UMaterialInterface>> Rebuilt;
	const UE::EntityMetaData::Read::FResolvedEntityTree* EditedTree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(World);
	UTEST_NOT_NULL("The world's resolved entity tree", EditedTree);
	UTEST_TRUE("The edited entity rebuilds its materials, the edited slot among them", RebuildMaterials(*EditedStaticMesh, *EditedTree, EditedRecord, Rebuilt) && Rebuilt.IsValidIndex(SlotIndex));
	UMaterialInterface* Drawn = Rebuilt[SlotIndex] != nullptr ? Rebuilt[SlotIndex].Get() : GetMeshSlotMaterial(*EditedStaticMesh, SlotIndex);
	const FString Where = EditedMesh->GetEntity()->GetPathName();

	FLinearColor Color;
	UTEST_TRUE(FString::Printf(TEXT("'%s' draws a material with vector parameter '%s'"), *Where, *ColorName.ToString()), Drawn->GetVectorParameterValue(FHashedMaterialParameterInfo(ColorName), Color));
	// A color has no alpha: the runtime writes 1, or keeps the material's for content that asks for it (KEB_VerseColorReachesMIDOpaque)
	const UMaterialInstance* DrawnInstance = Cast<UMaterialInstance>(Drawn);
	const FLinearColor ExpectedColor = UE::EntityMetaData::Tests::Utils::GetVerseColorOnMaterial(EditedColor, ColorParameter, DrawnInstance != nullptr ? DrawnInstance->Parent.Get() : nullptr, ColorName);
	TestTrue(FString::Printf(TEXT("'%s' vector parameter matches the override (%s, expected %s)"), *Where, *Color.ToString(), *ExpectedColor.ToString()), Color.Equals(ExpectedColor, KINDA_SMALL_NUMBER));

	UTexture* Texture = nullptr;
	UTEST_TRUE(FString::Printf(TEXT("'%s' draws a material with texture parameter '%s'"), *Where, *TextureName.ToString()), Drawn->GetTextureParameterValue(FHashedMaterialParameterInfo(TextureName), Texture));
	TestEqual(FString::Printf(TEXT("'%s' texture parameter matches the override"), *Where), GetPathNameSafe(Texture), GetPathNameSafe(ExpectedTexture));

	// The scalar parameter still draws the instance's live value: an override the instance made earlier stays its own.
	float Scalar = 0.f;
	if (Drawn->GetScalarParameterValue(FHashedMaterialParameterInfo(EditedParameterName), Scalar))
	{
		TestNearlyEqual(FString::Printf(TEXT("'%s' keeps its scalar override next to the new ones"), *Where), double(Scalar), EditedParameter->GetPropertyValue_InContainer(EditedWrapper), double(KINDA_SMALL_NUMBER));
	}

	return true;
}

/**
 * A color material parameter overridden member by member reaches the metadata member by member, as the override system tracks it: the
 * members an instance did not override keep following the prefab.
 *
 * The content is the truck map, generated in the test's own folder (PrepareTruckMap): two instances of the truck prefab. An instance whose
 * slot wrapper is the prefab's overrides only G of a color parameter, and the prefab then changes only R, saving only the prefab.
 * Expected: what the metadata rebuilds for the instance draws the prefab's new R, the instance's own G, and the prefab's B. A record of
 * the instance's whole color would keep the instance's stale R instead. Both edits are made through the same edit notifications the
 * details panel sends.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataColorMemberOverridesTest, UE_ENTITY_METADATA_MANUAL_TESTS ".ColorMemberOverrides", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataColorMemberOverridesTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	// The truck map keeps its entities in its own package, which is the package these tests save
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS_WITH(/*bOneFilePerEntity*/ false, /*bVerseMaterialsWithoutRendering*/ true);
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::MaterialOverrides;

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ColorMemberOverrides"));
	UE::EntityMetaData::Tests::Content::FTruckMapContent Truck;
	if (!UE::EntityMetaData::Tests::Content::PrepareTruckMap(*this, TestContent.GetPackagePath(), Truck))
	{
		return true;
	}

	FEditorFileUtils::LoadMap(Truck.MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	UWorld* World = GEditor != nullptr ? GEditor->GetEditorWorldContext().World() : nullptr;
	UTEST_NOT_NULL("The test map loaded", World);
	UTEST_TRUE("The map and its prefabs were resaved", ResaveMapAndPrefabs(*World, *this));

	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("The test world has entity metadata", WorldMetaData);
	WorldMetaData->Refresh();
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata is available to resolve against", ClassMetaData);
	const FEntityMetaDataStore& Store = WorldMetaData->GetStore();

	// A prefab instance that did not replace the slot's material, with a color parameter the instance does not override yet.
	TArray<FCheckedEntity> Entities;
	GatherEntities(*World, Store, Entities);
	UEntityPrefab* Prefab = nullptr;
	const FObjectProperty* SlotProperty = nullptr;
	const FStructProperty* Color = nullptr;
	FString InstanceWrapperPath;
	FString EntityPath;
	for (const FCheckedEntity& Checked : Entities)
	{
		UEntityPrefab* CheckedPrefab = GetPrefab(Checked.Entity->GetClass());
		if (CheckedPrefab == nullptr || CheckedPrefab->GeneratedClass == nullptr)
		{
			continue;
		}

		TArray<const FObjectProperty*> SlotProperties;
		GetSlotProperties(*Checked.Mesh, SlotProperties);
		for (const FObjectProperty* Candidate : SlotProperties)
		{
			verse::material* Wrapper = Cast<verse::material>(Candidate->GetObjectPropertyValue_InContainer(Checked.Mesh));
			const FStructProperty* CandidateColor = Wrapper != nullptr ? FindColorParameter(*Wrapper) : nullptr;
			if (CandidateColor != nullptr && UE::EntityMetaData::Tests::Utils::GetPropertyOverrideOperation(*Checked.Mesh, *Candidate) != EOverriddenPropertyOperation::Replace && UE::EntityMetaData::Tests::Utils::GetPropertyOverrideOperation(*Wrapper, *CandidateColor) == EOverriddenPropertyOperation::None)
			{
				Prefab = CheckedPrefab;
				SlotProperty = Candidate;
				Color = CandidateColor;
				InstanceWrapperPath = Wrapper->GetPathName();
				EntityPath = Checked.Entity->GetPathName();
				break;
			}
		}
		if (Color != nullptr)
		{
			break;
		}
	}
	UTEST_NOT_NULL("A prefab instance of the truck map has an unreplaced slot whose material has a color parameter it does not override", Color);

	const FProperty* Members[3] = {};
	UTEST_TRUE("The color parameter has R, G and B members", GetColorMembers(*Color, Members[0], Members[1], Members[2]));
	const FName ColorName = ParameterNameOf(*Color);
	const FName SlotName = SlotNameOf(*SlotProperty);

	auto FindInstanceWrapper = [&InstanceWrapperPath]() { return FindObject<verse::material>(nullptr, *InstanceWrapperPath); };

	// Saving a prefab reinstances its class default object, so the template's wrapper is found again each time.
	auto FindTemplateWrapper = [Prefab, SlotProperty]() -> verse::material*
	{
		verse::entity* Template = Prefab->GeneratedClass != nullptr ? Prefab->GeneratedClass->GetDefaultObject<verse::entity>() : nullptr;
		verse::mesh_component* TemplateMesh = Template != nullptr ? FindMeshComponent(*Template) : nullptr;
		const FObjectProperty* TemplateSlot = TemplateMesh != nullptr ? CastField<FObjectProperty>(TemplateMesh->GetClass()->FindPropertyByName(SlotProperty->GetFName())) : nullptr;
		return TemplateSlot != nullptr ? Cast<verse::material>(TemplateSlot->GetObjectPropertyValue_InContainer(TemplateMesh)) : nullptr;
	};

	verse::material* InstanceWrapper = FindInstanceWrapper();
	verse::material* TemplateWrapper = FindTemplateWrapper();
	UTEST_NOT_NULL("The instance's wrapper was found", InstanceWrapper);
	UTEST_NOT_NULL("The prefab's wrapper was found", TemplateWrapper);

	const FColorParameterState InstanceState = CaptureColorParameter(*InstanceWrapper, *Color, Members);
	const FColorParameterState TemplateState = CaptureColorParameter(*TemplateWrapper, *Color, Members);
	const double InstanceG = TemplateState.Value.G < 0.5 ? TemplateState.Value.G + 0.3 : TemplateState.Value.G - 0.3;
	const double PrefabR = TemplateState.Value.R < 0.5 ? TemplateState.Value.R + 0.4 : TemplateState.Value.R - 0.4;
	AddInfo(FString::Printf(TEXT("Instance '%s' slot '%s' parameter '%s': instance sets G %f -> %f, then the prefab sets R %f -> %f (prefab B %f)."), *EntityPath, *SlotName.ToString(), *ColorName.ToString(), InstanceState.Value.G, InstanceG, TemplateState.Value.R, PrefabR, TemplateState.Value.B));

	auto SaveMap = [World]() { return UEditorLoadingAndSavingUtils::SavePackages({ World->GetPackage() }, /*bOnlyDirty*/ false); };

	// The instance overrides G only.
	UE::EntityMetaData::Tests::Utils::EditLikeDetailsPanel({ Color, Members[1] }, [&]() { Color->ContainerPtrToValuePtr<verse::color>(InstanceWrapper)->G = InstanceG; }, *InstanceWrapper);
	TestTrue("The instance overrides G", FOverridableManager::Get().GetOverriddenPropertyOperation(InstanceWrapper, MakeColorPath(*Color, Members[1])) != EOverriddenPropertyOperation::None);
	TestTrue("The instance does not override R", FOverridableManager::Get().GetOverriddenPropertyOperation(InstanceWrapper, MakeColorPath(*Color, Members[0])) == EOverriddenPropertyOperation::None);
	UTEST_TRUE("The map was saved with the instance's G override", SaveMap());

	// The prefab then changes R only, and only the prefab is saved.
	UE::EntityMetaData::Tests::Utils::EditLikeDetailsPanel({ Color, Members[0] }, [&]() { Color->ContainerPtrToValuePtr<verse::color>(TemplateWrapper)->R = PrefabR; }, *TemplateWrapper);
	UTEST_TRUE("The prefab was saved with its R edit", SavePrefab(*Prefab));
	WorldMetaData->Refresh();

	const UE::EntityMetaData::FEntityMetaDataId StoreEntityId = Store.FindEntity(FSoftObjectPath(EntityPath));
	UTEST_TRUE("The instance has a metadata record", StoreEntityId.IsSet());

	InstanceWrapper = FindInstanceWrapper();
	verse::mesh_component* InstanceMesh = InstanceWrapper != nullptr ? Cast<verse::mesh_component>(InstanceWrapper->GetOuter()) : nullptr;
	const UStaticMesh* Mesh = InstanceMesh != nullptr ? Cast<UStaticMesh>(InstanceMesh->GetUEAsset()) : nullptr;
	UTEST_NOT_NULL("The instance's static mesh", Mesh);
	const int32 SlotIndex = Mesh->GetMaterialIndex(SlotName);
	UTEST_TRUE("The instance's slot is on its mesh", SlotIndex != INDEX_NONE);

	TArray<TObjectPtr<UMaterialInterface>> Rebuilt;
	const UE::EntityMetaData::Read::FResolvedEntityTree* InstanceTree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(World);
	UTEST_NOT_NULL("The world's resolved entity tree", InstanceTree);
	UTEST_TRUE("The instance rebuilds its materials, its slot among them", RebuildMaterials(*Mesh, *InstanceTree, StoreEntityId, Rebuilt) && Rebuilt.IsValidIndex(SlotIndex));
	UMaterialInterface* Drawn = Rebuilt[SlotIndex] != nullptr ? Rebuilt[SlotIndex].Get() : GetMeshSlotMaterial(*Mesh, SlotIndex);
	// Alpha 1, or the material's for content that keeps it (KEB_VerseColorReachesMIDOpaque)
	const UMaterialInstance* DrawnInstance = Cast<UMaterialInstance>(Drawn);
	const FLinearColor Expected = UE::EntityMetaData::Tests::Utils::GetVerseColorOnMaterial(FLinearColor(float(PrefabR), float(InstanceG), float(TemplateState.Value.B), 1.f), Color, DrawnInstance != nullptr ? DrawnInstance->Parent.Get() : nullptr, ColorName);
	const FString Where = EntityPath;

	FLinearColor Actual;
	UTEST_TRUE(FString::Printf(TEXT("'%s' draws a material with vector parameter '%s'"), *Where, *ColorName.ToString()), Drawn->GetVectorParameterValue(FHashedMaterialParameterInfo(ColorName), Actual));
	TestTrue(FString::Printf(TEXT("'%s' draws the prefab's R, its own G and the prefab's B: expected %s, got %s"), *Where, *Expected.ToString(), *Actual.ToString()), Actual.Equals(Expected, KINDA_SMALL_NUMBER));

	return true;
}

/**
 * A color parameter set whole on one level of a prefab chain and member by member on the other draws, from metadata, what the
 * runtime pushes to the slot's MID: the record keeps both as Verse colors and converts them only when the MID is built.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataColorWholeAndMemberTest, UE_ENTITY_METADATA_MANUAL_TESTS ".ColorWholeAndMemberOverrides", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataColorWholeAndMemberTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	// The truck map keeps its entities in its own package, which is the package these tests save
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS_WITH(/*bOneFilePerEntity*/ false, /*bVerseMaterialsWithoutRendering*/ true);
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::MaterialOverrides;
	const bool bPrefabWhole = RunColorWholeAndMemberCase(*this, /*bPrefabWhole*/ true);
	const bool bInstanceWhole = RunColorWholeAndMemberCase(*this, /*bPrefabWhole*/ false);
	return bPrefabWhole && bInstanceWhole;
}

/**
 * A material wrapper with parameters and no material draws the same from metadata as live: the runtime leaves the wrapper's MID without a
 * parent and without parameters (verse::material::InitializeMID, which warns), so the default surface material is drawn and the slot is an
 * override; BuildMaterialInstances gives a MID without a parent and without parameters for a slot with parameters and no material, an
 * override too.
 *
 * Live side: a wrapper of verse::material itself, whose class names no material, given a MID by Verse.Material.AlwaysUseMIDs (a class with
 * parameters always has one; a class generated from a material asset always names its material, so no content has this case). Metadata
 * side: the values of such a slot (no material, one scalar parameter) built against a cube.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataVisualizationWrapperWithoutMaterialTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Visualization.WrapperWithoutMaterial", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataVisualizationWrapperWithoutMaterialTest::RunTest(const FString& Parameters)
{
	// Verse material wrappers only build their MID when something can render, unless these say otherwise
	const UE::EntityMetaData::Tests::Utils::FScopedBoolCVar InitMID(UE::EntityMetaData::Tests::Utils::SettingNames::InitMIDOnServer, true);
	const UE::EntityMetaData::Tests::Utils::FScopedBoolCVar SetParameters(UE::EntityMetaData::Tests::Utils::SettingNames::SetInternalMaterialParamsOnServer, true);
	const UMaterial* DefaultMaterial = UMaterial::GetDefaultMaterial(MD_Surface);

	// Live: the wrapper's own MID
	AddExpectedMessagePlain(TEXT("No ParentMaterial loaded for"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	verse::material* Wrapper = nullptr;
	{
		const UE::EntityMetaData::Tests::Utils::FScopedBoolCVar AlwaysUseMIDs(TEXT("Verse.Material.AlwaysUseMIDs"), true);
		Wrapper = NewObject<verse::material>(GetTransientPackage(), verse::material::StaticClass(), NAME_None, RF_Transient);
	}
	ON_SCOPE_EXIT
	{
		Wrapper->MarkAsGarbage();
	};
	UTEST_NULL("Live: the wrapper has no material", Wrapper->Get<UMaterialInterface>());
	const UMaterialInstanceDynamic* LiveMID = Cast<UMaterialInstanceDynamic>(Wrapper->GetMaterialInterface());
	UTEST_NOT_NULL("Live: the wrapper draws its MID", LiveMID);
	TestNull(TEXT("Live: the MID has no parent"), LiveMID->Parent.Get());
	TestTrue(TEXT("Live: the MID draws the default surface material"), LiveMID->GetMaterial() == DefaultMaterial);
	TestEqual(TEXT("Live: no scalar parameter is set on the MID"), LiveMID->ScalarParameterValues.Num(), 0);

	// Metadata: the slot's values, built against a cube
	const UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	UTEST_NOT_NULL("The cube", Cube);
	UTEST_TRUE("The cube has a material slot", Cube->GetStaticMaterials().Num() > 0);
	FEntityMetaDataMeshComponentMaterials Values;
	FEntityMetaDataMeshMaterialSlot& Slot = Values.Slots.AddDefaulted_GetRef();
	Slot.SlotName = Cube->GetStaticMaterials()[0].MaterialSlotName;
	Slot.ScalarParameters.Add(TEXT("MyScalarParam"), 2.0);
	TArray<TObjectPtr<UMaterialInterface>> Built;
	TestTrue(TEXT("Metadata: the slot is an override, as live"), UE::EntityMetaData::Read::BuildMaterialInstances(Values, *Cube, nullptr, Built));
	const UMaterialInstanceDynamic* MetaDataMID = Built.IsValidIndex(0) ? Cast<UMaterialInstanceDynamic>(Built[0].Get()) : nullptr;
	UTEST_NOT_NULL("Metadata: the slot draws a MID, as live", MetaDataMID);
	TestNull(TEXT("Metadata: the MID has no parent, as live"), MetaDataMID->Parent.Get());
	TestTrue(TEXT("Metadata: the MID draws the default surface material, as live"), MetaDataMID->GetMaterial() == DefaultMaterial);
	TestEqual(TEXT("Metadata: no scalar parameter is set on the MID, as live"), MetaDataMID->ScalarParameterValues.Num(), LiveMID->ScalarParameterValues.Num());
	return true;
}

/**
 * A material parameter stored behind accessors reaches the slot's MID as the runtime sets it: under the public var's name (the record key is
 * the storage property's name, "__verse_0x<crc>_<Name>__Internal"), and, for a color, with the material's alpha when the color's content
 * keeps it (uploaded at 44.00 or later, Verse.Material.PreserveColorAlpha).
 *
 * The wrapper class is the test material's (GetTestMaterial: a color MyColorParam whose own alpha is 0), generated with accessors: when the
 * session's class stores its parameters as plain vars, Verse is built again with Valkyrie.Materials.EnableGetterSetterPropertyReflection,
 * and built once more without it at the end. Live side: the MID a wrapper of that class builds at its construction, its color set first.
 * Metadata side: a truck mesh holding a wrapper with the same values in its Tan slot, captured as a level, read as a composed record
 * (BuildMeshComponentMaterials) and built into instances (BuildMaterialInstances). Compared: the parameter the MID sets (by name)
 * and its value, alpha included.
 *
 * Not covered: an interface parameter (stored under its qualified name, which the runtime decodes and unqualifies). The test content
 * generator makes materials without material interfaces.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataAccessorParametersTest, UE_ENTITY_METADATA_MANUAL_TESTS ".AccessorMaterialParameters", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataAccessorParametersTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	using namespace UE::EntityMetaData;
	// A level captured outside a save: the tests' simulated save says what is saved
	UE::EntityMetaData::Tests::Hooks::FSimulatedSave Save;
	// Verse material wrappers only build their MID when something can render, unless these say otherwise
	const UE::EntityMetaData::Tests::Utils::FScopedBoolCVar InitMID(UE::EntityMetaData::Tests::Utils::SettingNames::InitMIDOnServer, true);
	const UE::EntityMetaData::Tests::Utils::FScopedBoolCVar SetParameters(UE::EntityMetaData::Tests::Utils::SettingNames::SetInternalMaterialParamsOnServer, true);
	if (!UE::EntityMetaData::Tests::Content::HasTruckContentPlugins(*this))
	{
		return true;
	}
	UClass* MeshClass = UE::EntityMetaData::Tests::Content::FindTruckMeshClass(*this);
	const UE::EntityMetaData::Tests::Content::FTestMaterial TestMaterial = UE::EntityMetaData::Tests::Content::GetTestMaterial(*this);
	UTEST_NOT_NULL("The truck mesh class", MeshClass);
	UTEST_NOT_NULL("The test material", TestMaterial.Material);
	UTEST_NOT_NULL("The test material's wrapper class", TestMaterial.WrapperClass);

	// The wrapper class's color parameter stored behind accessors
	auto FindAccessorColor = [](const UClass& InClass) -> const FStructProperty*
	{
		for (TFieldIterator<FProperty> It(&InClass); It; ++It)
		{
			const FStructProperty* Struct = CastField<FStructProperty>(*It);
			if (Struct != nullptr && Struct->Struct != nullptr && Struct->Struct->GetFName() == StaticStruct<verse::color>()->GetFName() && !verse::MaterialReflection::GetAccessorStoragePublicName(Struct).IsNone())
			{
				return Struct;
			}
		}
		return nullptr;
	};
	const FString MaterialFile = FPaths::ConvertRelativePathToFull(FPackageName::LongPackageNameToFilename(TestMaterial.Material->GetPackage()->GetName(), FPackageName::GetAssetPackageExtension()));
	TOptional<UE::EntityMetaData::Tests::Utils::FScopedBoolCVar> Accessors;
	ON_SCOPE_EXIT
	{
		if (Accessors.IsSet())
		{
			// The session's classes as they were: built again without the accessors
			Accessors.Reset();
			UE::EntityMetaData::Tests::Utils::BuildVerseAsNewSession(*this, MaterialFile);
		}
	};
	UClass* WrapperClass = TestMaterial.WrapperClass;
	UTEST_NOT_NULL("The test material's wrapper class", WrapperClass);
	if (FindAccessorColor(*WrapperClass) == nullptr)
	{
		Accessors.Emplace(TEXT("Valkyrie.Materials.EnableGetterSetterPropertyReflection"), true);
		UTEST_TRUE("Valkyrie.Materials.EnableGetterSetterPropertyReflection is set", Accessors->bApplied);
		UTEST_TRUE("Verse built with material parameters behind accessors", UE::EntityMetaData::Tests::Utils::BuildVerseAsNewSession(*this, MaterialFile));
		WrapperClass = UE::VerseAssetsEditor::FindReflectedVerseAssetClass(verse::material::StaticClass(), FSoftObjectPath(TestMaterial.Material));
		UTEST_NOT_NULL("The test material's wrapper class after the build", WrapperClass);
		// The build made every Verse class again: the truck mesh class too
		MeshClass = UE::EntityMetaData::Tests::Content::FindTruckMeshClass(*this);
		UTEST_NOT_NULL("The truck mesh class after the build", MeshClass);
	}
	const FStructProperty* Color = FindAccessorColor(*WrapperClass);
	UTEST_NOT_NULL("The wrapper class stores its color parameter behind accessors", Color);
	const FName ParameterName = verse::MaterialReflection::GetAccessorStoragePublicName(Color);
	AddInfo(FString::Printf(TEXT("Color parameter '%s', stored as '%s'."), *ParameterName.ToString(), *Color->GetName()));
	UTEST_TRUE("The storage property's name is not the parameter's", Color->GetFName() != ParameterName);
	UTEST_TRUE("The color is declared by content that keeps the material's alpha (uploaded at 44.00 or later)", verse::MaterialReflection::ShouldPreserveColorAlpha(Color));
	FLinearColor MaterialColor;
	UTEST_TRUE("The material has the color parameter", TestMaterial.Material->GetVectorParameterValue(FHashedMaterialParameterInfo(ParameterName), MaterialColor));
	UTEST_FALSE("The material's own alpha of the color is not 1 (keeping it can be told apart from writing 1)", FMath::IsNearlyEqual(MaterialColor.A, 1.f));

	// The wrapper's values: the color set away from the material's
	verse::material* Source = NewObject<verse::material>(GetTransientPackage(), WrapperClass, NAME_None, RF_Transient);
	verse::color& SourceColor = *Color->ContainerPtrToValuePtr<verse::color>(Source);
	SourceColor.R = 0.3;
	SourceColor.G = 0.4;
	SourceColor.B = 0.5;

	// Live: a wrapper made from those values builds its MID at its construction
	verse::material* Live = NewObject<verse::material>(GetTransientPackage(), WrapperClass, NAME_None, RF_Transient, Source);
	verse::mesh_component* Mesh = NewObject<verse::mesh_component>(GetTransientPackage(), MeshClass, NAME_None, RF_Transient);
	ON_SCOPE_EXIT
	{
		Source->MarkAsGarbage();
		Live->MarkAsGarbage();
		Mesh->MarkAsGarbage();
	};
	const UMaterialInstanceDynamic* LiveMID = Cast<UMaterialInstanceDynamic>(Live->GetMaterialInterface());
	UTEST_NOT_NULL("Live: the wrapper draws its MID", LiveMID);
	auto FindSetColor = [](const UMaterialInstanceDynamic& InMID, FName InName) -> const FVectorParameterValue*
	{
		return InMID.VectorParameterValues.FindByPredicate([InName](const FVectorParameterValue& Value) { return Value.ParameterInfo.Name == InName; });
	};
	const FVectorParameterValue* LiveSet = FindSetColor(*LiveMID, ParameterName);
	UTEST_NOT_NULL("Live: the MID sets the color under the parameter's public name", LiveSet);

	// Metadata: the truck mesh with a wrapper of those values in its Tan slot, as a level, read as a composed record
	const FObjectProperty* TanSlot = CastField<FObjectProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(MeshClass, TEXT("Tan")));
	UTEST_NOT_NULL("The truck mesh has a Tan slot", TanSlot);
	verse::material* SlotWrapper = NewObject<verse::material>(Mesh, WrapperClass, NAME_None, RF_Transient, Source);
	TanSlot->SetObjectPropertyValue_InContainer(Mesh, SlotWrapper);
	Record::FComponentLevel Level;
	UTEST_TRUE("The mesh was captured", Write::CaptureComponentLevel(Save.GetContext(), *Mesh, Level));
	FEntityMetaDataComposedRecord Record;
	FEntityMetaDataComposedComponent& Component = Record.Components.Add(Mesh->GetFName());
	Component.Class = MeshClass;
	Component.ClassPath = FTopLevelAssetPath(MeshClass);
	Component.Header = Level.Header;
	Component.Payload = Level.Payload;
	FEntityMetaDataMeshComponentMaterials Materials;
	UTEST_TRUE("Metadata: the material values build", Read::BuildMeshComponentMaterials(Record, Materials));
	const FEntityMetaDataMeshMaterialSlot* Tan = Materials.Slots.FindByPredicate([](const FEntityMetaDataMeshMaterialSlot& Slot) { return Slot.SlotName == FName(TEXT("Tan")); });
	UTEST_NOT_NULL("Metadata: the Tan slot has values", Tan);
	TArray<FString> Recorded;
	for (const TPair<FName, FLinearColor>& Pair : Tan->ColorParameters)
	{
		Recorded.Add(Pair.Key.ToString());
	}
	TestTrue(FString::Printf(TEXT("Metadata: the color is recorded under the parameter's public name (recorded: %s)"), *FString::Join(Recorded, TEXT(", "))), Tan->ColorParameters.Contains(ParameterName));
	const UObject* MeshAsset = Read::GetMeshAssetPathFromRecord(Record).TryLoad();
	UTEST_NOT_NULL("Metadata: the mesh asset loads", MeshAsset);
	TArray<TObjectPtr<UMaterialInterface>> Built;
	UTEST_TRUE("Metadata: the slot is an override", Read::BuildMaterialInstances(Materials, *MeshAsset, nullptr, Built));
	const int32 TanIndex = UE::SceneGraph::MeshMaterialSlots::GetSlotIndex(*MeshAsset, TEXT("Tan"));
	const UMaterialInstanceDynamic* MetaDataMID = Built.IsValidIndex(TanIndex) ? Cast<UMaterialInstanceDynamic>(Built[TanIndex].Get()) : nullptr;
	UTEST_NOT_NULL("Metadata: the Tan slot draws a MID", MetaDataMID);
	const FVectorParameterValue* MetaDataSet = FindSetColor(*MetaDataMID, ParameterName);
	UTEST_NOT_NULL("Metadata: the MID sets the color under the parameter's public name, as live", MetaDataSet);
	AddInfo(FString::Printf(TEXT("Material %s, live %s, metadata %s."), *MaterialColor.ToString(), *LiveSet->ParameterValue.ToString(), *MetaDataSet->ParameterValue.ToString()));
	TestTrue(TEXT("Metadata: the color's value is the live one, alpha included"), MetaDataSet->ParameterValue.Equals(LiveSet->ParameterValue, KINDA_SMALL_NUMBER));
	TestTrue(TEXT("Metadata: the color keeps the material's alpha, as live"), FMath::IsNearlyEqual(MetaDataSet->ParameterValue.A, MaterialColor.A) && FMath::IsNearlyEqual(LiveSet->ParameterValue.A, MaterialColor.A));
	return true;
}

/**
 * A slot whose wrapper the runtime gives a material instance although no parameter of it is recorded draws the same from metadata as live:
 * a wrapper of verse::material itself, with no material, under Verse.Material.AlwaysUseMIDs. The runtime gives the wrapper a MID without a
 * parent (the default surface material), an override of the slot; the metadata, deciding by the runtime's rule, builds one too, where it
 * would otherwise give the slot no material (the mesh's own).
 *
 * Live side: the override materials of a truck mesh placed in a new map with that wrapper in its Tan slot (BuildLiveMeshOverrideMaterials,
 * the runtime's fragment). Metadata side: the slot's values (no material, no parameter, the wrapper's class) built against the mesh asset.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataVisualizationWrapperAlwaysMIDTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Visualization.WrapperWithoutParametersAlwaysMID", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataVisualizationWrapperAlwaysMIDTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	const UE::EntityMetaData::Tests::Utils::FScopedBoolCVar InitMID(UE::EntityMetaData::Tests::Utils::SettingNames::InitMIDOnServer, true);
	const UE::EntityMetaData::Tests::Utils::FScopedBoolCVar SetParameters(UE::EntityMetaData::Tests::Utils::SettingNames::SetInternalMaterialParamsOnServer, true);
	const UE::EntityMetaData::Tests::Utils::FScopedBoolCVar AlwaysUseMIDs(TEXT("Verse.Material.AlwaysUseMIDs"), true);
	UTEST_TRUE("Verse.Material.AlwaysUseMIDs is set", AlwaysUseMIDs.bApplied);
	if (!UE::EntityMetaData::Tests::Content::HasTruckContentPlugins(*this))
	{
		return true;
	}
	UClass* MeshClass = UE::EntityMetaData::Tests::Content::FindTruckMeshClass(*this);
	UTEST_NOT_NULL("The truck mesh class", MeshClass);
	const UMaterial* DefaultMaterial = UMaterial::GetDefaultMaterial(MD_Surface);
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};
	AddExpectedMessagePlain(TEXT("No ParentMaterial loaded for"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);

	// Live: the mesh gets its Tan wrapper before it is added, so that its material cache, taken when it is added, holds the wrapper
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_NOT_NULL("New blank map", World);
	verse::entity* Entity = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity(), verse::entity::StaticClass()).SetEntityName(TEXT("AlwaysMID_Entity")));
	UTEST_NOT_NULL("Entity placed", Entity);
	verse::mesh_component* Mesh = NewObject<verse::mesh_component>(Entity, MeshClass, NAME_None, RF_Transactional);
	const FObjectProperty* TanSlot = CastField<FObjectProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(MeshClass, TEXT("Tan")));
	UTEST_NOT_NULL("The truck mesh has a Tan slot", TanSlot);
	verse::material* Wrapper = NewObject<verse::material>(Mesh, verse::material::StaticClass(), NAME_None, RF_Transactional);
	UTEST_NULL("Live: the wrapper has no material", Wrapper->Get<UMaterialInterface>());
	TanSlot->SetObjectPropertyValue_InContainer(Mesh, Wrapper);
	UTEST_TRUE("Live: the mesh is added", UE::SceneGraphAPI::AddComponent(Entity, Mesh));
	TArray<TObjectPtr<UMaterialInterface>> LiveMaterials;
	const bool bLiveOverrides = UE::EntityMetaData::Read::BuildLiveMeshOverrideMaterials(Mesh, LiveMaterials);

	// Metadata: the slot's values against the mesh asset
	const UObject* MeshAsset = Mesh->GetUEAsset();
	UTEST_NOT_NULL("The mesh asset", MeshAsset);
	const int32 TanIndex = UE::SceneGraph::MeshMaterialSlots::GetSlotIndex(*MeshAsset, TEXT("Tan"));
	UTEST_TRUE("The mesh asset has the Tan slot", TanIndex != INDEX_NONE);
	FEntityMetaDataMeshComponentMaterials Values;
	FEntityMetaDataMeshMaterialSlot& Slot = Values.Slots.AddDefaulted_GetRef();
	Slot.SlotName = TEXT("Tan");
	Slot.MaterialClass = FSoftClassPath(verse::material::StaticClass());
	TArray<TObjectPtr<UMaterialInterface>> Built;
	const bool bMetaDataOverrides = UE::EntityMetaData::Read::BuildMaterialInstances(Values, *MeshAsset, nullptr, Built);

	const UMaterialInstanceDynamic* LiveMID = LiveMaterials.IsValidIndex(TanIndex) ? Cast<UMaterialInstanceDynamic>(LiveMaterials[TanIndex].Get()) : nullptr;
	const UMaterialInstanceDynamic* MetaDataMID = Built.IsValidIndex(TanIndex) ? Cast<UMaterialInstanceDynamic>(Built[TanIndex].Get()) : nullptr;
	UTEST_NOT_NULL("Live: the Tan slot draws the wrapper's MID", LiveMID);
	TestTrue(TEXT("Live: the MID has no parent and draws the default surface material"), LiveMID->Parent.Get() == nullptr && LiveMID->GetMaterial() == DefaultMaterial);
	TestEqual(TEXT("Metadata: the slots are overridden exactly when live"), bMetaDataOverrides, bLiveOverrides);
	UTEST_NOT_NULL("Metadata: the Tan slot draws a MID, as live", MetaDataMID);
	TestTrue(TEXT("Metadata: the MID has no parent and draws the default surface material, as live"), MetaDataMID->Parent.Get() == nullptr && MetaDataMID->GetMaterial() == DefaultMaterial);
	return true;
}

/**
 * A material wrapper class with a field holding a Verse property bundle (KEB_MaterialBundleMembersNotRecorded): the runtime sets the bundle's
 * members on the wrapper's MID (with Valkyrie.Materials.EnablePropertyBundles), which a record does not hold. The record validation of the
 * mesh component reports the class, and the mesh materials reader returns Unavailable with UnrecordedValueSet, the slot's bundle field among
 * the fields it cannot read, never the slot's values without the bundle's parameters.
 *
 * The classes are written by the test into a Verse file of the VerseContent plugin and built (BuildVerseAsNewSession), then deleted and built
 * again at the end: a bundle class in memory fails SceneGraph.EditorWorkflows.EntityMetaData.RecordValidations, which runs every record
 * validation over every material class:
 * - entity_metadata_bundle, a replicated_property_bundle with a color Tint;
 * - entity_metadata_bundle_material, a material whose field Bundle holds an entity_metadata_bundle.
 * Metadata side: the truck mesh with a wrapper of entity_metadata_bundle_material in its Tan slot, captured as a level, read as a composed
 * record.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataMaterialBundleUnavailableTest, UE_ENTITY_METADATA_MANUAL_TESTS ".MaterialBundleUnavailable", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataMaterialBundleUnavailableTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	using namespace UE::EntityMetaData;
	if (!UE::EntityMetaData::Tests::Content::HasTruckContentPlugins(*this))
	{
		return true;
	}
	// A level captured outside a save: the tests' simulated save says what is saved
	UE::EntityMetaData::Tests::Hooks::FSimulatedSave Save;
	const UE::EntityMetaData::Tests::Utils::FScopedBoolCVar PropertyBundles(TEXT("Valkyrie.Materials.EnablePropertyBundles"), true);
	UTEST_TRUE("Valkyrie.Materials.EnablePropertyBundles is set", PropertyBundles.bApplied);

	const FString VerseFile = FPaths::Combine(FPaths::ProjectPluginsDir(), TEXT("VerseContent/Content/EntityMetaDataMaterialBundle"), TEXT("entity_metadata_bundle_types.verse"));
	const FString VerseSource = TEXT("using { /Verse.org/Assets }\nusing { /Verse.org/Colors }\nusing { /Verse.org/Simulation }\n\n# Test classes of ManualOnly.EntityMetaData.MaterialBundleUnavailable (written and deleted by the test)\nentity_metadata_bundle<public> := class(replicated_property_bundle):\n    @editable\n    var Tint<public> : color = color{}\n\nentity_metadata_bundle_material<public> := class(material):\n    @editable\n    var Bundle<public> : entity_metadata_bundle = entity_metadata_bundle{}\n");
	ON_SCOPE_EXIT
	{
		// The Verse file is not kept, whatever the test found: deleted, and its classes dropped by a Verse build
		if (IFileManager::Get().FileExists(*VerseFile))
		{
			IFileManager::Get().DeleteDirectory(*FPaths::GetPath(VerseFile), /*RequireExists*/ false, /*Tree*/ true);
			UE::EntityMetaData::Tests::Utils::BuildVerseAsNewSession(*this, VerseFile);
		}
	};
	// A file an earlier run left (an editor that crashed or was ended) is deleted before the write
	IFileManager::Get().DeleteDirectory(*FPaths::GetPath(VerseFile), /*RequireExists*/ false, /*Tree*/ true);
	UTEST_TRUE("The bundle classes' Verse file is written", FFileHelper::SaveStringToFile(VerseSource, *VerseFile));
	UTEST_TRUE("Verse built with the bundle classes", UE::EntityMetaData::Tests::Utils::BuildVerseAsNewSession(*this, VerseFile));
	auto FindLiveClass = [](const TCHAR* InName) -> UClass*
	{
		for (TObjectIterator<UClass> It; It; ++It)
		{
			if (It->GetName().EndsWith(FString(TEXT("-")) + InName) && !It->HasAnyClassFlags(CLASS_NewerVersionExists))
			{
				return *It;
			}
		}
		return nullptr;
	};
	UClass* WrapperClass = FindLiveClass(TEXT("entity_metadata_bundle_material"));
	UClass* MeshClass = UE::EntityMetaData::Tests::Content::FindTruckMeshClass(*this);
	UTEST_NOT_NULL("The bundle material class", WrapperClass);
	UTEST_NOT_NULL("The truck mesh class", MeshClass);
	TArray<FName> BundleFields;
	MaterialReflectionMirror::GetPropertyBundleFields(*WrapperClass, BundleFields);
	// The scenario: the wrapper class has a field holding a property bundle
	UTEST_EQUAL("Scenario: the bundle material class has one field holding a property bundle", BundleFields.Num(), 1);

	// The record validation reports the class
	TMap<FName, TArray<FString>> ValidationErrors;
	Rules::RunRecordValidations(ValidationErrors);
	bool bReported = false;
	for (const TPair<FName, TArray<FString>>& Pair : ValidationErrors)
	{
		bReported |= Pair.Value.ContainsByPredicate([WrapperClass](const FString& Error) { return Error.Contains(WrapperClass->GetName()) && Error.Contains(TEXT("property bundle")); });
	}
	TestTrue(TEXT("The record validation reports the material class holding a property bundle"), bReported);

	// The reader: the truck mesh with a wrapper of that class in its Tan slot, as a level, read as a composed record
	verse::mesh_component* Mesh = NewObject<verse::mesh_component>(GetTransientPackage(), MeshClass, NAME_None, RF_Transient);
	ON_SCOPE_EXIT
	{
		Mesh->MarkAsGarbage();
	};
	const FObjectProperty* TanSlot = CastField<FObjectProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(MeshClass, TEXT("Tan")));
	UTEST_NOT_NULL("The truck mesh has a Tan slot", TanSlot);
	verse::material* SlotWrapper = NewObject<verse::material>(Mesh, WrapperClass, NAME_None, RF_Transient);
	TanSlot->SetObjectPropertyValue_InContainer(Mesh, SlotWrapper);
	Record::FComponentLevel Level;
	UTEST_TRUE("The mesh was captured", Write::CaptureComponentLevel(Save.GetContext(), *Mesh, Level));
	FEntityMetaDataComposedRecord Record;
	FEntityMetaDataComposedComponent& Component = Record.Components.Add(Mesh->GetFName());
	Component.Class = MeshClass;
	Component.ClassPath = FTopLevelAssetPath(MeshClass);
	Component.Header = Level.Header;
	Component.Payload = Level.Payload;
	FEntityMetaDataMeshComponentMaterials Materials;
	const Read::FReadResult MaterialsRead = Read::Private::ReadComponentValues(Record, EIssue::None, Materials);
	const FEntityMetaDataRecordPath Expected = FEntityMetaDataRecordPath(TanSlot->GetFName()).Join(BundleFields[0]);
	TArray<FString> Unavailable;
	for (const FEntityMetaDataRecordPath& Field : MaterialsRead.UnavailableFields)
	{
		Unavailable.Add(Field.ToString());
	}
	AddInfo(FString::Printf(TEXT("Materials read %s, issues %s, unavailable fields: %s."), Read::LexToString(MaterialsRead.Status), *LexToString(MaterialsRead.Issues), *FString::Join(Unavailable, TEXT(", "))));
	TestTrue(TEXT("The mesh materials read Unavailable with UnrecordedValueSet"), MaterialsRead.Status == Read::EReadStatus::Unavailable && EnumHasAnyFlags(MaterialsRead.Issues, EIssue::UnrecordedValueSet));
	TestTrue(*FString::Printf(TEXT("The slot's bundle field (%s) is among the fields the reader cannot read"), *Expected.ToString()), MaterialsRead.UnavailableFields.Contains(Expected));
	return true;
}

namespace UE::EntityMetaData::Tests::Visualization
{

using namespace UE::EntityMetaData::Tests::Utils;

/** The material a slot draws: the override when there is one, else the mesh asset's own. */
static UMaterialInterface* GetDrawnMaterial(const UStaticMesh& InMesh, const TArray<TObjectPtr<UMaterialInterface>>& InOverrides, int32 InSlotIndex)
{
	UMaterialInterface* Override = InOverrides.IsValidIndex(InSlotIndex) ? InOverrides[InSlotIndex].Get() : nullptr;
	return Override != nullptr ? Override : InMesh.GetMaterial(InSlotIndex);
}

/** A MID's parent, or the material itself: what the slot draws before parameter values are applied. */
static const UMaterialInterface* GetBaseMaterial(const UMaterialInterface* InMaterial)
{
	const UMaterialInstanceDynamic* MID = Cast<UMaterialInstanceDynamic>(InMaterial);
	return MID != nullptr ? MID->Parent.Get() : InMaterial;
}

/**
 * Compares what two materials draw with: the base material, every scalar parameter value, every vector parameter's
 * color, alpha included (the runtime pushes Verse colors with alpha 1 and the metadata converts them the same way:
 * KEB_VerseColorReachesMIDOpaque in EntityMetaDataKnownEngineBehaviors.h), and every texture parameter's texture. Returns false on the
 * first difference, described in OutDifference.
 */
static bool DrawSame(const UMaterialInterface& InLive, const UMaterialInterface& InMetaData, FString& OutDifference)
{
	if (GetBaseMaterial(&InLive) != GetBaseMaterial(&InMetaData))
	{
		OutDifference = FString::Printf(TEXT("base material '%s' vs '%s'"), *GetPathNameSafe(GetBaseMaterial(&InLive)), *GetPathNameSafe(GetBaseMaterial(&InMetaData)));
		return false;
	}

	TArray<FMaterialParameterInfo> Infos;
	TArray<FGuid> Ids;
	InLive.GetAllScalarParameterInfo(Infos, Ids);
	for (const FMaterialParameterInfo& Info : Infos)
	{
		float LiveValue = 0.f;
		float MetaDataValue = 0.f;
		if (InLive.GetScalarParameterValue(Info, LiveValue) && InMetaData.GetScalarParameterValue(Info, MetaDataValue) && !FMath::IsNearlyEqual(LiveValue, MetaDataValue, KINDA_SMALL_NUMBER))
		{
			OutDifference = FString::Printf(TEXT("scalar '%s' %f vs %f"), *Info.Name.ToString(), LiveValue, MetaDataValue);
			return false;
		}
	}

	Infos.Reset();
	Ids.Reset();
	InLive.GetAllVectorParameterInfo(Infos, Ids);
	for (const FMaterialParameterInfo& Info : Infos)
	{
		FLinearColor LiveValue;
		FLinearColor MetaDataValue;
		if (!InLive.GetVectorParameterValue(Info, LiveValue) || !InMetaData.GetVectorParameterValue(Info, MetaDataValue))
		{
			continue;
		}
		if (!FMath::IsNearlyEqual(LiveValue.R, MetaDataValue.R, KINDA_SMALL_NUMBER) || !FMath::IsNearlyEqual(LiveValue.G, MetaDataValue.G, KINDA_SMALL_NUMBER) || !FMath::IsNearlyEqual(LiveValue.B, MetaDataValue.B, KINDA_SMALL_NUMBER) || !FMath::IsNearlyEqual(LiveValue.A, MetaDataValue.A, KINDA_SMALL_NUMBER))
		{
			OutDifference = FString::Printf(TEXT("vector '%s' %s vs %s"), *Info.Name.ToString(), *LiveValue.ToString(), *MetaDataValue.ToString());
			return false;
		}
	}

	Infos.Reset();
	Ids.Reset();
	InLive.GetAllTextureParameterInfo(Infos, Ids);
	for (const FMaterialParameterInfo& Info : Infos)
	{
		UTexture* LiveValue = nullptr;
		UTexture* MetaDataValue = nullptr;
		if (InLive.GetTextureParameterValue(Info, LiveValue) && InMetaData.GetTextureParameterValue(Info, MetaDataValue) && LiveValue != MetaDataValue)
		{
			OutDifference = FString::Printf(TEXT("texture '%s' '%s' vs '%s'"), *Info.Name.ToString(), *GetPathNameSafe(LiveValue), *GetPathNameSafe(MetaDataValue));
			return false;
		}
	}
	return true;
}

/**
 * Adds to OutOverridden the fields of FEntityMetaDataMeshComponentValues (a struct field's own fields as "<Field>.<Inner>") where InLive differs
 * from InSeed: the fields whose live-vs-metadata comparison is not met by the seed alone.
 */
static void AddOverriddenVisualizationFields(const FEntityMetaDataMeshComponentValues& InLive, const FEntityMetaDataMeshComponentValues& InSeed, TSet<FString>& OutOverridden)
{
	for (TFieldIterator<FProperty> It(FEntityMetaDataMeshComponentValues::StaticStruct()); It; ++It)
	{
		const void* LiveValue = It->ContainerPtrToValuePtr<void>(&InLive);
		const void* SeedValue = It->ContainerPtrToValuePtr<void>(&InSeed);
		if (const FStructProperty* StructProperty = CastField<FStructProperty>(*It))
		{
			for (TFieldIterator<FProperty> Inner(StructProperty->Struct); Inner; ++Inner)
			{
				if (!Inner->Identical_InContainer(LiveValue, SeedValue))
				{
					OutOverridden.Add(It->GetName() + TEXT(".") + Inner->GetName());
				}
			}
			continue;
		}
		if (!It->Identical(LiveValue, SeedValue))
		{
			OutOverridden.Add(It->GetName());
		}
	}
}

/**
 * Every field AddOverriddenVisualizationFields can name, in declaration order, but those the visualization mapping excludes (MeshAsset: not
 * a mesh_component property, a live component's values have none).
 */
static TArray<FString> GetVisualizationFields()
{
	const UE::EntityMetaData::Rules::FPayloadMapping* Mapping = UE::EntityMetaData::Rules::FindPayloadMapping(UE::EntityMetaData::Rules::GetMeshVisualizationMappingName());
	TArray<FString> Fields;
	for (TFieldIterator<FProperty> It(FEntityMetaDataMeshComponentValues::StaticStruct()); It; ++It)
	{
		if (Mapping != nullptr && Mapping->ExcludedFields.Contains(It->GetFName()))
		{
			continue;
		}
		if (const FStructProperty* StructProperty = CastField<FStructProperty>(*It))
		{
			for (TFieldIterator<FProperty> Inner(StructProperty->Struct); Inner; ++Inner)
			{
				Fields.Add(It->GetName() + TEXT(".") + Inner->GetName());
			}
			continue;
		}
		Fields.Add(It->GetName());
	}
	return Fields;
}

/**
 * A map of the test's own, so that every field of the mesh values is compared whatever the gym and the truck map set: one mesh with every
 * source of the visualization mapping set away from its class default as the details panel sets it (a bool flipped, an integer moved by 3,
 * a float moved by 1000, an enum set to another of its values),
 * next to a mesh left at its defaults. Saved under InFolder; returns the map's package name, empty when the map could not be made.
 */
static FString MakeVisualizationSourcesMap(FAutomationTestBase& InTest, const FString& InFolder)
{
	using namespace UE::EntityMetaData::Tests::CombinationMatrix;
	const FString MapPath = InFolder / FString::Printf(TEXT("VisualizationSources_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Short).Left(8));
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	if (!InTest.TestTrue(TEXT("The visualization sources map is saved empty"), UEditorLoadingAndSavingUtils::SaveMap(World, MapPath)))
	{
		return FString();
	}
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	const UE::EntityMetaData::Rules::FPayloadMapping* Mapping = UE::EntityMetaData::Rules::FindPayloadMapping(UE::EntityMetaData::Rules::GetMeshVisualizationMappingName());
	if (!InTest.TestNotNull(TEXT("The visualization mapping is registered"), Mapping))
	{
		return FString();
	}
	TArray<FName> Sources;
	Mapping->GetSourceProperties(Sources);
	for (int32 Index = 0; Index < 2; ++Index)
	{
		verse::entity* Entity = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, verse::entity::StaticClass()).SetEntityName(Index == 0 ? TEXT("VisualizationSources_Set") : TEXT("VisualizationSources_Defaults")));
		verse::mesh_component* Mesh = Entity != nullptr ? Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(Entity, verse::mesh_component::StaticClass())) : nullptr;
		if (!InTest.TestNotNull(TEXT("A mesh is placed in the visualization sources map"), Mesh) || Index == 1)
		{
			continue;
		}
		for (const FName Source : Sources)
		{
			const FProperty* Property = FindByVerseName(Mesh->GetClass(), Source);
			if (const FBoolProperty* Bool = CastField<FBoolProperty>(Property))
			{
				const bool bValue = !Bool->GetPropertyValue_InContainer(Mesh);
				EditLikeDetailsPanel({ Bool }, [&]() { Bool->SetPropertyValue_InContainer(Mesh, bValue); }, *Mesh);
			}
			else if (const FNumericProperty* Number = CastField<FNumericProperty>(Property); Number != nullptr && Number->IsInteger() && !Number->IsEnum())
			{
				void* Value = Number->ContainerPtrToValuePtr<void>(Mesh);
				const int64 NewValue = Number->GetSignedIntPropertyValue(Value) + 3;
				EditLikeDetailsPanel({ Number }, [&]() { Number->SetIntPropertyValue(Value, NewValue); }, *Mesh);
			}
			else if (const FNumericProperty* FloatingPoint = CastField<FNumericProperty>(Property); FloatingPoint != nullptr && FloatingPoint->IsFloatingPoint())
			{
				// A positive move that a float holds exactly: the reader maps negative values to 0, the class default
				void* Value = FloatingPoint->ContainerPtrToValuePtr<void>(Mesh);
				const double NewValue = FloatingPoint->GetFloatingPointPropertyValue(Value) + 1000.0;
				EditLikeDetailsPanel({ FloatingPoint }, [FloatingPoint, Value, NewValue]() { FloatingPoint->SetFloatingPointPropertyValue(Value, NewValue); }, *Mesh);
			}
			else if (const FEnumProperty* Enum = CastField<FEnumProperty>(Property); Enum != nullptr && Enum->GetEnum() != nullptr)
			{
				// Another value of the enum: the last one, or the first when the default is the last (DetailMode: Low by default, Epic set)
				void* Value = Enum->ContainerPtrToValuePtr<void>(Mesh);
				const UEnum* Values = Enum->GetEnum();
				const int64 Current = Enum->GetUnderlyingProperty()->GetSignedIntPropertyValue(Value);
				int64 NewValue = Values->GetValueByIndex(Values->NumEnums() - (Values->ContainsExistingMax() ? 2 : 1));
				NewValue = NewValue != Current ? NewValue : Values->GetValueByIndex(0);
				EditLikeDetailsPanel({ Enum }, [&]() { Enum->GetUnderlyingProperty()->SetIntPropertyValue(Value, NewValue); }, *Mesh);
			}
			else
			{
				InTest.AddError(FString::Printf(TEXT("Visualization source '%s' is not a bool, an integer, a float or an enum on %s: the test does not know how to set it."), *Source.ToString(), *Mesh->GetClass()->GetName()));
			}
		}
	}
	if (!InTest.TestTrue(TEXT("The visualization sources map is saved"), UEditorLoadingAndSavingUtils::SaveMap(World, MapPath)))
	{
		return FString();
	}
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	return MapPath;
}

/**
 * Compares the material values of one mesh from metadata with the live component's, slot by slot by name: the material, its wrapper class,
 * and every parameter, present on both sides at the same value.
 */
static void CompareMaterialValues(FAutomationTestBase& InTest, const FString& InWhere, const FEntityMetaDataMeshComponentMaterials& InMetaData, const FEntityMetaDataMeshComponentMaterials& InLive)
{
	InTest.TestEqual(FString::Printf(TEXT("'%s' has as many material slots with a wrapper from metadata as live"), *InWhere), InMetaData.Slots.Num(), InLive.Slots.Num());
	for (const FEntityMetaDataMeshMaterialSlot& LiveSlot : InLive.Slots)
	{
		const FEntityMetaDataMeshMaterialSlot* Slot = InMetaData.Slots.FindByPredicate([&LiveSlot](const FEntityMetaDataMeshMaterialSlot& Candidate) { return Candidate.SlotName == LiveSlot.SlotName; });
		if (!InTest.TestNotNull(*FString::Printf(TEXT("'%s' slot '%s' has values from metadata"), *InWhere, *LiveSlot.SlotName.ToString()), Slot))
		{
			continue;
		}
		const FString SlotWhere = FString::Printf(TEXT("'%s' slot '%s'"), *InWhere, *LiveSlot.SlotName.ToString());
		InTest.TestEqual(FString::Printf(TEXT("%s material"), *SlotWhere), Slot->Material.ToString(), LiveSlot.Material.ToString());
		InTest.TestEqual(FString::Printf(TEXT("%s wrapper class"), *SlotWhere), Slot->MaterialClass.ToString(), LiveSlot.MaterialClass.ToString());
		InTest.TestEqual(FString::Printf(TEXT("%s scalar parameter count"), *SlotWhere), Slot->ScalarParameters.Num(), LiveSlot.ScalarParameters.Num());
		for (const TPair<FName, double>& Parameter : LiveSlot.ScalarParameters)
		{
			const double* Value = Slot->ScalarParameters.Find(Parameter.Key);
			InTest.TestTrue(FString::Printf(TEXT("%s scalar '%s' is %f from metadata as live"), *SlotWhere, *Parameter.Key.ToString(), Parameter.Value), Value != nullptr && FMath::IsNearlyEqual(*Value, Parameter.Value));
		}
		InTest.TestEqual(FString::Printf(TEXT("%s color parameter count"), *SlotWhere), Slot->ColorParameters.Num(), LiveSlot.ColorParameters.Num());
		for (const TPair<FName, FLinearColor>& Parameter : LiveSlot.ColorParameters)
		{
			const FLinearColor* Value = Slot->ColorParameters.Find(Parameter.Key);
			InTest.TestTrue(FString::Printf(TEXT("%s color '%s' is %s from metadata as live"), *SlotWhere, *Parameter.Key.ToString(), *Parameter.Value.ToString()), Value != nullptr && Value->Equals(Parameter.Value));
		}
		InTest.TestEqual(FString::Printf(TEXT("%s texture parameter count"), *SlotWhere), Slot->TextureParameters.Num(), LiveSlot.TextureParameters.Num());
		for (const TPair<FName, FSoftObjectPath>& Parameter : LiveSlot.TextureParameters)
		{
			const FSoftObjectPath* Value = Slot->TextureParameters.Find(Parameter.Key);
			InTest.TestTrue(FString::Printf(TEXT("%s texture '%s' is '%s' from metadata as live"), *SlotWhere, *Parameter.Key.ToString(), *Parameter.Value.ToString()), Value != nullptr && *Value == Parameter.Value);
		}
	}
}

/** The world transform the live entity renders at: its nearest transform component's, or identity when it has none. */
static FTransform GetLiveWorldTransform(verse::entity& InEntity)
{
	verse::entity* Current = &InEntity;
	while (Current != nullptr)
	{
		if (const verse::transform_component* Transform = Current->GetComponentByType<verse::transform_component>())
		{
			return Transform->GetGlobalFTransform();
		}
		const TOptional<TNonNullPtr<verse::entity>> Parent = Current->GetParent();
		Current = Parent.IsSet() ? static_cast<verse::entity*>(Parent.GetValue()) : nullptr;
	}
	return FTransform::Identity;
}

} // namespace UE::EntityMetaData::Tests::Visualization

/**
 * The inputs a mesh visualization is built from, taken from metadata alone, match the live component's, for every mesh of the test maps:
 * the mesh values and visibility, the mesh asset, the material values, the override materials and the world transform.
 *
 * Metadata side: the entity's composed record only (for a template-only entity, such as the gym's Case43 child that no package of the map
 * saves, the composed record of its class chain: GetTemplateOnlyEntities) -- BuildMeshComponentValues (the component class comes from the record),
 * GetMeshAssetPathFromRecord (loaded from that path), BuildMeshComponentMaterials and BuildMaterialInstances against that mesh,
 * and BuildWorldTransform. Live side: the component's values (ReadLiveMeshComponentValues), its wrappers' values
 * (BuildLiveMeshComponentMaterials), FMeshEntityComponentImpl_Mass::BuildOverrideMaterialsFragment (BuildLiveMeshOverrideMaterials), its
 * mesh asset, and its transform component's global transform. Materials are compared by what each slot draws (the override, else the
 * mesh's own): base material and parameter values.
 *
 * The maps are the gym and the truck map generated in the test's own folder (PrepareGym, PrepareTruckMap), whichever this project has the
 * plugins of.
 *
 * The comparison of the visualization covers each field only where the content sets it away from the seed (the mesh class's defaults):
 * a map of the test's own sets every source of the visualization mapping on one mesh (MakeVisualizationSourcesMap), checked the same way,
 * and every field of FEntityMetaDataMeshComponentValues must be set away from its seed by some mesh of the maps checked; each map says how
 * many fields its own meshes set.
 */
bool FEntityMetaDataGymReadersTestBase::CheckVisualizationMatchesLoading(const FGym& Gym)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::Visualization;

	// Verse material wrappers only build their MID when something can render, unless these say otherwise; under -nullrhi
	// the live slots would otherwise draw an uninitialized MID.
	const FScopedBoolCVar InitMID(UE::EntityMetaData::Tests::Utils::SettingNames::InitMIDOnServer, true);
	const FScopedBoolCVar SetParameters(UE::EntityMetaData::Tests::Utils::SettingNames::SetInternalMaterialParamsOnServer, true);
	UTEST_TRUE("The Verse material cvars exist", InitMID.Variable != nullptr && SetParameters.Variable != nullptr);

	// The maps of the gym and the truck map, whichever this project has the plugins of
	TArray<FString> MapPackages;
	MapPackages.Add(UE::EntityMetaData::Tests::Content::GymPackage(Gym.GymFolder, UE::EntityMetaData::Tests::Content::GymMapName));
	if (!Gym.TruckMapPackage.IsEmpty())
	{
		MapPackages.Add(Gym.TruckMapPackage);
	}
	const FString SourcesMap = MakeVisualizationSourcesMap(*this, Gym.Root);
	UTEST_FALSE("The visualization sources map is made", SourcesMap.IsEmpty());
	MapPackages.Add(SourcesMap);
	TSet<FString> OverriddenFieldsInAnyMap;

	int32 NumMaps = 0;
	for (const FString& MapPackageName : MapPackages)
	{
		const TCHAR* MapPackage = *MapPackageName;
		FString MapFilename;
		if (!TestTrue(FString::Printf(TEXT("'%s' is on disk"), MapPackage), FPackageName::DoesPackageExist(MapPackage, &MapFilename)))
		{
			continue;
		}
		++NumMaps;

		// The editor always has a world: a failed load would compare the previous map again under this map's name
		UTEST_TRUE(FString::Printf(TEXT("'%s' loaded"), MapPackage), FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false));
		UWorld* World = GEditor->GetEditorWorldContext().World();
		UTEST_NOT_NULL(FString::Printf(TEXT("'%s' has an editor world"), MapPackage), World);

		UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
		UTEST_NOT_NULL("The world has entity metadata", WorldMetaData);
		WorldMetaData->Refresh();
		UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
		const FEntityMetaDataStore& Store = WorldMetaData->GetStore();

		int32 NumChecked = 0;
		int32 NumSlots = 0;
		int32 NumSlotValues = 0;
		int32 NumOverridden = 0;
		int32 NumTemplateOnly = 0;
		TSet<FString> OverriddenFields;
		Read::FResolvedEntityTree* Tree = GetFlushedWorldTree(World);
		UTEST_NOT_NULL("The world has a resolved entity tree", Tree);
		// The composed records read below, the template-only entities' included, are valid while the metadata is in use
		const UE::EntityMetaData::FMetaDataUseScope UseScope;
		const TMap<FSoftObjectPath, FTemplateOnlyEntity> TemplateOnlyEntities = GetTemplateOnlyEntities(Store, ClassMetaData);
		for (TObjectIterator<verse::entity> It; It; ++It)
		{
			// Entities of the map, in its package or in their own (one file per entity)
			if (It->GetTypedOuter<UWorld>() != World || It->IsTemplate())
			{
				continue;
			}
			const verse::mesh_component* Mesh = FindMeshComponent(**It);
			if (Mesh == nullptr)
			{
				continue;
			}

			const FString Where = It->GetPathName();
			// An entity without a record of its own is a template-only one (a child a prefab gained after the map was saved), which reads its
			// values from its class chain
			const UE::EntityMetaData::FEntityMetaDataId StoreEntityId = Store.FindEntity(FSoftObjectPath(*It));
			const FTemplateOnlyEntity* TemplateOnly = StoreEntityId.IsSet() ? nullptr : TemplateOnlyEntities.Find(FSoftObjectPath(*It));
			if (!TestTrue(FString::Printf(TEXT("'%s' has a metadata record, or is a template-only entity"), *Where), StoreEntityId.IsSet() || TemplateOnly != nullptr))
			{
				continue;
			}
			NumTemplateOnly += TemplateOnly != nullptr ? 1 : 0;
			const FEntityMetaDataComposedRecord* Record = TemplateOnly != nullptr ? TemplateOnly->Record : Read::FindComposedRecord(*Tree, Tree->FindByStoreEntity(StoreEntityId));
			if (!TestNotNull(FString::Printf(TEXT("'%s' resolves an override record"), *Where), Record))
			{
				continue;
			}
			++NumChecked;

			// Mesh values and visibility.
			const FEntityMetaDataMeshComponentValues LiveVisualization = ReadLiveMeshValues(*Mesh);
			FEntityMetaDataMeshComponentValues MetaDataVisualization;
			if (TestTrue(FString::Printf(TEXT("'%s' mesh values build from the record"), *Where), UE::EntityMetaData::Read::BuildMeshComponentValues(*Record, MetaDataVisualization)))
			{
				TestEqual(FString::Printf(TEXT("'%s' mesh values from the record match the live component"), *Where), MeshValuesText(MetaDataVisualization), MeshValuesText(LiveVisualization));
				const FEntityMetaDataMeshComponentValues Seed = ReadLiveMeshValues(*CastChecked<verse::mesh_component>(Mesh->GetClass()->GetDefaultObject()));
				AddOverriddenVisualizationFields(LiveVisualization, Seed, OverriddenFields);
				TestEqual(FString::Printf(TEXT("'%s' visibility from the record matches the live component"), *Where), MetaDataVisualization.IsVisible(), Mesh->IsVisible());
			}

			// Material values, slot by slot: the wrappers' fields read the same way on both sides.
			FEntityMetaDataMeshComponentMaterials LiveMaterialValues;
			UE::EntityMetaData::Read::BuildLiveMeshComponentMaterials(Mesh, LiveMaterialValues);
			FEntityMetaDataMeshComponentMaterials MetaDataMaterialValues;
			if (TestTrue(FString::Printf(TEXT("'%s' material values build from the record"), *Where), UE::EntityMetaData::Read::BuildMeshComponentMaterials(*Record, MetaDataMaterialValues)))
			{
				CompareMaterialValues(*this, Where, MetaDataMaterialValues, LiveMaterialValues);
				NumSlotValues += LiveMaterialValues.Slots.Num();
			}

			// Mesh asset.
			const FSoftObjectPath MetaDataMeshPath = UE::EntityMetaData::Read::GetMeshAssetPathFromRecord(*Record);
			TestEqual(FString::Printf(TEXT("'%s' mesh from the record matches the live component"), *Where), MetaDataMeshPath, FSoftObjectPath(Mesh->GetUEAsset()));

			// World transform.
			const FTransform LiveWorld = GetLiveWorldTransform(**It);
			FTransform MetaDataWorld = FTransform::Identity;
			// Unavailable leaves MetaDataWorld at identity, which would match any live entity at the origin; NotPresent (no transform of its
			// own) is identity
			Read::EReadStatus WorldStatus = Read::EReadStatus::Unavailable;
			if (TemplateOnly != nullptr)
			{
				MetaDataWorld = TemplateOnly->WorldTransform;
				WorldStatus = TemplateOnly->WorldTransformStatus;
			}
			else
			{
				WorldStatus = Read::BuildWorldTransform(*Tree, Tree->FindByStoreEntity(StoreEntityId), MetaDataWorld).Status;
			}
			TestTrue(FString::Printf(TEXT("'%s' world transform reads from metadata (%s)"), *Where, Read::LexToString(WorldStatus)), WorldStatus != Read::EReadStatus::Unavailable);
			TestTrue(FString::Printf(TEXT("'%s' world transform from metadata %s matches live %s"), *Where, *MetaDataWorld.ToString(), *LiveWorld.ToString()), MetaDataWorld.Equals(LiveWorld, KINDA_SMALL_NUMBER));

			// Override materials, slot by slot, against the mesh the metadata names.
			const UStaticMesh* StaticMesh = Cast<UStaticMesh>(MetaDataMeshPath.TryLoad());
			if (StaticMesh == nullptr)
			{
				continue;
			}
			TArray<TObjectPtr<UMaterialInterface>> LiveMaterials;
			const bool bLiveOverrides = UE::EntityMetaData::Read::BuildLiveMeshOverrideMaterials(Mesh, LiveMaterials);
			TArray<TObjectPtr<UMaterialInterface>> MetaDataMaterials;
			const bool bMetaDataOverrides = UE::EntityMetaData::Tests::Utils::BuildRecordMaterials(*Record, *StaticMesh, nullptr, MetaDataMaterials);
			TestEqual(FString::Printf(TEXT("'%s' has override materials from metadata exactly when the live Mass path adds them"), *Where), bMetaDataOverrides, bLiveOverrides);
			NumOverridden += bLiveOverrides ? 1 : 0;

			for (int32 SlotIndex = 0; SlotIndex < StaticMesh->GetStaticMaterials().Num(); ++SlotIndex)
			{
				const UMaterialInterface* LiveDrawn = GetDrawnMaterial(*StaticMesh, LiveMaterials, SlotIndex);
				const UMaterialInterface* MetaDataDrawn = GetDrawnMaterial(*StaticMesh, MetaDataMaterials, SlotIndex);
				if (LiveDrawn == nullptr || MetaDataDrawn == nullptr)
				{
					TestEqual(FString::Printf(TEXT("'%s' slot %d draws a material on both sides or on neither"), *Where, SlotIndex), MetaDataDrawn != nullptr, LiveDrawn != nullptr);
					continue;
				}
				FString Difference;
				if (!DrawSame(*LiveDrawn, *MetaDataDrawn, Difference))
				{
					AddError(FString::Printf(TEXT("'%s' slot %d does not draw the same from metadata as live: %s"), *Where, SlotIndex, *Difference));
				}
				++NumSlots;
			}
		}

		AddInfo(FString::Printf(TEXT("'%s': checked %d meshes (%d of them template-only), %d slots drawn and %d slot values; %d meshes have override materials."), MapPackage, NumChecked, NumTemplateOnly, NumSlots, NumSlotValues, NumOverridden));
		TestTrue(FString::Printf(TEXT("'%s' places at least one mesh"), MapPackage), NumChecked > 0);
		TArray<FString> NotOverridden;
		for (const FString& Field : GetVisualizationFields())
		{
			if (!OverriddenFields.Contains(Field))
			{
				NotOverridden.Add(Field);
			}
		}
		AddInfo(FString::Printf(TEXT("'%s': %d visualization fields set away from the seed by some mesh (not set: %s)."), MapPackage, OverriddenFields.Num(), NotOverridden.IsEmpty() ? TEXT("none") : *FString::Join(NotOverridden, TEXT(", "))));
		OverriddenFieldsInAnyMap.Append(OverriddenFields);
	}

	TArray<FString> NeverOverridden;
	for (const FString& Field : GetVisualizationFields())
	{
		if (!OverriddenFieldsInAnyMap.Contains(Field))
		{
			NeverOverridden.Add(Field);
		}
	}
	TestTrue(FString::Printf(TEXT("Every visualization field is set away from the seed by some mesh of the maps checked, so each one is compared (not set: %s)"), *FString::Join(NeverOverridden, TEXT(", "))), NeverOverridden.IsEmpty());
	if (NumMaps == 1)
	{
		AddInfo(TEXT("Neither the gym nor the truck map can be made in this project: only the visualization sources map was checked."));
	}
	return true;
}

/**
 * Whether a mesh is added to the world at all reads the same from metadata as loading decides it: the metadata's values through the rule the
 * live component applies (UE::SceneGraph::MeshVisualization::ShouldAddToWorld), against the loaded component's implementation being in the
 * world.
 *
 * A map of the test's own, loaded while r.DetailMode is 1 (Medium effects quality): Presence_Disabled, a mesh whose Enabled is unticked;
 * Presence_Epic, a mesh whose DetailMode is Epic (above the world's detail mode); Presence_Default, a mesh left at its defaults. Loading adds
 * only Presence_Default to the world; the metadata says the same, from the saved records.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataVisualizationWorldPresenceTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Visualization.WorldPresence", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataVisualizationWorldPresenceTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;
	using UE::EntityMetaData::Tests::Utils::FindByVerseName;
	using UE::EntityMetaData::Tests::Utils::EditLikeDetailsPanel;

	IConsoleVariable* DetailModeCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.DetailMode"));
	UTEST_NOT_NULL("r.DetailMode", DetailModeCVar);
	const int32 PreviousDetailMode = DetailModeCVar->GetInt();
	const EConsoleVariableFlags PreviousSetBy = (EConsoleVariableFlags)(DetailModeCVar->GetFlags() & ECVF_SetByMask);
	ON_SCOPE_EXIT
	{
		// Restored at the priority it had: a Set below code priority is refused (the console variable keeps the higher priority's value), so
		// the code priority value is removed instead, which gives the variable back its highest remaining value
		if (PreviousSetBy < ECVF_SetByCode)
		{
			DetailModeCVar->Unset(ECVF_SetByCode);
			// A variable without priority history ignores Unset: its value is put back at code priority instead
			if ((DetailModeCVar->GetFlags() & ECVF_SetByMask) == ECVF_SetByCode)
			{
				DetailModeCVar->Set(PreviousDetailMode, ECVF_SetByCode);
			}
		}
		else
		{
			DetailModeCVar->Set(PreviousDetailMode, PreviousSetBy);
		}
		TestEqual(TEXT("r.DetailMode is back to its value"), DetailModeCVar->GetInt(), PreviousDetailMode);
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};
	DetailModeCVar->Set(1, ECVF_SetByCode);
	UTEST_EQUAL("r.DetailMode is 1", DetailModeCVar->GetInt(), 1);

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("VisualizationWorldPresence"));
	const FString MapPath = TestContent.GetPackagePath() / FString::Printf(TEXT("WorldPresence_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Short).Left(8));
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	const TCHAR* const Names[] = { TEXT("Presence_Disabled"), TEXT("Presence_Epic"), TEXT("Presence_Default") };
	for (const TCHAR* Name : Names)
	{
		verse::entity* Entity = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, verse::entity::StaticClass()).SetEntityName(Name));
		verse::mesh_component* Mesh = Entity != nullptr ? Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(Entity, verse::mesh_component::StaticClass())) : nullptr;
		UTEST_NOT_NULL(*FString::Printf(TEXT("'%s' placed with a mesh"), Name), Mesh);
		if (FCString::Strcmp(Name, TEXT("Presence_Disabled")) == 0)
		{
			const FBoolProperty* Enabled = CastField<FBoolProperty>(FindByVerseName(Mesh->GetClass(), TEXT("Enabled")));
			UTEST_NOT_NULL("The mesh's Enabled", Enabled);
			EditLikeDetailsPanel({ Enabled }, [&]() { Enabled->SetPropertyValue_InContainer(Mesh, false); }, *Mesh);
		}
		else if (FCString::Strcmp(Name, TEXT("Presence_Epic")) == 0)
		{
			const FEnumProperty* DetailMode = CastField<FEnumProperty>(FindByVerseName(Mesh->GetClass(), TEXT("DetailMode")));
			UTEST_NOT_NULL("The mesh's DetailMode, an enum property", DetailMode);
			void* Value = DetailMode->ContainerPtrToValuePtr<void>(Mesh);
			EditLikeDetailsPanel({ DetailMode }, [&]() { DetailMode->GetUnderlyingProperty()->SetIntPropertyValue(Value, int64(3)); }, *Mesh);
		}
	}
	UTEST_TRUE("Map saved with its meshes", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));

	// Loaded again, at the world's detail mode 1
	FString MapFilename;
	UTEST_TRUE("The map is on disk", FPackageName::DoesPackageExist(MapPath, &MapFilename));
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	World = GEditor->GetEditorWorldContext().World();
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("World metadata", WorldMetaData);
	WorldMetaData->Refresh();
	const FEntityMetaDataStore& Store = WorldMetaData->GetStore();
	Read::FResolvedEntityTree* Tree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(World);
	UTEST_NOT_NULL("The world has a resolved entity tree", Tree);
	int32 NumChecked = 0;
	for (TObjectIterator<verse::mesh_component> It; It; ++It)
	{
		const verse::entity* Entity = It->GetEntity();
		if (Entity == nullptr || Entity->GetWorld() != World || It->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject))
		{
			continue;
		}
		const FString Name = UE::EntityMetaData::Tests::GymLookup::BaseNameOf(Entity->GetFName()).ToString();
		if (!Name.StartsWith(TEXT("Presence_")))
		{
			continue;
		}
		++NumChecked;
		const FMeshEntityComponentBaseImpl* Impl = It->GetImplementationAs<FMeshEntityComponentBaseImpl>();
		if (!TestNotNull(*FString::Printf(TEXT("'%s' loaded with an implementation"), *Name), Impl))
		{
			continue;
		}
		const bool bLoadedInWorld = Impl->IsAddedToWorld();
		TestEqual(*FString::Printf(TEXT("'%s' is added to the world by loading as expected"), *Name), bLoadedInWorld, Name == TEXT("Presence_Default"));
		FEntityMetaDataMeshComponentValues Values;
		const FEntityMetaDataId Id = Store.FindEntity(FSoftObjectPath(Entity));
		const Read::FReadResult Read = Id.IsSet() ? Read::ReadComponentValues(*Tree, Tree->FindByStoreEntity(Id), Values) : Read::FReadResult();
		if (!TestTrue(*FString::Printf(TEXT("'%s' has mesh values from metadata (%s)"), *Name, LexToString(Read.Status)), Read.HasOutput()))
		{
			continue;
		}
		AddInfo(FString::Printf(TEXT("'%s': Enabled %d, DetailMode %d from metadata; loaded in the world %d."), *Name, Values.Enabled ? 1 : 0, int32(Values.DetailMode), bLoadedInWorld ? 1 : 0));
		TestEqual(*FString::Printf(TEXT("'%s' is added to the world from metadata exactly when loading adds it"), *Name), UE::SceneGraph::MeshVisualization::ShouldAddToWorld(Values), bLoadedInWorld);
	}
	TestEqual(TEXT("The three meshes were checked"), NumChecked, 3);
	return true;
}

namespace UE::EntityMetaData::Tests::VisualizationRecord
{

using namespace UE::EntityMetaData::Tests::Utils;

/**
 * The fields of two mesh values that differ, as "Field (a vs b)", or an empty string when they match. MeshAsset is left out: a live
 * component's values have none (ReadLiveMeshComponentValues).
 */
static FString DescribeDifferences(const FEntityMetaDataMeshComponentValues& InA, const FEntityMetaDataMeshComponentValues& InB)
{
	FString Differences;
	for (TFieldIterator<FProperty> It(FEntityMetaDataMeshComponentValues::StaticStruct()); It; ++It)
	{
		if (It->GetFName() != GET_MEMBER_NAME_CHECKED(FEntityMetaDataMeshComponentValues, MeshAsset) && !It->Identical_InContainer(&InA, &InB))
		{
			FString TextA;
			FString TextB;
			It->ExportTextItem_InContainer(TextA, &InA, nullptr, nullptr, PPF_None);
			It->ExportTextItem_InContainer(TextB, &InB, nullptr, nullptr, PPF_None);
			Differences += FString::Printf(TEXT("%s%s (%s vs %s)"), Differences.IsEmpty() ? TEXT("") : TEXT(", "), *It->GetName(), *TextA, *TextB);
		}
	}
	return Differences;
}

} // namespace UE::EntityMetaData::Tests::VisualizationRecord

/**
 * The mesh values the metadata builds from the composed record match the live component's, for every mesh of the test maps, and so
 * does the visibility.
 *
 * The maps are the gym and the truck map generated in the test's own folder (PrepareGym, PrepareTruckMap), whichever this project
 * has the plugins of. Compares, per entity, ReadLiveMeshComponentValues on the live component against BuildMeshComponentValues on the
 * entity's composed record; for a template-only entity (the gym's Case43 child, which no package of the map saves), the composed record
 * of its class chain (GetTemplateOnlyEntities).
 */
bool FEntityMetaDataGymReadersTestBase::CheckVisualizationRecordMatchesLive(const FGym& Gym)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::VisualizationRecord;

	// The maps of the gym and the truck map, whichever this project has the plugins of
	TArray<FString> MapPackages;
	MapPackages.Add(UE::EntityMetaData::Tests::Content::GymPackage(Gym.GymFolder, UE::EntityMetaData::Tests::Content::GymMapName));
	if (!Gym.TruckMapPackage.IsEmpty())
	{
		MapPackages.Add(Gym.TruckMapPackage);
	}

	int32 NumMaps = 0;
	for (const FString& MapPackageName : MapPackages)
	{
		const TCHAR* MapPackage = *MapPackageName;
		FString MapFilename;
		if (!TestTrue(FString::Printf(TEXT("'%s' is on disk"), MapPackage), FPackageName::DoesPackageExist(MapPackage, &MapFilename)))
		{
			continue;
		}
		++NumMaps;

		// The editor always has a world: a failed load would compare the previous map again under this map's name
		UTEST_TRUE(FString::Printf(TEXT("'%s' loaded"), MapPackage), FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false));
		UWorld* World = GEditor->GetEditorWorldContext().World();
		UTEST_NOT_NULL(FString::Printf(TEXT("'%s' has an editor world"), MapPackage), World);

		UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
		UTEST_NOT_NULL("The world has entity metadata", WorldMetaData);
		WorldMetaData->Refresh();
		UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
		const FEntityMetaDataStore& Store = WorldMetaData->GetStore();

		int32 NumChecked = 0;
		int32 NumWithRecord = 0;
		int32 NumTemplateOnly = 0;
		// The meshes whose values do not build from the record: listed, and asserted once after the walk
		TArray<FString> NotBuilt;
		Read::FResolvedEntityTree* Tree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(World);
		UTEST_NOT_NULL("The world has a resolved entity tree", Tree);
		// The composed records read below, the template-only entities' included, are valid while the metadata is in use
		const UE::EntityMetaData::FMetaDataUseScope UseScope;
		const TMap<FSoftObjectPath, UE::EntityMetaData::Tests::Utils::FTemplateOnlyEntity> TemplateOnlyEntities = UE::EntityMetaData::Tests::Utils::GetTemplateOnlyEntities(Store, ClassMetaData);
		for (TObjectIterator<verse::entity> It; It; ++It)
		{
			// Entities of the map, in its package or in their own (one file per entity)
			if (It->GetTypedOuter<UWorld>() != World || It->IsTemplate())
			{
				continue;
			}
			const verse::mesh_component* Mesh = FindMeshComponent(**It);
			if (Mesh == nullptr)
			{
				continue;
			}

			const FString Where = It->GetPathName();
			// An entity without a record of its own is a template-only one (a child a prefab gained after the map was saved), which reads its
			// values from its class chain
			const UE::EntityMetaData::FEntityMetaDataId StoreEntityId = Store.FindEntity(FSoftObjectPath(*It));
			const UE::EntityMetaData::Tests::Utils::FTemplateOnlyEntity* TemplateOnly = StoreEntityId.IsSet() ? nullptr : TemplateOnlyEntities.Find(FSoftObjectPath(*It));
			if (!TestTrue(FString::Printf(TEXT("'%s' has a metadata record, or is a template-only entity"), *Where), StoreEntityId.IsSet() || TemplateOnly != nullptr))
			{
				continue;
			}

			const FEntityMetaDataComposedRecord* Composed = TemplateOnly != nullptr ? TemplateOnly->Record : Read::FindComposedRecord(*Tree, Tree->FindByStoreEntity(StoreEntityId));
			NumWithRecord += Composed != nullptr ? 1 : 0;
			NumTemplateOnly += TemplateOnly != nullptr ? 1 : 0;

			FEntityMetaDataMeshComponentValues Live;
			UE::EntityMetaData::Read::ReadLiveMeshComponentValues(*Mesh, Live);

			FEntityMetaDataMeshComponentValues Derived;
			if (Composed == nullptr || !UE::EntityMetaData::Read::BuildMeshComponentValues(*Composed, Derived))
			{
				NotBuilt.Add(Where);
				++NumChecked;
				continue;
			}

			const FString Differences = DescribeDifferences(Live, Derived);
			TestTrue(FString::Printf(TEXT("'%s' mesh values from the record match the live component%s%s"), *Where, Differences.IsEmpty() ? TEXT("") : TEXT(": "), *Differences), Differences.IsEmpty());
			TestEqual(FString::Printf(TEXT("'%s' visibility from the record matches the live component"), *Where), Derived.IsVisible(), Mesh->IsVisible());

			++NumChecked;
		}

		AddInfo(FString::Printf(TEXT("'%s': checked %d meshes, %d with a record (%d of them template-only, read from their class chain)."), MapPackage, NumChecked, NumWithRecord, NumTemplateOnly));
		TestTrue(FString::Printf(TEXT("'%s' places at least one mesh"), MapPackage), NumChecked > 0);
		TestTrue(FString::Printf(TEXT("'%s': every mesh's values build from its record (%d do not: %s)"), MapPackage, NotBuilt.Num(), *FString::Join(NotBuilt, TEXT(", "))), NotBuilt.IsEmpty());
	}

	if (NumMaps == 0)
	{
		AddInfo(TEXT("Neither the gym nor the truck map can be made in this project. Nothing to check."));
	}
	return true;
}

/**
 * Lighting channels inherit one by one through the record: an instance of a truck prefab placed in the truck map overrides lighting
 * channel 1, then the truck prefab changes lighting channel 2, and the instance's mesh values built from metadata hold both changes,
 * without the map being resaved after the prefab's change.
 *
 * Why: a record holding the three channels packed into one field could not express this.
 *
 * Example - a truck instance saved in the map's own package, whose mesh component leaves channels 1 and 2 to the prefab:
 * - channel 0: the prefab's value (neither the prefab nor the instance changes channel 0);
 * - channel 1: the opposite of the prefab's value (the instance's own override);
 * - channel 2: the opposite of the prefab's first value (the prefab's later change, which the instance inherits).
 *
 * Runs on the truck map generated in the test's own folder (PrepareTruckMap).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataVisualizationRecordLightingChannelsTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".VisualizationRecord.LightingChannels", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataVisualizationRecordLightingChannelsTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::VisualizationRecord;

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("VisualizationRecordLightingChannels"));
	UE::EntityMetaData::Tests::Content::FTruckMapContent Truck;
	if (!UE::EntityMetaData::Tests::Content::PrepareTruckMap(*this, TestContent.GetPackagePath(), Truck))
	{
		return true;
	}

	FEditorFileUtils::LoadMap(Truck.MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	UWorld* World = GEditor->GetEditorWorldContext().World();
	UTEST_NOT_NULL("The test map loaded", World);
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("The world has entity metadata", WorldMetaData);
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	const FEntityMetaDataStore& Store = WorldMetaData->GetStore();

	// A prefab instance whose mesh overrides neither of the two channels the test edits.
	UEntityPrefab* Prefab = nullptr;
	FString MeshPath;
	FString EntityPath;
	for (TObjectIterator<verse::entity> It; It && Prefab == nullptr; ++It)
	{
		// Only entities saved in the map's own package: this test saves the map package alone, which would not save an entity stored in its
		// own package (one file per entity)
		if (It->GetPackage() != World->GetPackage() || It->IsTemplate() || GetPrefab(It->GetClass()) == nullptr)
		{
			continue;
		}
		verse::mesh_component* Mesh = FindMeshComponent(**It);
		const FProperty* Channel1 = Mesh != nullptr ? UE::EntityMetaData::Tests::Utils::FindByVerseName(Mesh->GetClass(), TEXT("AffectedByLightingChannel1")) : nullptr;
		const FProperty* Channel2 = Mesh != nullptr ? UE::EntityMetaData::Tests::Utils::FindByVerseName(Mesh->GetClass(), TEXT("AffectedByLightingChannel2")) : nullptr;
		if (Channel1 != nullptr && Channel2 != nullptr && UE::EntityMetaData::Tests::Utils::GetPropertyOverrideOperation(*Mesh, *Channel1) == EOverriddenPropertyOperation::None && UE::EntityMetaData::Tests::Utils::GetPropertyOverrideOperation(*Mesh, *Channel2) == EOverriddenPropertyOperation::None)
		{
			Prefab = GetPrefab(It->GetClass());
			MeshPath = Mesh->GetPathName();
			EntityPath = It->GetPathName();
		}
	}
	if (Prefab == nullptr)
	{
		AddError(TEXT("No truck instance in the map's own package leaves both lighting channels 1 and 2 to its prefab."));
		return true;
	}

	auto FindInstanceMesh = [&MeshPath]() { return FindObject<verse::mesh_component>(nullptr, *MeshPath); };
	auto FindTemplateMesh = [Prefab]() -> verse::mesh_component*
	{
		verse::entity* Template = Prefab->GeneratedClass != nullptr ? Prefab->GeneratedClass->GetDefaultObject<verse::entity>() : nullptr;
		return Template != nullptr ? FindMeshComponent(*Template) : nullptr;
	};

	verse::mesh_component* InstanceMesh = FindInstanceMesh();
	verse::mesh_component* TemplateMesh = FindTemplateMesh();
	UTEST_NOT_NULL("The instance's mesh was found", InstanceMesh);
	UTEST_NOT_NULL("The prefab's mesh was found", TemplateMesh);

	const FBoolProperty* Channel0 = CastField<FBoolProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(InstanceMesh->GetClass(), TEXT("AffectedByLightingChannel0")));
	const FBoolProperty* Channel1 = CastField<FBoolProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(InstanceMesh->GetClass(), TEXT("AffectedByLightingChannel1")));
	const FBoolProperty* Channel2 = CastField<FBoolProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(InstanceMesh->GetClass(), TEXT("AffectedByLightingChannel2")));
	UTEST_NOT_NULL("Lighting channel 0 is a bool property", Channel0);
	UTEST_NOT_NULL("Lighting channel 1 is a bool property", Channel1);
	UTEST_NOT_NULL("Lighting channel 2 is a bool property", Channel2);

	const bool bTemplateChannel0 = Channel0->GetPropertyValue_InContainer(TemplateMesh);
	const bool bTemplateChannel1 = Channel1->GetPropertyValue_InContainer(TemplateMesh);
	const bool bTemplateChannel2 = Channel2->GetPropertyValue_InContainer(TemplateMesh);
	AddInfo(FString::Printf(TEXT("Instance '%s': prefab channels (%d, %d, %d); the instance sets channel 1 to %d, then the prefab sets channel 2 to %d."), *EntityPath, bTemplateChannel0, bTemplateChannel1, bTemplateChannel2, !bTemplateChannel1, !bTemplateChannel2));

	auto SaveMap = [World]() { return UEditorLoadingAndSavingUtils::SavePackages({ World->GetPackage() }, /*bOnlyDirty*/ false); };
	EditLikeDetailsPanel(*Channel1, [&]() { Channel1->SetPropertyValue_InContainer(InstanceMesh, !bTemplateChannel1); }, *InstanceMesh);
	UTEST_TRUE("The map was saved with the instance's channel 1 override", SaveMap());

	EditLikeDetailsPanel(*Channel2, [&]() { Channel2->SetPropertyValue_InContainer(TemplateMesh, !bTemplateChannel2); }, *TemplateMesh);
	UTEST_TRUE("The prefab was saved with its channel 2 edit", SavePrefab(*Prefab));
	WorldMetaData->Refresh();

	const UE::EntityMetaData::FEntityMetaDataId StoreEntityId = Store.FindEntity(FSoftObjectPath(EntityPath));
	UTEST_TRUE("The instance has a metadata record", StoreEntityId.IsSet());
	InstanceMesh = FindInstanceMesh();
	UTEST_NOT_NULL("The instance's mesh is found again", InstanceMesh);

	Read::FResolvedEntityTree* Tree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(World);
	UTEST_NOT_NULL("The world has a resolved entity tree", Tree);
	const UE::EntityMetaData::FMetaDataUseScope UseScope;
	const FEntityMetaDataComposedRecord* Composed = Read::FindComposedRecord(*Tree, Tree->FindByStoreEntity(StoreEntityId));
	UTEST_NOT_NULL("The instance has a composed record", Composed);
	FEntityMetaDataMeshComponentValues Derived;
	UTEST_TRUE("The mesh values build from the record", UE::EntityMetaData::Read::BuildMeshComponentValues(*Composed, Derived));
	TestEqual("Channel 0 follows the prefab, which did not change it", Derived.AffectedByLightingChannel0, bTemplateChannel0);
	TestEqual("Channel 1 is the instance's own override", Derived.AffectedByLightingChannel1, !bTemplateChannel1);
	TestEqual("Channel 2 follows the prefab's later edit", Derived.AffectedByLightingChannel2, !bTemplateChannel2);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
