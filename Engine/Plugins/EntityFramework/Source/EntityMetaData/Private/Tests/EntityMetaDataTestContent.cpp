// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tests/EntityMetaDataTestContent.h"
#include "Tests/EntityMetaDataTestContentGym.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "AssetRegistry/AssetData.h"
#include "Assets/AssetTypes.h"
#include "Colors/VerseColor.h"
#include "Editor.h"
#include "Engine/Texture.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityNameHelpers.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "Read/EntityMetaDataReaders.h"
#include "EntityMetaDataStore.h"
#include "EntityPrefab.h"
#include "FileHelpers.h"
#include "HAL/FileManager.h"
#include "Interfaces/IPluginManager.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "LevelEntity.h"
#include "Materials/Material.h"
#include "MeshEntityComponent.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "SceneGraphUtil.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "Tests/Parity/EntityMetaDataCombinationMatrix.h"
#include "TransformEntityComponent.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"
#include "VerseAssetEditorUtils.h"

namespace UE::EntityMetaData
{

using Tests::Content::FTestMaterial;
using Tests::Content::FTruckMapContent;
using Tests::Content::MakeTruckPrefab;

using UE::EntityMetaData::Tests::Utils::EditLikeDetailsPanel;
using UE::EntityMetaData::Tests::CombinationMatrix::FindByVerseName;
using UE::EntityMetaData::Tests::CombinationMatrix::SetDouble;

/** The engine's cube mesh component class (VerseEngineAssets), the truck's child mesh. */
static const TCHAR* const CubeClassPath = TEXT("/VerseEngineAssets/_Verse/VNI/VerseEngineAssets.BasicShapes_cube");

/** A class loaded by path; null with an error added to InTest naming InWhat when it is not found. */
static UClass* LoadRequiredClass(FAutomationTestBase& InTest, const TCHAR* InPath, const TCHAR* InWhat)
{
	UClass* Class = LoadObject<UClass>(nullptr, InPath);
	if (Class == nullptr)
	{
		InTest.AddError(FString::Printf(TEXT("%s ('%s') is not found, although its plugin is enabled"), InWhat, InPath));
	}
	return Class;
}

/** Sets a bool field of InOutObject by its Verse name, as the details panel does. */
static void SetBool(FName InName, bool bInValue, UObject& InOutObject)
{
	const FBoolProperty* Property = CastFieldChecked<FBoolProperty>(FindByVerseName(InOutObject.GetClass(), InName));
	EditLikeDetailsPanel({ Property }, [&]() { Property->SetPropertyValue_InContainer(&InOutObject, bInValue); }, InOutObject);
}

/**
 * The Verse asset slot InSlotName (its Verse name) of InOwner, a mesh's material slot, resolved as the details panel resolves it; invalid
 * without one.
 */
static UE::VerseAssetsEditor::FVerseAssetSlot FindAssetSlot(UObject& InOwner, FName InSlotName)
{
	UE::VerseAssetsEditor::FVerseAssetSlot Slot;
	UE::VerseAssetsEditor::FindVerseAssetSlot(&InOwner, InSlotName, Slot);
	return Slot;
}

/**
 * Puts the asset InAsset in the slot InSlotName of InOutMesh as the slot's asset picker does (UE::VerseAssetsEditor::SetSlotAsset: a new
 * wrapper of the class the picker chooses, the slot recorded as an override). With bInEnableParameters, then switches the slot to the
 * asset's reflected class as the Enable Parameters button does (EnableSlotParams), so that the asset's parameters can be edited. Returns
 * the slot's wrapper, or null when the slot is not found or an edit fails.
 */
static UObject* ReplaceSlotWrapper(FName InSlotName, const UObject& InAsset, bool bInEnableParameters, verse::mesh_component& InOutMesh)
{
	const UE::VerseAssetsEditor::FVerseAssetSlot Slot = FindAssetSlot(InOutMesh, InSlotName);
	if (!Slot.IsValid() || !UE::VerseAssetsEditor::SetSlotAsset(Slot, FAssetData(&InAsset), /*bPreserveMatchingParams*/ false))
	{
		return nullptr;
	}
	if (bInEnableParameters && !UE::VerseAssetsEditor::EnableSlotParams(Slot))
	{
		return nullptr;
	}
	return Slot.GetWrapper();
}

/**
 * Sets the scalar parameter InName of the material in the slot InSlotName of InOutMesh to InValue, as the details panel's parameter row
 * does (UE::VerseAssetsEditor::SetParamValueFromText: the override recorded; a slot holding a wrapper its owner does not own first gets one
 * of its own). False when the slot has no such parameter.
 */
static bool SetScalarParameter(FName InSlotName, FName InName, double InValue, verse::mesh_component& InOutMesh)
{
	const UE::VerseAssetsEditor::FVerseAssetSlot Slot = FindAssetSlot(InOutMesh, InSlotName);
	return Slot.IsValid() && UE::VerseAssetsEditor::SetParamValueFromText(Slot, InName, FString::Printf(TEXT("%.17g"), InValue));
}

Tests::Content::FTestMaterial Tests::Content::GetTestMaterial(FAutomationTestBase& InTest)
{
	FTestMaterial Out;
	Out.Material = LoadObject<UMaterial>(nullptr, Assets::TestMaterialPath);
	if (!InTest.TestNotNull(FString::Printf(TEXT("The test material '%s' (%s)"), Assets::TestMaterialPath, Utils::TestContentPlugin), Out.Material))
	{
		return FTestMaterial();
	}
	Out.WrapperClass = UE::VerseAssetsEditor::FindReflectedVerseAssetClass(verse::material::StaticClass(), FSoftObjectPath(Out.Material));
	if (!InTest.TestNotNull(FString::Printf(TEXT("The Verse wrapper class of the test material '%s'"), Assets::TestMaterialPath), Out.WrapperClass))
	{
		return FTestMaterial();
	}
	return Out;
}

bool Tests::Content::HasTruckContentPlugins(FAutomationTestBase& InTest)
{
	for (const TCHAR* Plugin : { Utils::TestContentPlugin, TEXT("VerseEngineAssets") })
	{
		if (!Utils::IsTestPluginEnabled(InTest, Plugin, TEXT("the test, built on the truck test content,")))
		{
			return false;
		}
	}
	return true;
}

UClass* Tests::Content::FindTruckMeshClass(FAutomationTestBase& InTest)
{
	return LoadRequiredClass(InTest, Assets::TruckMeshClassPath, TEXT("The truck mesh component class (VerseContent)"));
}

UEntityPrefab* Tests::Content::MakeTruckPrefab(FAutomationTestBase& InTest, const FString& InFolder, const TCHAR* InName)
{
	const FTestMaterial TestMaterial = GetTestMaterial(InTest);
	UClass* MeshClass = FindTruckMeshClass(InTest);
	UClass* RotateSelfClass = LoadRequiredClass(InTest, Assets::RotateSelfClassPath, TEXT("The rotate_self component class (VerseContent)"));
	UClass* FlagClass = LoadRequiredClass(InTest, Assets::FlagComponentClassPath, TEXT("The flag component class (VerseContent)"));
	UClass* CubeClass = LoadRequiredClass(InTest, CubeClassPath, TEXT("The cube mesh component class (VerseEngineAssets)"));
	if (TestMaterial.WrapperClass == nullptr || MeshClass == nullptr || RotateSelfClass == nullptr || FlagClass == nullptr || CubeClass == nullptr)
	{
		return nullptr;
	}

	UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), InName, InFolder / InName);
	verse::entity* Root = Prefab != nullptr && Prefab->GeneratedClass != nullptr ? Cast<verse::entity>(Prefab->GeneratedClass->GetDefaultObject()) : nullptr;
	if (!InTest.TestNotNull(TEXT("The truck prefab and its root"), Root))
	{
		return nullptr;
	}
	verse::transform_component* RootTransform = UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Root);
	verse::component* RotateSelf = UE::SceneGraphAPI::CreateComponent(Root, TSubclassOf<verse::component>(RotateSelfClass));
	verse::mesh_component* Mesh = Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(Root, TSubclassOf<verse::component>(MeshClass)));
	if (RootTransform == nullptr || RotateSelf == nullptr || Mesh == nullptr)
	{
		InTest.AddError(TEXT("The truck prefab root's components are not all created"));
		return nullptr;
	}
	FTransform RootLocal(FVector(0.0, 0.0, 20.0));
	RootLocal.SetScale3D(FVector(0.4375));
	RootTransform->SetLocalFTransform(RootLocal);
	SetDouble("RotationSpeedDegreesPerSecond", 5.0, *RotateSelf);
	UObject* Tan = ReplaceSlotWrapper("Tan", *TestMaterial.Material, /*bInEnableParameters*/ true, *Mesh);
	if (!InTest.TestTrue(TEXT("The truck mesh's Tan slot holds the test material with its parameters enabled"), Tan != nullptr && Tan->GetClass() == TestMaterial.WrapperClass))
	{
		return nullptr;
	}
	if (!InTest.TestTrue(TEXT("The truck mesh's Tan MyScalarParam is set"), SetScalarParameter("Tan", "MyScalarParam", 0.6, *Mesh)))
	{
		return nullptr;
	}

	verse::entity* Child = UE::SceneGraphAPI::CreateEntity(Root, verse::entity::StaticClass(), FName(TEXT("entity")));
	verse::entity* GrandChild = nullptr;
	if (Child != nullptr)
	{
		GrandChild = UE::SceneGraphAPI::CreateEntity(Child, verse::entity::StaticClass(), FName(TEXT("entity")));
	}
	if (!InTest.TestTrue(TEXT("The truck prefab's child and grandchild"), Child != nullptr && GrandChild != nullptr))
	{
		return nullptr;
	}
	UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Child)->SetLocalFTransform(FTransform(FVector(0.0, 0.0, 91.428571)));
	UE::SceneGraphAPI::CreateComponent(Child, TSubclassOf<verse::component>(CubeClass));
	UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(GrandChild)->SetLocalFTransform(FTransform(FVector(0.0, -68.571429, 68.571429)));
	verse::component* Flag = UE::SceneGraphAPI::CreateComponent(GrandChild, TSubclassOf<verse::component>(FlagClass));
	if (!InTest.TestNotNull(TEXT("The truck prefab's flag component"), Flag))
	{
		return nullptr;
	}
	SetBool("BoolParam", true, *Flag);

	FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
	if (!InTest.TestTrue(TEXT("The truck prefab saved"), UE::EntityMetaData::Tests::Utils::SavePrefab(*Prefab)))
	{
		return nullptr;
	}
	return Prefab;
}

/**
 * The truck map, made and saved in InFolder with its prefab (MakeTruckPrefab): two instances of the prefab, the first moved and setting its
 * Tan wrapper's MyScalarParam to 2, the second moved with a wrapper of the second test material (M_TestSecond) in its Base slot. The editor world is a new blank
 * map afterwards. False, with errors added to InTest, when it cannot be made.
 */
static bool MakeTruckMap(FAutomationTestBase& InTest, const FString& InFolder, FTruckMapContent& Out)
{
	Out = FTruckMapContent();
	Out.Prefab = MakeTruckPrefab(InTest, InFolder);
	const UObject* SecondMaterial = LoadObject<UObject>(nullptr, Tests::Content::Assets::SecondMaterialPath);
	if (!InTest.TestNotNull(TEXT("The second test material (VerseContent)"), SecondMaterial) || Out.Prefab == nullptr)
	{
		return false;
	}
	Out.MapPackage = InFolder / TEXT("Truck_Map");
	Out.MapFilename = FPackageName::LongPackageNameToFilename(Out.MapPackage, FPackageName::GetMapPackageExtension());

	// Saved under its name first, so that the save below is not a first save under a new name, which saves a copy of the world
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	if (!InTest.TestTrue(TEXT("The truck map saved (first)"), UEditorLoadingAndSavingUtils::SaveMap(World, Out.MapPackage)))
	{
		return false;
	}
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	auto Place = [&](const TCHAR* Name, const FVector& Translation) -> verse::mesh_component*
	{
		verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Out.Prefab->GeneratedClass)).SetEntityName(Name));
		verse::transform_component* Transform = UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Instance);
		FTransform Local = Transform->GetLocalFTransform();
		Local.SetTranslation(Translation);
		Transform->SetLocalFTransform(Local);
		return UE::EntityMetaData::Tests::CombinationMatrix::FindComponent<verse::mesh_component>(*Instance);
	};
	verse::mesh_component* FirstMesh = Place(TEXT("Truck_Instance"), FVector(460.0, -20.0, -10.0));
	verse::mesh_component* SecondMesh = Place(TEXT("Truck_Instance2"), FVector(540.0, 390.0, -40.0));
	if (!InTest.TestNotNull(TEXT("The truck map's first instance's mesh"), FirstMesh) || !InTest.TestNotNull(TEXT("The truck map's second instance's mesh"), SecondMesh))
	{
		return false;
	}
	if (!InTest.TestTrue(TEXT("The first instance's Tan MyScalarParam is set"), SetScalarParameter("Tan", "MyScalarParam", 2.0, *FirstMesh)))
	{
		return false;
	}
	if (!InTest.TestNotNull(TEXT("The second instance's Base slot holds a wrapper of the second test material"), ReplaceSlotWrapper("Base", *SecondMaterial, /*bInEnableParameters*/ false, *SecondMesh)))
	{
		return false;
	}
	if (!InTest.TestTrue(TEXT("The truck map saved"), UEditorLoadingAndSavingUtils::SaveMap(World, Out.MapPackage)))
	{
		return false;
	}
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	return true;
}

bool Tests::Content::PrepareTruckMap(FAutomationTestBase& InTest, const FString& InFolder, FTruckMapContent& Out)
{
	Out = FTruckMapContent();
	return HasTruckContentPlugins(InTest) && MakeTruckMap(InTest, InFolder, Out);
}

UEntityPrefab* Tests::Content::PrepareTruckPrefab(FAutomationTestBase& InTest, const FString& InFolder, const TCHAR* InName)
{
	return HasTruckContentPlugins(InTest) ? MakeTruckPrefab(InTest, InFolder, InName) : nullptr;
}

/*
 * The gym: the content that exercises entity metadata: one prefab per kind of inheritance, and a map holding one instance per combination
 * the format has to represent.
 *
 * Besides its placement transform, each instance overrides one value it inherits from its prefab (or none, for the untouched controls), so a wrong
 * resolution points at one mechanism instead of a guess. The content is authored through the SceneGraph API (UE::SceneGraphAPI,
 * UE::SceneGraphUtil) rather than USceneGraphEditorSubsystem, the editor's scripting entry for creating entities and prefabs: that subsystem
 * is private to EntityEditor, which depends on this module.
 *
 * The cases (GymCases), by the prefab they place:
 *   - Case01 to Case10, Prefab_Base: untouched, then one edit each (a child or a grandchild moved, a mesh's render flags, an entity or a
 *     subtree removed, a component removed, an entity or a component added, a mesh replaced by another class);
 *   - Case11 to Case13, Prefab_Derived (derived from Prefab_Base); Case14, Prefab_Nested (holds an instance of Prefab_Base);
 *   - Case15 and Case16, Prefab_FlaggedBase (a render flag away from its default in the template);
 *   - Case17 to Case19, the chain Prefab_ChainBase, Prefab_ChainDerived, Prefab_ChainReAdd (which children exist);
 *   - Case20 to Case34, the matrix family Prefab_MatrixL1, Prefab_MatrixL2, Prefab_MatrixL3 (the table before BuildMatrixL1Prefab);
 *   - Case35 to Case42, the material family Prefab_MatBase, Prefab_MatDerived, Prefab_MatNested (the table before BuildMatBasePrefab),
 *     only where the truck mesh's and the test material's plugins are enabled (HasGymMaterialCasePlugins);
 *   - Case43, Prefab_LateChild, which gains a child after the map is saved (AddLateChildAfterMapSave).
 */

const TCHAR* const Tests::Content::GymPrefabNames[14] = { TEXT("Prefab_Base"), TEXT("Prefab_Derived"), TEXT("Prefab_Nested"), TEXT("Prefab_FlaggedBase"), TEXT("Prefab_ChainBase"), TEXT("Prefab_ChainDerived"), TEXT("Prefab_ChainReAdd"), TEXT("Prefab_MatrixL1"), TEXT("Prefab_MatrixL2"), TEXT("Prefab_MatrixL3"), TEXT("Prefab_MatBase"), TEXT("Prefab_MatDerived"), TEXT("Prefab_MatNested"), TEXT("Prefab_LateChild") };
const TCHAR* const Tests::Content::GymMapName = TEXT("Gym_Map");
const TCHAR* const Tests::Content::GymInlineMapName = TEXT("Gym_Map_Inline");

bool Tests::Content::HasGymMaterialCasePlugins()
{
	return Utils::HasTestContent();
}

bool Tests::Content::IsGymMaterialPrefab(const TCHAR* InName)
{
	for (const TCHAR* MaterialPrefab : { TEXT("Prefab_MatBase"), TEXT("Prefab_MatDerived"), TEXT("Prefab_MatNested") })
	{
		if (FCString::Strcmp(InName, MaterialPrefab) == 0)
		{
			return true;
		}
	}
	return false;
}

FString Tests::Content::GymPackage(const FString& InFolder, const TCHAR* InName)
{
	return InFolder / InName;
}

FString Tests::Content::GymPrefabPath(const FString& InFolder, const TCHAR* InName)
{
	return GymPackage(InFolder, InName) + TEXT(".") + InName;
}

namespace Tests::Content::Gym
{

UClass* LoadShapeComponentClass(const FBuild& InBuild, const TCHAR* InShapeName)
{
	const FString Path = FString::Printf(TEXT("/VerseEngineAssets/_Verse/VNI/VerseEngineAssets.%s"), InShapeName);
	UClass* Class = LoadClass<verse::mesh_component>(nullptr, *Path);
	if (Class == nullptr)
	{
		InBuild.Error(FString::Printf(TEXT("could not load the shape component class '%s'"), *Path));
	}
	return Class;
}

verse::entity* AddChild(const FBuild& InBuild, const TCHAR* InNamePrefix, const TCHAR* InShapeName, const FVector& InLocalOffset, TNotNull<verse::entity*> InOutParent)
{
	verse::entity* Child = UE::SceneGraphAPI::CreateEntity(InOutParent, verse::entity::StaticClass(), FName(InNamePrefix));
	verse::transform_component* Transform = Child != nullptr ? UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Child) : nullptr;
	if (Transform == nullptr)
	{
		InBuild.Error(FString::Printf(TEXT("could not create a child entity '%s' with a transform under '%s'"), InNamePrefix, *InOutParent->GetName()));
		return nullptr;
	}
	Transform->SetLocalFTransform(FTransform(InLocalOffset));
	if (InShapeName != nullptr)
	{
		UClass* ShapeClass = LoadShapeComponentClass(InBuild, InShapeName);
		if (ShapeClass == nullptr || UE::SceneGraphAPI::CreateComponent(Child, ShapeClass) == nullptr)
		{
			InBuild.Error(FString::Printf(TEXT("could not give '%s' a %s mesh"), InNamePrefix, InShapeName));
			return nullptr;
		}
	}
	return Child;
}

verse::entity* FindChild(TNotNull<const verse::entity*> InParent, const TCHAR* InBaseName)
{
	const FName Wanted(InBaseName);
	for (TNonNullPtr<verse::entity> Child : InParent->GetEntities())
	{
		if (UE::EntityNameHelpers::GetEntityNameWithoutGuid(Child->GetFName()) == Wanted)
		{
			return Child;
		}
	}
	return nullptr;
}

verse::component* FindComponentOfClass(TNotNull<const verse::entity*> InEntity, const UClass* InBase)
{
	for (TNonNullPtr<verse::component> Component : InEntity->GetComponents())
	{
		if (InBase != nullptr && Component->GetClass()->IsChildOf(InBase))
		{
			return Component;
		}
	}
	return nullptr;
}

/** The mesh component of the child of InParent named InChildBaseName (without its unique suffix), or null. */
static verse::mesh_component* FindChildMesh(TNotNull<const verse::entity*> InParent, const TCHAR* InChildBaseName)
{
	verse::entity* Child = FindChild(InParent, InChildBaseName);
	return Child != nullptr ? Cast<verse::mesh_component>(FindComponentOfClass(Child, verse::mesh_component::StaticClass())) : nullptr;
}

/**
 * Moves the child of InOutParent named InChildBaseName to InLocalOffset. Each of these child-editing helpers adds an error rather than returning
 * quietly: a step that cannot find what it meant to change leaves a case that differs from its prefab in no way at all.
 */
static bool SetChildOffset(const FBuild& InBuild, const TCHAR* InChildBaseName, const FVector& InLocalOffset, TNotNull<verse::entity*> InOutParent)
{
	verse::entity* Child = FindChild(InOutParent, InChildBaseName);
	verse::transform_component* Transform = Child != nullptr ? UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Child) : nullptr;
	if (Transform == nullptr)
	{
		return InBuild.Error(FString::Printf(TEXT("'%s' has no child '%s' with a transform to move"), *InOutParent->GetName(), InChildBaseName));
	}
	Transform->SetLocalFTransform(FTransform(InLocalOffset));
	return true;
}

/** Sets one field of the visualization fragment, the translucency sort priority, on the mesh of the child of InOutParent named InChildBaseName. */
static bool SetChildSortPriority(const FBuild& InBuild, const TCHAR* InChildBaseName, int32 InSortPriority, TNotNull<verse::entity*> InOutParent)
{
	verse::mesh_component* Mesh = FindChildMesh(InOutParent, InChildBaseName);
	if (Mesh == nullptr)
	{
		return InBuild.Error(FString::Printf(TEXT("'%s' has no child '%s' with a mesh to set a sort priority on"), *InOutParent->GetName(), InChildBaseName));
	}
	Mesh->SetTranslucencySortPriority(InSortPriority);
	return true;
}

/**
 * Sets the shadow flag (CastShadow) of the visualization fragment to bInCastShadow, on the mesh of the child of InOutParent named InChildBaseName.
 */
static bool SetChildCastShadow(const FBuild& InBuild, const TCHAR* InChildBaseName, bool bInCastShadow, TNotNull<verse::entity*> InOutParent)
{
	verse::mesh_component* Mesh = FindChildMesh(InOutParent, InChildBaseName);
	if (Mesh == nullptr)
	{
		return InBuild.Error(FString::Printf(TEXT("'%s' has no child '%s' with a mesh to set a shadow flag on"), *InOutParent->GetName(), InChildBaseName));
	}
	Mesh->SetCastShadow(bInCastShadow);
	return true;
}

bool DestroyChild(TNotNull<verse::entity*> InOutParent, TNotNull<verse::entity*> InOutChild)
{
	if (InOutParent->IsTemplate())
	{
		return UE::SceneGraphAPI::RemoveOwnedEntity(InOutParent, InOutChild);
	}
	ULevel* Level = InOutParent->GetLevel();
	if (Level == nullptr)
	{
		return false;
	}
	ALevelEntity::GetOrCreateLevelEntityActor(Level)->DestroyEntity(InOutChild);
	return true;
}

/** Removes the child of InOutParent named InChildBaseName from InOutParent entirely, subtree and all (DestroyChild). */
static bool RemoveChild(const FBuild& InBuild, const TCHAR* InChildBaseName, TNotNull<verse::entity*> InOutParent)
{
	verse::entity* Child = FindChild(InOutParent, InChildBaseName);
	if (Child == nullptr || !DestroyChild(InOutParent, Child))
	{
		return InBuild.Error(FString::Printf(TEXT("'%s' has no child '%s' that could be removed"), *InOutParent->GetName(), InChildBaseName));
	}
	return true;
}

/** Removes the mesh component of the child of InOutParent named InChildBaseName, as the details panel's remove does (DestroyComponent). */
static bool RemoveChildMesh(const FBuild& InBuild, const TCHAR* InChildBaseName, TNotNull<verse::entity*> InOutParent)
{
	verse::entity* Child = FindChild(InOutParent, InChildBaseName);
	verse::component* Mesh = Child != nullptr ? FindComponentOfClass(Child, verse::mesh_component::StaticClass()) : nullptr;
	if (Mesh == nullptr || !UE::SceneGraphAPI::DestroyComponent(Child, Mesh))
	{
		return InBuild.Error(FString::Printf(TEXT("'%s' has no child '%s' with a mesh that could be removed"), *InOutParent->GetName(), InChildBaseName));
	}
	return true;
}

/** Gives the child of InOutParent named InChildBaseName a mesh of the shape InShapeName, which the child did not have. */
static bool AddChildMesh(const FBuild& InBuild, const TCHAR* InChildBaseName, const TCHAR* InShapeName, TNotNull<verse::entity*> InOutParent)
{
	verse::entity* Child = FindChild(InOutParent, InChildBaseName);
	UClass* ShapeClass = Child != nullptr ? LoadShapeComponentClass(InBuild, InShapeName) : nullptr;
	if (ShapeClass == nullptr || UE::SceneGraphAPI::CreateComponent(Child, ShapeClass) == nullptr)
	{
		return InBuild.Error(FString::Printf(TEXT("could not give '%s's child '%s' a mesh"), *InOutParent->GetName(), InChildBaseName));
	}
	return true;
}

void LogTemplateChildren(UEntityPrefab& InPrefab, const TCHAR* InPrefabName)
{
	UClass* GeneratedClass = InPrefab.GeneratedClass.Get();
	verse::entity* Compiled = GeneratedClass != nullptr ? GeneratedClass->GetDefaultObject<verse::entity>() : nullptr;
	if (Compiled == nullptr)
	{
		return;
	}
	FString ChildNames;
	for (TNonNullPtr<verse::entity> Child : Compiled->GetEntities())
	{
		ChildNames += ChildNames.IsEmpty() ? Child->GetName() : FString(TEXT(", ")) + Child->GetName();
	}
	UE_LOGF(LogTemp, Display, "[Gym] %ls's template has children: %ls", InPrefabName, ChildNames.IsEmpty() ? TEXT("<none>") : *ChildNames);
}

/**
 * Sort priorities the matrix family authors, one per level, so a resolved value says which level answered: distinct from each other and
 * from the 7 the flagged cases use.
 */
static constexpr int32 MatrixBaseSortPriority = 11;
static constexpr int32 MatrixMidSortPriority = 13;
static constexpr int32 MatrixLeafSortPriority = 17;

/** A new prefab made from the hierarchy under InOutRoot, which the level then holds an instance of; null with an error when it fails. */
static UEntityPrefab* MakePrefabFromEntity(const FBuild& InBuild, const TCHAR* InPrefabName, verse::entity* InOutRoot)
{
	if (InOutRoot == nullptr)
	{
		InBuild.Error(FString::Printf(TEXT("could not create the root of %s"), InPrefabName));
		return nullptr;
	}
	UEntityPrefab* Prefab = UE::SceneGraphUtil::CreateEmptyPrefab(InPrefabName, GymPackage(InBuild.Folder, InPrefabName));
	if (Prefab == nullptr || UE::SceneGraphUtil::CreatePrefabFromEntity(InOutRoot, Prefab) == nullptr)
	{
		InBuild.Error(FString::Printf(TEXT("could not convert the authored hierarchy into %s"), InPrefabName));
		return nullptr;
	}
	return Prefab;
}

/** A new prefab deriving from InParentClass; null with an error when it fails. */
static UEntityPrefab* MakeDerivedPrefab(const FBuild& InBuild, TNotNull<UClass*> InParentClass, const TCHAR* InPrefabName)
{
	UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(static_cast<TSubclassOf<verse::entity>>(InParentClass), InPrefabName, GymPackage(InBuild.Folder, InPrefabName));
	if (Prefab == nullptr)
	{
		InBuild.Error(FString::Printf(TEXT("could not create the %s prefab asset"), InPrefabName));
	}
	return Prefab;
}

/**
 * The base prefab Prefab_Base: a root GymRoot with three children Cube, Sphere and Cylinder, and a grandchild Cone under Cube. The
 * grandchild Cone is what makes an override two levels under the instance root reachable. The derived prefab Prefab_Derived moves only
 * Cylinder, so Cube and Sphere in an instance of Prefab_Derived still hold the values Prefab_Base set: "inherited from the first prefab of
 * the chain" stays testable.
 */
static UEntityPrefab* BuildBasePrefab(const FBuild& InBuild, verse::entity& InOutLevelRoot)
{
	verse::entity* Root = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(&InOutLevelRoot).SetEntityName(FName(TEXT("GymRoot"))));
	if (Root != nullptr)
	{
		UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Root);
		verse::entity* Branch = AddChild(InBuild, TEXT("Cube"), TEXT("BasicShapes_cube"), FVector(100.0, 0.0, 0.0), Root);
		AddChild(InBuild, TEXT("Sphere"), TEXT("BasicShapes_sphere"), FVector(0.0, 100.0, 0.0), Root);
		AddChild(InBuild, TEXT("Cylinder"), TEXT("BasicShapes_cylinder"), FVector(0.0, 0.0, 100.0), Root);
		if (Branch != nullptr)
		{
			AddChild(InBuild, TEXT("Cone"), TEXT("BasicShapes_cone"), FVector(50.0, 50.0, 0.0), Branch);
		}
	}
	return MakePrefabFromEntity(InBuild, TEXT("Prefab_Base"), Root);
}

/**
 * A prefab Prefab_Derived deriving from Prefab_Base, which moves Prefab_Base's child Cylinder and leaves Cube and Sphere alone: what
 * separates "the instance changed what the middle level had already changed" (Cylinder) from "the instance changed what only the base
 * ever set" (Cube).
 */
static UEntityPrefab* BuildDerivedPrefab(const FBuild& InBuild, TNotNull<UClass*> InBaseClass)
{
	UEntityPrefab* Prefab = MakeDerivedPrefab(InBuild, InBaseClass, TEXT("Prefab_Derived"));
	if (Prefab == nullptr)
	{
		return nullptr;
	}
	// The class default object is the template instances resolve against, so an edit to the prefab is an edit here
	verse::entity* Template = Prefab->GeneratedClass->GetDefaultObject<verse::entity>();
	if (verse::entity* Cylinder = FindChild(Template, TEXT("Cylinder")))
	{
		if (verse::transform_component* Transform = UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Cylinder))
		{
			Transform->SetLocalFTransform(FTransform(FVector(0.0, 0.0, 300.0)));
		}
	}
	// Without the compile the generated class still holds the pre-edit template and instances inherit the old value
	FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
	return Prefab;
}

/**
 * The base prefab Prefab_ChainBase of a chain built to exercise the set of children rather than field values. Of its two children, KeepMe
 * is kept by every derived level and DropMe is deleted by the derived prefab Prefab_ChainDerived, which adds AddedByDerived. An instance of
 * Prefab_ChainDerived ends up with KeepMe and AddedByDerived: a set no single level's record states on its own.
 */
static UEntityPrefab* BuildChainBasePrefab(const FBuild& InBuild, verse::entity& InOutLevelRoot)
{
	verse::entity* Root = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(&InOutLevelRoot).SetEntityName(FName(TEXT("ChainRoot"))));
	if (Root != nullptr)
	{
		UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Root);
		// Named for what happens to them in the derived levels: KeepMe survives every level, DropMe is deleted by Prefab_ChainDerived
		AddChild(InBuild, TEXT("KeepMe"), TEXT("BasicShapes_cube"), FVector(100.0, 0.0, 0.0), Root);
		AddChild(InBuild, TEXT("DropMe"), TEXT("BasicShapes_sphere"), FVector(0.0, 100.0, 0.0), Root);
	}
	return MakePrefabFromEntity(InBuild, TEXT("Prefab_ChainBase"), Root);
}

/**
 * A prefab deriving from Prefab_ChainBase that changes the set of children on both sides: it deletes 'DropMe', which the base authored,
 * and adds 'AddedByDerived', which no base template has.
 */
static UEntityPrefab* BuildChainDerivedPrefab(const FBuild& InBuild, TNotNull<UClass*> InChainBaseClass)
{
	UEntityPrefab* Prefab = MakeDerivedPrefab(InBuild, InChainBaseClass, TEXT("Prefab_ChainDerived"));
	if (Prefab == nullptr)
	{
		return nullptr;
	}
	verse::entity* Template = Prefab->GeneratedClass->GetDefaultObject<verse::entity>();
	verse::entity* DropMe = FindChild(Template, TEXT("DropMe"));
	if (DropMe == nullptr || !UE::SceneGraphAPI::RemoveOwnedEntity(Template, DropMe))
	{
		InBuild.Error(TEXT("Prefab_ChainDerived could not remove the base's 'DropMe' from its template"));
		return nullptr;
	}
	if (AddChild(InBuild, TEXT("AddedByDerived"), TEXT("BasicShapes_cone"), FVector(0.0, -100.0, 0.0), Template) == nullptr)
	{
		return nullptr;
	}
	FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
	LogTemplateChildren(*Prefab, TEXT("Prefab_ChainDerived"));
	return Prefab;
}

/**
 * A third level Prefab_ChainReAdd, derived from Prefab_ChainDerived, that changes nothing of its own, built to be edited after the map is
 * saved. Prefab_ChainDerived removes DropMe; a level derived from Prefab_ChainDerived that re-adds a child named DropMe is the only way to
 * tell nearest-level-wins from a union over the chain. The re-add has to happen after the map's save (the test
 * RemovedChildReAddedByNearerLevel makes it).
 */
static UEntityPrefab* BuildChainReAddPrefab(const FBuild& InBuild, TNotNull<UClass*> InChainDerivedClass)
{
	UEntityPrefab* Prefab = MakeDerivedPrefab(InBuild, InChainDerivedClass, TEXT("Prefab_ChainReAdd"));
	if (Prefab != nullptr)
	{
		// Compiled although nothing was edited, so the prefab's generated class reaches the placement step in the state every other one does
		FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
	}
	return Prefab;
}

/**
 * A prefab whose child holds a mesh render flag away from the fragment field's own default: clearing CastShadow makes a value inherited
 * from the template and a value read from nothing differ.
 */
static UEntityPrefab* BuildFlaggedBasePrefab(const FBuild& InBuild, verse::entity& InOutLevelRoot)
{
	verse::entity* Root = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(&InOutLevelRoot).SetEntityName(FName(TEXT("FlaggedGymRoot"))));
	if (Root != nullptr)
	{
		UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Root);
		verse::entity* Child = AddChild(InBuild, TEXT("FlaggedCube"), TEXT("BasicShapes_cube"), FVector(100.0, 0.0, 0.0), Root);
		verse::mesh_component* Mesh = Child != nullptr ? Cast<verse::mesh_component>(FindComponentOfClass(Child, verse::mesh_component::StaticClass())) : nullptr;
		if (Mesh == nullptr)
		{
			InBuild.Error(TEXT("'FlaggedCube' has no mesh component, so its render flag cannot be authored"));
			return nullptr;
		}
		// Set while the hierarchy is still plain entities in the level, so the conversion carries it into the prefab's template
		Mesh->SetCastShadow(false);
	}
	return MakePrefabFromEntity(InBuild, TEXT("Prefab_FlaggedBase"), Root);
}

/** A prefab holding an instance of Prefab_Base as a child, so a reader meets an instance root nested inside another template. */
static UEntityPrefab* BuildNestedPrefab(const FBuild& InBuild, TNotNull<UClass*> InBaseClass, verse::entity& InOutLevelRoot)
{
	verse::entity* OuterRoot = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(&InOutLevelRoot).SetEntityName(FName(TEXT("NestedRoot"))));
	if (OuterRoot != nullptr)
	{
		const verse::entity* Inner = UE::SceneGraphAPI::CreateEntity(OuterRoot, InBaseClass, FName(TEXT("Inner")));
		if (Inner == nullptr)
		{
			InBuild.Error(TEXT("could not place a Prefab_Base instance inside Prefab_Nested"));
			return nullptr;
		}
	}
	return MakePrefabFromEntity(InBuild, TEXT("Prefab_Nested"), OuterRoot);
}

/**
 * The base prefab Prefab_MatrixL1 of the matrix family: one child per combination its derived levels exercise, each named for the level
 * that acts on the child ('Base*' for what no level derived from Prefab_MatrixL1 touches, 'Mid*' for what Prefab_MatrixL2 changes, 'Leaf*'
 * for what a placed instance changes). 'BaseValue' has two visualization fields away from their defaults (CastShadow off, sort priority
 * MatrixBaseSortPriority); 'MidCompAdd' and 'LeafCompAdd' have no mesh, so that adding a component is reachable.
 */
static UEntityPrefab* BuildMatrixL1Prefab(const FBuild& InBuild, verse::entity& InOutLevelRoot)
{
	verse::entity* Root = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(&InOutLevelRoot).SetEntityName(FName(TEXT("MatrixRoot"))));
	if (Root != nullptr)
	{
		UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Root);
		verse::entity* BaseOnly = AddChild(InBuild, TEXT("BaseOnly"), TEXT("BasicShapes_sphere"), FVector(0.0, 150.0, 0.0), Root);
		AddChild(InBuild, TEXT("BaseValue"), TEXT("BasicShapes_cube"), FVector(150.0, 0.0, 0.0), Root);
		if (BaseOnly != nullptr)
		{
			AddChild(InBuild, TEXT("BaseDeep"), TEXT("BasicShapes_cone"), FVector(0.0, 75.0, 0.0), BaseOnly);
		}
		AddChild(InBuild, TEXT("MidValue"), TEXT("BasicShapes_cylinder"), FVector(0.0, 0.0, 150.0), Root);
		AddChild(InBuild, TEXT("MidFlags"), TEXT("BasicShapes_cube"), FVector(150.0, 150.0, 0.0), Root);
		AddChild(InBuild, TEXT("MidDrop"), TEXT("BasicShapes_sphere"), FVector(-150.0, 0.0, 0.0), Root);
		AddChild(InBuild, TEXT("MidCompDrop"), TEXT("BasicShapes_cube"), FVector(0.0, -150.0, 0.0), Root);
		AddChild(InBuild, TEXT("MidCompAdd"), /*ShapeName*/ nullptr, FVector(-150.0, -150.0, 0.0), Root);
		AddChild(InBuild, TEXT("LeafValue"), TEXT("BasicShapes_cube"), FVector(150.0, 0.0, 150.0), Root);
		AddChild(InBuild, TEXT("LeafFlags"), TEXT("BasicShapes_sphere"), FVector(0.0, 150.0, 150.0), Root);
		AddChild(InBuild, TEXT("LeafDrop"), TEXT("BasicShapes_cylinder"), FVector(-150.0, 150.0, 0.0), Root);
		AddChild(InBuild, TEXT("LeafCompDrop"), TEXT("BasicShapes_cube"), FVector(150.0, -150.0, 0.0), Root);
		AddChild(InBuild, TEXT("LeafCompAdd"), /*ShapeName*/ nullptr, FVector(-150.0, 0.0, 150.0), Root);
		SetChildCastShadow(InBuild, TEXT("BaseValue"), false, Root);
		SetChildSortPriority(InBuild, TEXT("BaseValue"), MatrixBaseSortPriority, Root);
	}
	return MakePrefabFromEntity(InBuild, TEXT("Prefab_MatrixL1"), Root);
}

/** The middle level Prefab_MatrixL2 of the matrix family: one change of every kind, each on the 'Mid*' child Prefab_MatrixL1 reserved for it. */
static UEntityPrefab* BuildMatrixL2Prefab(const FBuild& InBuild, TNotNull<UClass*> InMatrixL1Class)
{
	UEntityPrefab* Prefab = MakeDerivedPrefab(InBuild, InMatrixL1Class, TEXT("Prefab_MatrixL2"));
	if (Prefab == nullptr)
	{
		return nullptr;
	}
	verse::entity* Template = Prefab->GeneratedClass->GetDefaultObject<verse::entity>();
	SetChildOffset(InBuild, TEXT("MidValue"), FVector(0.0, 0.0, 450.0), Template);
	SetChildSortPriority(InBuild, TEXT("MidFlags"), MatrixMidSortPriority, Template);
	RemoveChild(InBuild, TEXT("MidDrop"), Template);
	RemoveChildMesh(InBuild, TEXT("MidCompDrop"), Template);
	AddChildMesh(InBuild, TEXT("MidCompAdd"), TEXT("BasicShapes_cube"), Template);
	// A child of Prefab_MatrixL2's own, so an instance removing MidAdded is removing something no base ever had
	AddChild(InBuild, TEXT("MidAdded"), TEXT("BasicShapes_cone"), FVector(-150.0, 0.0, -150.0), Template);
	FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
	LogTemplateChildren(*Prefab, TEXT("Prefab_MatrixL2"));
	return Prefab;
}

/**
 * The deepest level Prefab_MatrixL3 of the matrix family, which changes nothing of its own: an instance of Prefab_MatrixL3 is the
 * depth-three control. Prefab_MatrixL3 does not bring back MidDrop, the child Prefab_MatrixL2 removed: a derived template holding a child
 * whose name a base template also holds does not survive a recompile of that base (reinstancing matches the two children by name and
 * class and asserts on their different 'Components' arrays).
 */
static UEntityPrefab* BuildMatrixL3Prefab(const FBuild& InBuild, TNotNull<UClass*> InMatrixL2Class)
{
	UEntityPrefab* Prefab = MakeDerivedPrefab(InBuild, InMatrixL2Class, TEXT("Prefab_MatrixL3"));
	if (Prefab != nullptr)
	{
		FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
		LogTemplateChildren(*Prefab, TEXT("Prefab_MatrixL3"));
	}
	return Prefab;
}

/*
 * The material family: what each level does to a material slot and to the parameters of its material. Every truck child (the test truck
 * mesh SM_TestTruck) has its slot Tan hold a wrapper of the test material M_TestTan (GetTestMaterial; the parameters MyScalarParam,
 * MyColorParam and MyTextureParam) with MyScalarParam at MatBaseScalar (0.25), written by the base prefab Prefab_MatBase. A level that
 * replaces the slot's material puts a wrapper of the second test material M_TestSecond there.
 *
 * Prefab_MatBase authors one truck child per edit, each named for the level that acts on it, as the matrix family does: 'Mid*' children and
 * 'TwoLevels' and 'ParamThenSlot' for the derived prefab Prefab_MatDerived, 'Leaf*' children for a placed instance, 'Nest*' children for
 * the prefab Prefab_MatNested, which holds an instance of Prefab_MatBase.
 *
 *   case  prefab             child          who sets what, at which level                         expected resolved value
 *   35    Prefab_MatDerived  MidSlot        Prefab_MatDerived replaces the Tan slot's material     Tan.Material: M_TestSecond     
 *   36    Prefab_MatDerived  MidParams      Prefab_MatDerived sets scalar, color and texture       1.25, (0.25, 0.5, 0.75), WhiteSquareTexture
 *   37    Prefab_MatBase     LeafSlot       the instance replaces the Tan slot's material          Tan.Material: M_TestSecond     
 *   38    Prefab_MatBase     LeafParams     the instance sets scalar, color and texture            2.25, (0.75, 0.5, 0.25), Black
 *   39    Prefab_MatNested   Inner.NestSlot Prefab_MatNested replaces the Tan slot's material      Tan.Material: M_TestSecond     
 *   40    Prefab_MatNested   Inner.NestParams Prefab_MatNested sets scalar, color and texture      3.25, (0.9, 0.4, 0.1), GradientTexture0
 *   41    Prefab_MatDerived  TwoLevels      Prefab_MatDerived sets the scalar to 1.5, the instance 3: 3 (the nearer level wins)
 *   42    Prefab_MatDerived  ParamThenSlot  Prefab_MatDerived sets the scalar to 2.5, the instance replaces the slot: M_TestSecond,
 *                                           and no 2.5 (the parameter was set on the wrapper the instance replaced)
 */

/** The material slot every material case acts on, and the Verse names of the test material's parameters. */
static const FName TanSlotName(TEXT("Tan"));
static const FName ScalarParameterName(TEXT("MyScalarParam"));
static const FName ColorParameterName(TEXT("MyColorParam"));
static const FName TextureParameterName(TEXT("MyTextureParam"));

/**
 * MyScalarParam values of the material family, one per level and case, so a resolved value names the level that set it. MatBaseScalar,
 * which Prefab_MatBase gives every truck's Tan slot, differs from the test material's own default (0.5), so the base is told apart from the
 * material.
 */
static constexpr double MatBaseScalar = 0.25;
static constexpr double MatDerivedScalar = 1.25;
static constexpr double MatInstanceScalar = 2.25;
static constexpr double MatNestedScalar = 3.25;
static constexpr double MatTwoLevelsDerivedScalar = 1.5;
static constexpr double MatTwoLevelsInstanceScalar = 3.0;
static constexpr double MatParamThenSlotScalar = 2.5;

/**
 * The textures the material family sets MyTextureParam to, one per level that sets it, so a resolved texture names the level that set it.
 * None of them is the parameter's default in the test material (DefaultTexture), so a resolved texture also tells an override from the
 * default. Each is an engine texture the engine loads at startup (PackagesToBeFullyLoadedAtStartup in BaseEngine.ini). Why: the gym's map
 * is validated when saved, and the validator reports a texture the asset registry does not list yet as missing; a package loaded at
 * startup is listed even while the registry's first scan runs (a gym built from the command line at editor start).
 */
static const TCHAR* const MatDerivedTexture = TEXT("/Engine/EngineResources/WhiteSquareTexture.WhiteSquareTexture");
static const TCHAR* const MatInstanceTexture = TEXT("/Engine/EngineResources/Black.Black");
static const TCHAR* const MatNestedTexture = TEXT("/Engine/EngineResources/GradientTexture0.GradientTexture0");

/** What the material cases use, loaded once per build (LoadGymMaterials). */
struct FGymMaterials
{
	UClass* TruckMesh = nullptr;
	FTestMaterial Tan;
	const UObject* SecondMaterial = nullptr;

	bool IsComplete() const
	{
		return TruckMesh != nullptr && Tan.Material != nullptr && Tan.WrapperClass != nullptr && SecondMaterial != nullptr;
	}
};

/**
 * The truck mesh class, the test material with its wrapper class (GetTestMaterial), and the second test material. An error when any of them
 * is missing although their plugin holds the tests' content.
 */
static FGymMaterials LoadGymMaterials(const FBuild& InBuild)
{
	FGymMaterials Materials;
	Materials.Tan = GetTestMaterial(InBuild.Test);
	Materials.TruckMesh = FindTruckMeshClass(InBuild.Test);
	Materials.SecondMaterial = LoadObject<UObject>(nullptr, Tests::Content::Assets::SecondMaterialPath);
	if (!Materials.IsComplete())
	{
		InBuild.Error(TEXT("the material cases' mesh class, materials or material classes could not be loaded"));
	}
	return Materials;
}

/** SetScalarParameter on the Tan slot, with an error naming InMesh's owner when it fails. */
static bool SetTanScalar(const FBuild& InBuild, double InValue, verse::mesh_component& InOutMesh)
{
	return SetScalarParameter(TanSlotName, ScalarParameterName, InValue, InOutMesh) || InBuild.Error(FString::Printf(TEXT("the Tan material of '%s' has no scalar parameter '%s'"), *InOutMesh.GetOuter()->GetName(), *ScalarParameterName.ToString()));
}

/**
 * Sets the color parameter InName of the material in the Tan slot of InOutMesh to InValue, the whole color, as the details panel's color row
 * does (UE::VerseAssetsEditor::SetColorParamValue).
 */
static bool SetTanColor(const FBuild& InBuild, FName InName, const FLinearColor& InValue, verse::mesh_component& InOutMesh)
{
	const UE::VerseAssetsEditor::FVerseAssetSlot Slot = FindAssetSlot(InOutMesh, TanSlotName);
	return (Slot.IsValid() && UE::VerseAssetsEditor::SetColorParamValue(Slot, InName, InValue)) || InBuild.Error(FString::Printf(TEXT("the Tan material of '%s' has no color parameter '%s'"), *InOutMesh.GetOuter()->GetName(), *InName.ToString()));
}

/**
 * Sets the texture parameter InName of the material in the Tan slot of InOutMesh to a new texture wrapper of the texture at InTexturePath:
 * the wrapper made as the asset picker makes one (UE::VerseAssetsEditor::NewVerseAsset: its asset set and its properties overridden), the
 * parameter set with the details panel's edit notifications (EditLikeDetailsPanel).
 */
static bool SetTanTexture(const FBuild& InBuild, FName InName, const TCHAR* InTexturePath, verse::mesh_component& InOutMesh)
{
	const UE::VerseAssetsEditor::FVerseAssetSlot Slot = FindAssetSlot(InOutMesh, TanSlotName);
	UObject* Wrapper = Slot.IsValid() ? Slot.GetWrapper() : nullptr;
	const FObjectProperty* Parameter = Wrapper != nullptr ? CastField<FObjectProperty>(FindByVerseName(Wrapper->GetClass(), InName)) : nullptr;
	const UObject* TextureAsset = LoadObject<UObject>(nullptr, InTexturePath);
	if (Parameter == nullptr || !Parameter->PropertyClass->IsChildOf(verse::texture::StaticClass()) || TextureAsset == nullptr)
	{
		return InBuild.Error(FString::Printf(TEXT("the Tan material of '%s' has no texture parameter '%s', or the texture '%s' is not found"), *InOutMesh.GetOuter()->GetName(), *InName.ToString(), InTexturePath));
	}
	UVerseAssetPtr* Texture = UE::VerseAssetsEditor::NewVerseAsset(Wrapper, verse::texture::StaticClass(), FAssetData(TextureAsset));
	EditLikeDetailsPanel({ Parameter }, [Parameter, Wrapper, Texture]() { Parameter->SetObjectPropertyValue_InContainer(Wrapper, Texture); }, *Wrapper);
	return Texture != nullptr;
}

/**
 * Creates a truck child (AddChild) whose Tan slot holds a new wrapper of the test material with MyScalarParam at MatBaseScalar:
 * the base prefab Prefab_MatBase authors every truck this way, so every Tan parameter has a value the base wrote.
 */
static verse::entity* AddTruckChild(const FBuild& InBuild, const TCHAR* InNamePrefix, const FVector& InLocalOffset, const FGymMaterials& InMaterials, TNotNull<verse::entity*> InOutParent)
{
	verse::entity* Child = AddChild(InBuild, InNamePrefix, /*ShapeName*/ nullptr, InLocalOffset, InOutParent);
	verse::mesh_component* Mesh = Child != nullptr ? Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(Child, TSubclassOf<verse::component>(InMaterials.TruckMesh))) : nullptr;
	UObject* Tan = Mesh != nullptr ? ReplaceSlotWrapper(TanSlotName, *InMaterials.Tan.Material, /*bInEnableParameters*/ true, *Mesh) : nullptr;
	if (Tan == nullptr)
	{
		InBuild.Error(FString::Printf(TEXT("could not give '%s' a truck mesh whose Tan slot holds the test material"), InNamePrefix));
		return nullptr;
	}
	return SetTanScalar(InBuild, MatBaseScalar, *Mesh) ? Child : nullptr;
}

/** The truck mesh of the child of InParent named InChildBaseName, when its Tan slot holds a material; null with an error otherwise. */
static verse::mesh_component* FindChildTanMesh(const FBuild& InBuild, TNotNull<verse::entity*> InParent, const TCHAR* InChildBaseName)
{
	verse::mesh_component* Mesh = FindChildMesh(InParent, InChildBaseName);
	if (Mesh == nullptr || UE::EntityMetaData::Tests::CombinationMatrix::SlotWrapper(*Mesh, TanSlotName) == nullptr)
	{
		InBuild.Error(FString::Printf(TEXT("'%s' has no child '%s' with a material in a Tan slot"), *InParent->GetName(), InChildBaseName));
		return nullptr;
	}
	return Mesh;
}

/** Replaces the Tan slot's material of the child of InOutParent named InChildBaseName with the second material (a new wrapper). */
static bool ReplaceChildTanSlot(const FBuild& InBuild, const TCHAR* InChildBaseName, const FGymMaterials& InMaterials, TNotNull<verse::entity*> InOutParent)
{
	verse::mesh_component* Mesh = FindChildMesh(InOutParent, InChildBaseName);
	if (Mesh == nullptr || ReplaceSlotWrapper(TanSlotName, *InMaterials.SecondMaterial, /*bInEnableParameters*/ false, *Mesh) == nullptr)
	{
		return InBuild.Error(FString::Printf(TEXT("'%s' has no child '%s' with a mesh whose Tan slot could be replaced"), *InOutParent->GetName(), InChildBaseName));
	}
	return true;
}

/** Sets MyScalarParam of the Tan slot's material of the child of InOutParent named InChildBaseName to InValue. */
static bool SetChildTanScalar(const FBuild& InBuild, const TCHAR* InChildBaseName, double InValue, TNotNull<verse::entity*> InOutParent)
{
	verse::mesh_component* Mesh = FindChildTanMesh(InBuild, InOutParent, InChildBaseName);
	return Mesh != nullptr && SetTanScalar(InBuild, InValue, *Mesh);
}

/**
 * Sets the three parameters of the Tan slot's material of the child of InOutParent named InChildBaseName: MyScalarParam to InScalar, MyColorParam
 * to InColor, MyTextureParam to the texture at InTexturePath.
 */
static bool SetChildTanParameters(const FBuild& InBuild, const TCHAR* InChildBaseName, double InScalar, const FLinearColor& InColor, const TCHAR* InTexturePath, TNotNull<verse::entity*> InOutParent)
{
	verse::mesh_component* Mesh = FindChildTanMesh(InBuild, InOutParent, InChildBaseName);
	return Mesh != nullptr && SetTanScalar(InBuild, InScalar, *Mesh) && SetTanColor(InBuild, ColorParameterName, InColor, *Mesh) && SetTanTexture(InBuild, TextureParameterName, InTexturePath, *Mesh);
}

UEntityPrefab* MakeTemplatePrefab(const FBuild& InBuild, const TCHAR* InPrefabName, verse::entity*& OutRoot)
{
	UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), InPrefabName, GymPackage(InBuild.Folder, InPrefabName));
	OutRoot = Prefab != nullptr && Prefab->GeneratedClass != nullptr ? Prefab->GeneratedClass->GetDefaultObject<verse::entity>() : nullptr;
	if (OutRoot == nullptr)
	{
		InBuild.Error(FString::Printf(TEXT("could not create the %s prefab asset"), InPrefabName));
		return nullptr;
	}
	UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(OutRoot);
	return Prefab;
}

/**
 * Prefab_MatBase, the base of the material family: eight truck children (AddTruckChild), one per material edit a level derived from it,
 * holding it or placing it makes. Authored on the prefab's template directly, as a prefab made in the editor from nothing is.
 */
static UEntityPrefab* BuildMatBasePrefab(const FBuild& InBuild, const FGymMaterials& InMaterials)
{
	verse::entity* Root = nullptr;
	UEntityPrefab* Prefab = MakeTemplatePrefab(InBuild, TEXT("Prefab_MatBase"), Root);
	if (Prefab == nullptr)
	{
		return nullptr;
	}
	// Reserved for Prefab_MatDerived
	AddTruckChild(InBuild, TEXT("MidSlot"), FVector(400.0, 0.0, 0.0), InMaterials, Root);
	AddTruckChild(InBuild, TEXT("MidParams"), FVector(800.0, 0.0, 0.0), InMaterials, Root);
	AddTruckChild(InBuild, TEXT("TwoLevels"), FVector(1200.0, 0.0, 0.0), InMaterials, Root);
	AddTruckChild(InBuild, TEXT("ParamThenSlot"), FVector(1600.0, 0.0, 0.0), InMaterials, Root);
	// Reserved for the placed instances
	AddTruckChild(InBuild, TEXT("LeafSlot"), FVector(400.0, 400.0, 0.0), InMaterials, Root);
	AddTruckChild(InBuild, TEXT("LeafParams"), FVector(800.0, 400.0, 0.0), InMaterials, Root);
	// Reserved for Prefab_MatNested, through the instance of Prefab_MatBase it holds
	AddTruckChild(InBuild, TEXT("NestSlot"), FVector(400.0, -400.0, 0.0), InMaterials, Root);
	AddTruckChild(InBuild, TEXT("NestParams"), FVector(800.0, -400.0, 0.0), InMaterials, Root);
	// Without the compile the generated class still holds the pre-edit template and instances inherit the old value
	FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
	LogTemplateChildren(*Prefab, TEXT("Prefab_MatBase"));
	return Prefab;
}

/**
 * Prefab_MatDerived, derived from Prefab_MatBase: replaces MidSlot's Tan material with the second material, sets the three parameters of
 * MidParams' Tan material (MatDerivedScalar, a color, MatDerivedTexture), and sets MyScalarParam of TwoLevels (MatTwoLevelsDerivedScalar)
 * and of ParamThenSlot (MatParamThenSlotScalar), which the instances of Case41 and Case42 act on again.
 */
static UEntityPrefab* BuildMatDerivedPrefab(const FBuild& InBuild, TNotNull<UClass*> InMatBaseClass, const FGymMaterials& InMaterials)
{
	UEntityPrefab* Prefab = MakeDerivedPrefab(InBuild, InMatBaseClass, TEXT("Prefab_MatDerived"));
	if (Prefab == nullptr)
	{
		return nullptr;
	}
	// The class default object is the template instances resolve against, so an edit to the prefab is an edit here
	verse::entity* Template = Prefab->GeneratedClass->GetDefaultObject<verse::entity>();
	ReplaceChildTanSlot(InBuild, TEXT("MidSlot"), InMaterials, Template);
	SetChildTanParameters(InBuild, TEXT("MidParams"), MatDerivedScalar, FLinearColor(0.25f, 0.5f, 0.75f), MatDerivedTexture, Template);
	SetChildTanScalar(InBuild, TEXT("TwoLevels"), MatTwoLevelsDerivedScalar, Template);
	SetChildTanScalar(InBuild, TEXT("ParamThenSlot"), MatParamThenSlotScalar, Template);
	FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
	return Prefab;
}

/**
 * Prefab_MatNested, a prefab whose root holds Inner, an instance of Prefab_MatBase, and edits Inner's children: replaces NestSlot's Tan
 * material with the second material and sets the three parameters of NestParams' Tan material (MatNestedScalar, a color,
 * MatNestedTexture). An instance of Prefab_MatNested then reads those values through the nested instance: from Prefab_MatNested's level,
 * over Prefab_MatBase's.
 */
static UEntityPrefab* BuildMatNestedPrefab(const FBuild& InBuild, TNotNull<UClass*> InMatBaseClass, const FGymMaterials& InMaterials)
{
	verse::entity* Root = nullptr;
	UEntityPrefab* Prefab = MakeTemplatePrefab(InBuild, TEXT("Prefab_MatNested"), Root);
	if (Prefab == nullptr)
	{
		return nullptr;
	}
	verse::entity* Inner = UE::SceneGraphAPI::CreateEntity(Root, InMatBaseClass, FName(TEXT("Inner")));
	if (Inner == nullptr)
	{
		InBuild.Error(TEXT("could not place a Prefab_MatBase instance inside Prefab_MatNested"));
		return nullptr;
	}
	ReplaceChildTanSlot(InBuild, TEXT("NestSlot"), InMaterials, Inner);
	SetChildTanParameters(InBuild, TEXT("NestParams"), MatNestedScalar, FLinearColor(0.9f, 0.4f, 0.1f), MatNestedTexture, Inner);
	FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
	return Prefab;
}

/**
 * Prefab_LateChild, a prefab whose root has one child Cube, built for Case43: once the map and every prefab are saved,
 * AddLateChildAfterMapSave adds a child AddedAfterMapSave to the prefab's template and saves only the prefab. Case43_UnsavedPrefabChild,
 * the map's instance of Prefab_LateChild, then has a child no package of the map saves: loading creates the child from the prefab.
 */
static UEntityPrefab* BuildLateChildPrefab(const FBuild& InBuild)
{
	verse::entity* Root = nullptr;
	UEntityPrefab* Prefab = MakeTemplatePrefab(InBuild, TEXT("Prefab_LateChild"), Root);
	if (Prefab == nullptr || AddChild(InBuild, TEXT("Cube"), TEXT("BasicShapes_cube"), FVector(100.0, 0.0, 0.0), Root) == nullptr)
	{
		return nullptr;
	}
	FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
	return Prefab;
}

/**
 * Makes Case43 once the map and every prefab are saved (and the editor world is a blank map, so the open map is not edited by the
 * prefab's recompile): adds a child AddedAfterMapSave to Prefab_LateChild's template and saves only Prefab_LateChild. The map's instance
 * Case43_UnsavedPrefabChild then gets the child when loaded, although no package of the map saves it.
 */
static bool AddLateChildAfterMapSave(const FBuild& InBuild, UEntityPrefab& InOutLateChild)
{
	verse::entity* Template = InOutLateChild.GeneratedClass != nullptr ? InOutLateChild.GeneratedClass->GetDefaultObject<verse::entity>() : nullptr;
	if (Template == nullptr || AddChild(InBuild, TEXT("AddedAfterMapSave"), TEXT("BasicShapes_sphere"), FVector(0.0, 100.0, 0.0), Template) == nullptr)
	{
		return InBuild.Error(TEXT("could not add the child AddedAfterMapSave to Prefab_LateChild's template"));
	}
	FKismetEditorUtilities::CompileBlueprint(&InOutLateChild, EBlueprintCompileOptions::SkipSave);
	LogTemplateChildren(InOutLateChild, TEXT("Prefab_LateChild"));
	return UE::EntityMetaData::Tests::Utils::SavePrefab(InOutLateChild, /*bInCompile*/ false) || InBuild.Error(TEXT("Prefab_LateChild could not be saved after its child was added"));
}

verse::entity* PlaceInstance(TNotNull<UClass*> InPrefabClass, const TCHAR* InNamePrefix, double InXOffset, TNotNull<verse::entity*> InOutLevelRoot)
{
	UClass* PrefabClass = InPrefabClass;
	return UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(InOutLevelRoot, TSubclassOf<verse::entity>(PrefabClass)).SetEntityName(FName(InNamePrefix)).SetInitialTransform(FTransform(FVector(InXOffset, 0.0, 0.0))));
}

/** One combination the metadata has to represent, applied to a freshly placed instance (see GymCases). InMaterials: what the material cases use. */
static void ApplyCase(const FBuild& InBuild, int32 InCaseNumber, const FGymMaterials& InMaterials, TNotNull<verse::entity*> InOutInstance)
{
	auto MoveChild = [&](const TCHAR* Name, const FVector& Offset)
	{
		if (verse::entity* Child = FindChild(InOutInstance, Name))
		{
			if (verse::transform_component* Transform = UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Child))
			{
				Transform->SetLocalFTransform(FTransform(Offset));
			}
		}
	};
	switch (InCaseNumber)
	{
	case 2:
		MoveChild(TEXT("Cube"), FVector(300.0, 0.0, 0.0));
		break;
	case 3:
		// At depth two under the instance root
		if (verse::entity* Cube = FindChild(InOutInstance, TEXT("Cube")))
		{
			if (verse::entity* Cone = FindChild(Cube, TEXT("Cone")))
			{
				if (verse::transform_component* Transform = UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Cone))
				{
					Transform->SetLocalFTransform(FTransform(FVector(0.0, 0.0, 250.0)));
				}
			}
		}
		break;
	case 4:
		if (verse::mesh_component* Mesh = FindChildMesh(InOutInstance, TEXT("Sphere")))
		{
			Mesh->SetCastShadow(false);
			Mesh->SetCustomDepthStencilValue(7);
		}
		break;
	case 5:
		if (verse::entity* Sphere = FindChild(InOutInstance, TEXT("Sphere")))
		{
			DestroyChild(InOutInstance, Sphere);
		}
		break;
	case 6:
		// Cube owns Cone, so this removes a subtree rather than a leaf
		if (verse::entity* Cube = FindChild(InOutInstance, TEXT("Cube")))
		{
			DestroyChild(InOutInstance, Cube);
		}
		break;
	case 7:
		if (verse::entity* Cylinder = FindChild(InOutInstance, TEXT("Cylinder")))
		{
			if (verse::component* Mesh = FindComponentOfClass(Cylinder, verse::mesh_component::StaticClass()))
			{
				UE::SceneGraphAPI::DestroyComponent(Cylinder, Mesh);
			}
		}
		break;
	case 8:
		// An entity the template does not have, so it has no base and carries complete values
		AddChild(InBuild, TEXT("AddedChild"), TEXT("BasicShapes_cone"), FVector(0.0, -150.0, 0.0), InOutInstance);
		break;
	case 9:
		// The root has only a transform component, so a mesh here is a component the template lacks
		if (UClass* ShapeClass = LoadShapeComponentClass(InBuild, TEXT("BasicShapes_cube")))
		{
			UE::SceneGraphAPI::CreateComponent(InOutInstance, ShapeClass);
		}
		break;
	case 10:
		// Swapping a mesh replaces the component's class, which is why it reads as remove plus add
		if (verse::entity* Cylinder = FindChild(InOutInstance, TEXT("Cylinder")))
		{
			if (verse::component* Mesh = FindComponentOfClass(Cylinder, verse::mesh_component::StaticClass()))
			{
				UE::SceneGraphAPI::DestroyComponent(Cylinder, Mesh);
			}
			if (UClass* ShapeClass = LoadShapeComponentClass(InBuild, TEXT("BasicShapes_sphere")))
			{
				UE::SceneGraphAPI::CreateComponent(Cylinder, ShapeClass);
			}
		}
		break;
	case 12:
		// Prefab_Derived already moved Cylinder: an override on top of an override
		MoveChild(TEXT("Cylinder"), FVector(0.0, 0.0, 400.0));
		break;
	case 13:
		// Prefab_Derived left Cube alone: the value overridden here was set two levels away, by Prefab_Base
		MoveChild(TEXT("Cube"), FVector(400.0, 0.0, 0.0));
		break;
	case 15:
		// One field of the visualization fragment, on a child whose counterpart template entity holds another field of it away from its default
		if (verse::mesh_component* Mesh = FindChildMesh(InOutInstance, TEXT("FlaggedCube")))
		{
			Mesh->SetTranslucencySortPriority(7);
		}
		break;
	case 18:
		// A removal of AddedByDerived, which the instance's prefab Prefab_ChainDerived added, and an addition of the instance's own
		if (verse::entity* AddedByDerived = FindChild(InOutInstance, TEXT("AddedByDerived")))
		{
			DestroyChild(InOutInstance, AddedByDerived);
		}
		AddChild(InBuild, TEXT("AddedByInstance"), TEXT("BasicShapes_cylinder"), FVector(0.0, 150.0, 0.0), InOutInstance);
		break;
	case 21:
		// A fragment with a single property: what the instance writes names the only field there is
		SetChildOffset(InBuild, TEXT("LeafValue"), FVector(450.0, 0.0, 0.0), InOutInstance);
		break;
	case 22:
		// One field of the twenty-property mesh visualization fragment: every other field is folded back from the template
		SetChildSortPriority(InBuild, TEXT("LeafFlags"), MatrixLeafSortPriority, InOutInstance);
		break;
	case 23:
		// A child no template has: no base, whole values
		AddChild(InBuild, TEXT("LeafAdded"), TEXT("BasicShapes_cone"), FVector(0.0, -150.0, 150.0), InOutInstance);
		break;
	case 24:
		RemoveChild(InBuild, TEXT("LeafDrop"), InOutInstance);
		break;
	case 25:
		// 'LeafCompAdd' has no mesh in the template: a component the template does not have
		AddChildMesh(InBuild, TEXT("LeafCompAdd"), TEXT("BasicShapes_cube"), InOutInstance);
		break;
	case 26:
		RemoveChildMesh(InBuild, TEXT("LeafCompDrop"), InOutInstance);
		break;
	case 28:
		// The same edit as case 21, one level deeper
		SetChildOffset(InBuild, TEXT("LeafValue"), FVector(0.0, 450.0, 0.0), InOutInstance);
		break;
	case 29:
		// Prefab_MatrixL2 already moved 'MidValue': an override on top of an override, distinct from both values
		SetChildOffset(InBuild, TEXT("MidValue"), FVector(0.0, 0.0, 750.0), InOutInstance);
		break;
	case 30:
		// Prefab_MatrixL2 wrote MidFlags' sort priority and the instance writes the field once more: two partial payloads folded in order
		SetChildSortPriority(InBuild, TEXT("MidFlags"), MatrixLeafSortPriority, InOutInstance);
		break;
	case 31:
		// 'MidAdded' exists only because Prefab_MatrixL2 added it
		RemoveChild(InBuild, TEXT("MidAdded"), InOutInstance);
		break;
	case 32:
		// Prefab_MatrixL2 gave 'MidCompAdd' its mesh: no parent level has one to fall back on
		RemoveChildMesh(InBuild, TEXT("MidCompAdd"), InOutInstance);
		break;
	case 34:
		// The removal case 24 makes, two levels deeper
		RemoveChild(InBuild, TEXT("LeafDrop"), InOutInstance);
		break;
	case 37:
		// The instance replaces LeafSlot's Tan material with the second material: resolved from the instance, Prefab_MatBase's test material
		// stays in Prefab_MatBase's level
		ReplaceChildTanSlot(InBuild, TEXT("LeafSlot"), InMaterials, InOutInstance);
		break;
	case 38:
		// The instance sets the three parameters of LeafParams' Tan material: MyScalarParam MatInstanceScalar (2.25), MyColorParam
		// (0.75, 0.5, 0.25), MyTextureParam MatInstanceTexture (Black), each resolved from the instance
		SetChildTanParameters(InBuild, TEXT("LeafParams"), MatInstanceScalar, FLinearColor(0.75f, 0.5f, 0.25f), MatInstanceTexture, InOutInstance);
		break;
	case 41:
		// One parameter set at two levels: Prefab_MatDerived set TwoLevels' MyScalarParam to MatTwoLevelsDerivedScalar (1.5), the instance
		// sets it to MatTwoLevelsInstanceScalar (3), which resolves (the nearer level wins)
		SetChildTanScalar(InBuild, TEXT("TwoLevels"), MatTwoLevelsInstanceScalar, InOutInstance);
		break;
	case 42:
		// A parameter set on a slot a nearer level replaces: Prefab_MatDerived set ParamThenSlot's MyScalarParam to MatParamThenSlotScalar
		// (2.5), the instance replaces the slot's material with the second material. Composed: the second material, and no 2.5 (the parameter
		// was set on the wrapper the instance replaced)
		ReplaceChildTanSlot(InBuild, TEXT("ParamThenSlot"), InMaterials, InOutInstance);
		break;
	default:
		// Cases 1, 11, 14, 16, 17, 19, 20, 27, 33: nothing, everything resolves from the prefabs the instance inherits from (a test edits
		// case 19's prefab afterwards). Cases 35, 36, 39, 40: nothing, the values come from the material family's prefab levels (Case35
		// and Case36 from Prefab_MatDerived, Case39 and Case40 from Prefab_MatNested). Case43: nothing here, the case is made after the
		// map is saved (AddLateChildAfterMapSave)
		break;
	}
}

/** Which prefab a case places an instance of. */
enum class EGymPrefab : uint8
{
	Base,
	Derived,
	Nested,
	Flagged,
	ChainDerived,
	ChainReAdd,
	MatrixL1,
	MatrixL2,
	MatrixL3,
	MatBase,
	MatDerived,
	MatNested,
	LateChild,
	Count,
};

/** Whether InPrefab is one of the material family's, which MakeGym builds only with their plugins (HasGymMaterialCasePlugins). */
static bool IsMaterialFamily(EGymPrefab InPrefab)
{
	return InPrefab == EGymPrefab::MatBase || InPrefab == EGymPrefab::MatDerived || InPrefab == EGymPrefab::MatNested;
}

/** One row of the instance matrix; its index plus one is the case number ApplyCase switches on. */
struct FGymCase
{
	const TCHAR* Name;
	EGymPrefab Prefab;
};

static const FGymCase GymCases[] = {
	{ TEXT("Case01_Untouched"),        EGymPrefab::Base },
	{ TEXT("Case02_MoveChild"),        EGymPrefab::Base },
	{ TEXT("Case03_MoveGrandchild"),   EGymPrefab::Base },
	{ TEXT("Case04_ChildFlags"),       EGymPrefab::Base },
	{ TEXT("Case05_RemoveEntity"),     EGymPrefab::Base },
	{ TEXT("Case06_RemoveSubtree"),    EGymPrefab::Base },
	{ TEXT("Case07_RemoveComponent"),  EGymPrefab::Base },
	{ TEXT("Case08_AddEntity"),        EGymPrefab::Base },
	{ TEXT("Case09_AddComponent"),     EGymPrefab::Base },
	{ TEXT("Case10_ReplaceMesh"),      EGymPrefab::Base },
	{ TEXT("Case11_DerivedUntouched"), EGymPrefab::Derived },
	{ TEXT("Case12_DerivedRechange"),  EGymPrefab::Derived },
	{ TEXT("Case13_DerivedBaseValue"), EGymPrefab::Derived },
	{ TEXT("Case14_NestedUntouched"),  EGymPrefab::Nested },
	{ TEXT("Case15_FlaggedPartial"),   EGymPrefab::Flagged },
	{ TEXT("Case16_FlaggedUntouched"), EGymPrefab::Flagged },
	{ TEXT("Case17_ChainUntouched"),   EGymPrefab::ChainDerived },
	{ TEXT("Case18_ChainRemoveAdd"),   EGymPrefab::ChainDerived },
	{ TEXT("Case19_ChainReAdd"),       EGymPrefab::ChainReAdd },
	{ TEXT("Case20_L1Untouched"),      EGymPrefab::MatrixL1 },
	{ TEXT("Case21_L1LeafValue"),      EGymPrefab::MatrixL1 },
	{ TEXT("Case22_L1LeafFlags"),      EGymPrefab::MatrixL1 },
	{ TEXT("Case23_L1AddChild"),       EGymPrefab::MatrixL1 },
	{ TEXT("Case24_L1DropChild"),      EGymPrefab::MatrixL1 },
	{ TEXT("Case25_L1AddComponent"),   EGymPrefab::MatrixL1 },
	{ TEXT("Case26_L1DropComponent"),  EGymPrefab::MatrixL1 },
	{ TEXT("Case27_L2Untouched"),      EGymPrefab::MatrixL2 },
	{ TEXT("Case28_L2LeafValue"),      EGymPrefab::MatrixL2 },
	{ TEXT("Case29_L2MidValue"),       EGymPrefab::MatrixL2 },
	{ TEXT("Case30_L2MidFlags"),       EGymPrefab::MatrixL2 },
	{ TEXT("Case31_L2DropMidChild"),   EGymPrefab::MatrixL2 },
	{ TEXT("Case32_L2DropMidComp"),    EGymPrefab::MatrixL2 },
	{ TEXT("Case33_L3Untouched"),      EGymPrefab::MatrixL3 },
	{ TEXT("Case34_L3DropChild"),      EGymPrefab::MatrixL3 },
	{ TEXT("Case35_MatDerivedSlot"),   EGymPrefab::MatDerived },
	{ TEXT("Case36_MatDerivedParams"), EGymPrefab::MatDerived },
	{ TEXT("Case37_MatInstanceSlot"),  EGymPrefab::MatBase },
	{ TEXT("Case38_MatInstanceParams"), EGymPrefab::MatBase },
	{ TEXT("Case39_MatNestedSlot"),    EGymPrefab::MatNested },
	{ TEXT("Case40_MatNestedParams"),  EGymPrefab::MatNested },
	{ TEXT("Case41_MatParamTwoLevels"), EGymPrefab::MatDerived },
	{ TEXT("Case42_MatParamUnderReplacedSlot"), EGymPrefab::MatDerived },
	{ TEXT("Case43_UnsavedPrefabChild"), EGymPrefab::LateChild },
};

/**
 * The cases of the inline map (GymInlineMapName): what only an entity saved inside the map package has. The instances keep their owned
 * entities in the map package (no package of their own), so a removed child is listed in the instance's record (RemovedEntities) instead
 * of a removal placeholder package. CaseNumber: the main map's case whose edit the instance gets (ApplyCase), 0 for none.
 */
struct FGymInlineCase
{
	const TCHAR* Name;
	EGymPrefab Prefab;
	int32 CaseNumber;
};

static const FGymInlineCase GymInlineCases[] = {
	{ TEXT("Inline01_MoveChild"),      EGymPrefab::Base,   2 },
	{ TEXT("Inline02_AddChild"),       EGymPrefab::Base,   8 },
	{ TEXT("Inline03_RemoveChild"),    EGymPrefab::Base,   5 },
	{ TEXT("Inline04_NestedInstance"), EGymPrefab::Nested, 0 },
};

/** The entity of the inline map authored in the map itself (no prefab), with an inline child. */
static const TCHAR* const GymInlineAuthoredName = TEXT("Inline05_AuthoredEntity");

/**
 * Builds and saves the inline map (GymInlineMapName) from the gym's saved prefabs: GymInlineCases, each an instance whose owned entities
 * stay in the map package, and GymInlineAuthoredName, an entity created in the map with a child. The level root saves its entities in
 * the map package too. False, with an error, when it fails.
 */
static bool BuildInlineMap(const FBuild& InBuild, UEntityPrefab* const* InPrefabs)
{
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	if (World == nullptr)
	{
		return InBuild.Error(TEXT("could not create a blank map for the inline map"));
	}
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(LevelRoot, false);
	verse::entity* Authored = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot).SetEntityName(FName(GymInlineAuthoredName)).SetInitialTransform(FTransform(FVector(-500.0, 0.0, 0.0))));
	UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Authored);
	AddChild(InBuild, TEXT("InlineChild"), TEXT("BasicShapes_cube"), FVector(0.0, 0.0, 100.0), Authored);
	double X = 0.0;
	for (const FGymInlineCase& InlineCase : GymInlineCases)
	{
		UEntityPrefab* Prefab = InPrefabs[int32(InlineCase.Prefab)];
		verse::entity* Instance = Prefab != nullptr ? PlaceInstance(Prefab->GeneratedClass.Get(), InlineCase.Name, X, LevelRoot) : nullptr;
		if (Instance == nullptr)
		{
			return InBuild.Error(FString::Printf(TEXT("could not place '%s'"), InlineCase.Name));
		}
		// An instance of a prefab whose template saves its children in packages of their own inherits that flag: turned off here
		UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(Instance, false);
		if (InlineCase.CaseNumber != 0)
		{
			ApplyCase(InBuild, InlineCase.CaseNumber, FGymMaterials(), Instance);
		}
		X += 500.0;
	}
	if (InBuild.bFailed)
	{
		return false;
	}
	if (!UEditorLoadingAndSavingUtils::SaveMap(World, GymPackage(InBuild.Folder, GymInlineMapName)))
	{
		return InBuild.Error(TEXT("the inline map could not be saved"));
	}
	// The map's other dirty packages (its level entity actor's, when the level saves actors in packages of their own)
	if (!UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ InBuild.Folder }, /*bSaveMapPackages*/ true))
	{
		return InBuild.Error(TEXT("the packages of the inline map could not be saved"));
	}
	return true;
}

} // namespace Tests::Content::Gym

bool Tests::Content::MakeGym(FAutomationTestBase& InTest, const FString& InFolder)
{
	using namespace Gym;
	const FBuild Build
	{
		.Test = InTest,
		.Folder = InFolder,
	};

	// What the material cases use, first: a missing asset fails the build before any gym prefab exists
	const bool bMaterialCases = HasGymMaterialCasePlugins();
	FGymMaterials Materials;
	if (bMaterialCases)
	{
		Materials = LoadGymMaterials(Build);
		if (Build.bFailed)
		{
			return false;
		}
	}
	else
	{
		InTest.AddInfo(TEXT("Gym: the VerseContent plugin is not enabled in this project or holds no entity metadata test content: the material cases (Case35 to Case42) are not built."));
	}

	// A blank map, so the gym contains only what is built here (the authoring roots are replaced by instances of their prefabs), saved
	// under its name before any of its entities is set to save its owned entities in packages of their own: the packages of a never-saved
	// map's entities are named under the unsaved map's /Temp name, and saving the map under its name re-packages only the level root's own
	// entities (entity::PostRenameFromRoot is not recursive), so a deeper owner's packages would stay under /Temp and loading would lose them
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	if (World == nullptr)
	{
		return Build.Error(TEXT("could not create a blank map"));
	}
	if (!UEditorLoadingAndSavingUtils::SaveMap(World, GymPackage(InFolder, GymMapName)))
	{
		return Build.Error(TEXT("the map could not be saved under its name"));
	}
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	UEntityPrefab* Prefabs[int32(EGymPrefab::Count)] = {};
	UEntityPrefab* Base = BuildBasePrefab(Build, *LevelRoot);
	UClass* BaseClass = Base != nullptr ? Base->GeneratedClass.Get() : nullptr;
	if (BaseClass == nullptr)
	{
		return Build.Error(TEXT("Prefab_Base has no generated class"));
	}
	Prefabs[int32(EGymPrefab::Base)] = Base;
	Prefabs[int32(EGymPrefab::Derived)] = BuildDerivedPrefab(Build, BaseClass);
	Prefabs[int32(EGymPrefab::Nested)] = BuildNestedPrefab(Build, BaseClass, *LevelRoot);
	Prefabs[int32(EGymPrefab::Flagged)] = BuildFlaggedBasePrefab(Build, *LevelRoot);
	UEntityPrefab* ChainBase = BuildChainBasePrefab(Build, *LevelRoot);
	UEntityPrefab* ChainDerived = ChainBase != nullptr ? BuildChainDerivedPrefab(Build, ChainBase->GeneratedClass.Get()) : nullptr;
	Prefabs[int32(EGymPrefab::ChainDerived)] = ChainDerived;
	Prefabs[int32(EGymPrefab::ChainReAdd)] = ChainDerived != nullptr ? BuildChainReAddPrefab(Build, ChainDerived->GeneratedClass.Get()) : nullptr;
	UEntityPrefab* MatrixL1 = BuildMatrixL1Prefab(Build, *LevelRoot);
	Prefabs[int32(EGymPrefab::MatrixL1)] = MatrixL1;
	UEntityPrefab* MatrixL2 = MatrixL1 != nullptr ? BuildMatrixL2Prefab(Build, MatrixL1->GeneratedClass.Get()) : nullptr;
	Prefabs[int32(EGymPrefab::MatrixL2)] = MatrixL2;
	Prefabs[int32(EGymPrefab::MatrixL3)] = MatrixL2 != nullptr ? BuildMatrixL3Prefab(Build, MatrixL2->GeneratedClass.Get()) : nullptr;
	if (bMaterialCases)
	{
		UEntityPrefab* MatBase = BuildMatBasePrefab(Build, Materials);
		UClass* MatBaseClass = MatBase != nullptr ? MatBase->GeneratedClass.Get() : nullptr;
		Prefabs[int32(EGymPrefab::MatBase)] = MatBase;
		Prefabs[int32(EGymPrefab::MatDerived)] = MatBaseClass != nullptr ? BuildMatDerivedPrefab(Build, MatBaseClass, Materials) : nullptr;
		Prefabs[int32(EGymPrefab::MatNested)] = MatBaseClass != nullptr ? BuildMatNestedPrefab(Build, MatBaseClass, Materials) : nullptr;
	}
	UEntityPrefab* LateChild = BuildLateChildPrefab(Build);
	Prefabs[int32(EGymPrefab::LateChild)] = LateChild;
	if (Build.bFailed)
	{
		return false;
	}

	// One file per entity: every owner saves its owned entities in packages of their own, as the editor saves them when an owner is set to
	// save its owned entities as external files (UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles, the editor's "save owned entities as
	// external files"). Entity.OneFilePerEntityEnabled and Entity.OneFilePerPrefabEntityEnabled only offer that choice: an entity is saved in
	// a package of its own only when its owner has the flag (UBaseEntity::GetSaveOwnedEntitiesAsExternalFiles), so the gym sets it itself:
	//   - the prefabs' template entities (Entity.OneFilePerPrefabEntityEnabled), set on each template root, then the prefab compiled;
	//   - the map's level root, set now, so its children so far (the authoring roots replaced by instances of their prefabs) get their
	//     packages too;
	//   - each placed instance, before its case edits it.
	// @todo_sg_metadata Prefab_Nested and Prefab_MatNested keep their template entity Inner (a nested prefab instance) in the prefab's own
	// package: with Inner in a package of its own, recompiling the base prefab later in the same session ends in a critical error (the
	// reinstanced Inner keeps RF_HasExternalPackage without its external package); switch it on once a standalone repro says how
	if (UE::EntityPackage::IsOneFilePerPrefabEntityEnabled())
	{
		// Each base before the prefabs deriving from it
		const UEntityPrefab* const Nested[] = { Prefabs[int32(EGymPrefab::Nested)], Prefabs[int32(EGymPrefab::MatNested)] };
		TArray<UEntityPrefab*> Templates = { ChainBase };
		Templates.Append(Prefabs, int32(EGymPrefab::Count));
		for (UEntityPrefab* Prefab : Templates)
		{
			if (Prefab == nullptr || Prefab == Nested[0] || Prefab == Nested[1])
			{
				continue;
			}
			if (verse::entity* Template = Prefab->GeneratedClass != nullptr ? Prefab->GeneratedClass->GetDefaultObject<verse::entity>() : nullptr)
			{
				UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(Template, true);
				FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
			}
		}
	}
	const bool bOneFilePerEntity = UE::EntityPackage::IsOneFilePerEntityEnabled();
	if (bOneFilePerEntity)
	{
		UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(LevelRoot, true);
	}

	// One instance per case. A material case without its plugins is not placed; the cases after it keep their place along X.
	double X = 0.0;
	for (int32 Case = 1; Case <= UE_ARRAY_COUNT(GymCases); ++Case)
	{
		const FGymCase& GymCase = GymCases[Case - 1];
		if (!bMaterialCases && IsMaterialFamily(GymCase.Prefab))
		{
			X += 500.0;
			continue;
		}
		UEntityPrefab* Prefab = Prefabs[int32(GymCase.Prefab)];
		verse::entity* Instance = Prefab != nullptr ? PlaceInstance(Prefab->GeneratedClass.Get(), GymCase.Name, X, LevelRoot) : nullptr;
		if (Instance == nullptr)
		{
			return Build.Error(FString::Printf(TEXT("could not place '%s'"), GymCase.Name));
		}
		if (bOneFilePerEntity)
		{
			UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(Instance, true);
		}
		ApplyCase(Build, Case, Materials, Instance);
		X += 500.0;
	}
	if (Build.bFailed)
	{
		return false;
	}

	// The map again, with its instances, so the prefabs' outward references resolve to a package that exists; then the prefabs, each base
	// before the prefabs deriving from it
	if (!UEditorLoadingAndSavingUtils::SaveMap(World, GymPackage(InFolder, GymMapName)))
	{
		return Build.Error(TEXT("the map could not be saved"));
	}
	TArray<UEntityPrefab*> SaveOrder = { Base, Prefabs[int32(EGymPrefab::Derived)], Prefabs[int32(EGymPrefab::Nested)], Prefabs[int32(EGymPrefab::Flagged)], ChainBase, ChainDerived, Prefabs[int32(EGymPrefab::ChainReAdd)], MatrixL1, MatrixL2, Prefabs[int32(EGymPrefab::MatrixL3)] };
	if (bMaterialCases)
	{
		SaveOrder.Append({ Prefabs[int32(EGymPrefab::MatBase)], Prefabs[int32(EGymPrefab::MatDerived)], Prefabs[int32(EGymPrefab::MatNested)] });
	}
	SaveOrder.Add(LateChild);
	for (UEntityPrefab* Prefab : SaveOrder)
	{
		if (Prefab == nullptr || !UE::EntityMetaData::Tests::Utils::SavePrefab(*Prefab))
		{
			return false;
		}
	}
	// The entity packages (one file per entity) of the map and of the prefabs, written after the packages that own them
	if (!UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ InFolder }, /*bSaveMapPackages*/ true))
	{
		return Build.Error(TEXT("the entity packages of the map and the prefabs could not be saved"));
	}

	// The inline map, from the saved prefabs
	if (!BuildInlineMap(Build, Prefabs))
	{
		return false;
	}
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);

	// Last, so that no package of the map saves the child Prefab_LateChild gains (Case43)
	if (!AddLateChildAfterMapSave(Build, *LateChild))
	{
		return false;
	}
	// The package of the child Prefab_LateChild gained, when its template saves its children in packages of their own
	if (!UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ InFolder }, /*bSaveMapPackages*/ false))
	{
		return Build.Error(TEXT("the entity package of Prefab_LateChild's new child could not be saved"));
	}
	UE_LOGF(LogTemp, Display, "[Gym] built in '%ls'%ls%ls", *InFolder, bMaterialCases ? TEXT("") : TEXT(" (without the material cases)"), bOneFilePerEntity ? TEXT(", one file per entity") : TEXT(", without one file per entity"));
	return true;
}

bool Tests::Content::PrepareGym(FAutomationTestBase& InTest, const FString& InFolder, FString& OutMapFilename, FString* OutInlineMapFilename)
{
	OutMapFilename.Reset();
	UE::EntityMetaData::Tests::Utils::ExpectTemplateEntityImportErrors(InTest);
	UE::EntityMetaData::Tests::Utils::ExpectGymBuildWarnings(InTest);
	if (!IPluginManager::Get().FindEnabledPlugin(TEXT("VerseEngineAssets")).IsValid())
	{
		InTest.AddInfo(TEXT("The VerseEngineAssets plugin, whose shapes the gym uses, is not enabled in this project: nothing to check."));
		return false;
	}
	if (!MakeGym(InTest, InFolder))
	{
		return false;
	}
	OutMapFilename = FPackageName::LongPackageNameToFilename(GymPackage(InFolder, GymMapName), FPackageName::GetMapPackageExtension());
	if (OutInlineMapFilename != nullptr)
	{
		*OutInlineMapFilename = FPackageName::LongPackageNameToFilename(GymPackage(InFolder, GymInlineMapName), FPackageName::GetMapPackageExtension());
	}
	return true;
}

} // namespace UE::EntityMetaData

/**
 * The test material M_TestTan, a submitted asset the tests build on (Content::Assets::TestMaterialPath): its parameters and their defaults
 * are what the tests expect. A scalar MyScalarParam (default 0.5), a vector MyColorParam (default (0, 0, 0, 0): its alpha 0 is what
 * KEB_VerseColorReachesMIDOpaque observes) and a texture MyTextureParam (default the engine's DefaultTexture), no other parameter; and its
 * Verse wrapper class has one field per parameter. Where the VerseContent plugin is not enabled or holds no test content, an info says it
 * is not checked.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataTestMaterialTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".TestContent.TestMaterialParameters", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataTestMaterialTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests;
	if (!Utils::IsTestPluginEnabled(*this, Utils::TestContentPlugin, TEXT("the test material M_TestTan")))
	{
		return true;
	}
	const Content::FTestMaterial TestMaterial = Content::GetTestMaterial(*this);
	if (TestMaterial.Material == nullptr || TestMaterial.WrapperClass == nullptr)
	{
		return false;
	}
	const UMaterial& Material = *TestMaterial.Material;
	auto ParameterNames = [](const TArray<FMaterialParameterInfo>& InInfos)
	{
		TArray<FString> Names;
		for (const FMaterialParameterInfo& Info : InInfos)
		{
			Names.Add(Info.Name.ToString());
		}
		Names.Sort();
		return FString::Join(Names, TEXT(", "));
	};
	TArray<FMaterialParameterInfo> Infos;
	TArray<FGuid> Ids;
	Material.GetAllScalarParameterInfo(Infos, Ids);
	TestEqual(TEXT("The scalar parameters"), ParameterNames(Infos), FString(TEXT("MyScalarParam")));
	Material.GetAllVectorParameterInfo(Infos, Ids);
	TestEqual(TEXT("The vector parameters"), ParameterNames(Infos), FString(TEXT("MyColorParam")));
	Material.GetAllTextureParameterInfo(Infos, Ids);
	TestEqual(TEXT("The texture parameters"), ParameterNames(Infos), FString(TEXT("MyTextureParam")));

	float Scalar = 0.f;
	if (TestTrue(TEXT("MyScalarParam has a default"), Material.GetScalarParameterDefaultValue(FHashedMaterialParameterInfo(TEXT("MyScalarParam")), Scalar)))
	{
		TestEqual(TEXT("MyScalarParam's default"), Scalar, 0.5f);
	}
	FLinearColor Color(1.f, 1.f, 1.f, 1.f);
	if (TestTrue(TEXT("MyColorParam has a default"), Material.GetVectorParameterDefaultValue(FHashedMaterialParameterInfo(TEXT("MyColorParam")), Color)))
	{
		TestEqual(TEXT("MyColorParam's default"), Color, FLinearColor(0.f, 0.f, 0.f, 0.f));
		TestEqual(TEXT("MyColorParam's default alpha is 0"), Color.A, 0.f);
	}
	UTexture* Texture = nullptr;
	if (TestTrue(TEXT("MyTextureParam has a default"), Material.GetTextureParameterDefaultValue(FHashedMaterialParameterInfo(TEXT("MyTextureParam")), Texture)))
	{
		TestEqual(TEXT("MyTextureParam's default"), GetPathNameSafe(Texture), FString(TEXT("/Engine/EngineResources/DefaultTexture.DefaultTexture")));
	}

	for (const TCHAR* Field : { TEXT("MyScalarParam"), TEXT("MyColorParam"), TEXT("MyTextureParam") })
	{
		TestNotNull(*FString::Printf(TEXT("The wrapper class has the field %s"), Field), Utils::FindByVerseName(TestMaterial.WrapperClass, FName(Field)));
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
