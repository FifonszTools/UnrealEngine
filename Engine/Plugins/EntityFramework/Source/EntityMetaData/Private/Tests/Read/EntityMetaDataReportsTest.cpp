// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Editor.h"
#include "Engine/World.h"
#include "EntityClassMetaData.h"
#include "Compose/EntityMetaDataComposePrivate.h"
#include "Read/EntityMetaDataInheritanceLevelsReport.h"
#include "Read/EntityMetaDataNodeReaders.h"
#include "Read/EntityMetaDataResolvedEntityTree.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "Read/EntityMetaDataReaders.h"
#include "MetaData/Read/TransformComponentMetaData.h"
#include "EntityMetaDataStore.h"
#include "EntityPrefab.h"
#include "EntityWorldMetaData.h"
#include "FileHelpers.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "LevelEntity.h"
#include "MetaData/MeshComponentMetaData.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "SceneGraphUtil.h"
#include "Tests/EntityMetaDataGymReadersTest.h"
#include "Tests/EntityMetaDataGymLookup.h"
#include "Tests/EntityMetaDataInheritanceLevelsReportChecks.h"
#include "Tests/EntityMetaDataTestContent.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "Tests/EntityMetaDataReadTestUtils.h"
#include "MetaData/MeshComponentMetaDataReaders.h"
#include "TransformEntityComponent.h"
#include "UObject/CoreRedirects.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UnrealType.h"
#include "Assets/AssetTypes.h"
#include "Component.h"
#include "Engine/StaticMesh.h"
#include "Entity.h"
#include "Read/EntityMetaDataResolvePrivate.h"
#include "Read/EntityMetaDataReadersPrivate.h"
#include "MetaData/Write/EntityMetaDataRecordWriter.h"
#include "MetaData/Rules/EntityMetaDataRecordRules.h"
#include "HAL/IConsoleManager.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "MetaData/MeshComponentMetaDataInternal.h"
#include "MeshEntityComponent.h"
#include "MetaData/MeshMaterialSlots.h"
#include "ScopedTransaction.h"
#include "UObject/SavePackage.h"
#include "VerseVM/VVMNames.h"

namespace UE::EntityMetaData::Tests::EntityLevelsReport
{

using namespace UE::EntityMetaData;
using UE::EntityMetaData::Tests::Utils::AddComponentNamed;
using UE::EntityMetaData::Tests::Utils::SavePrefab;
using UE::EntityMetaData::Tests::Utils::FindComponentNamed;

/** The name of InRecord's component found by Find (FindComponentOfKeyType), or None. */
static FName FindComponentName(const FEntityMetaDataComposedRecord& InRecord, const FEntityMetaDataComposedComponent* InFound)
{
	for (const TPair<FName, FEntityMetaDataComposedComponent>& Pair : InRecord.Components)
	{
		if (&Pair.Value == InFound)
		{
			return Pair.Key;
		}
	}
	return NAME_None;
}

/** The field InLevel wrote in its component InComponent whose display path is InDisplayPath (or starts with it when bInPrefix), or null. */
static const Compose::FPropertyPathSetAtLevel* FindWritten(const Read::FEntityInheritanceLevelsReport::FLevel& InLevel, FName InComponent, const FString& InDisplayPath, bool bInPrefix = false)
{
	const Read::FEntityInheritanceLevelsReport::FLevel::FComponent* Touched = InLevel.Components.Find(InComponent);
	if (Touched == nullptr)
	{
		return nullptr;
	}
	return Touched->SetPaths.FindByPredicate([&InDisplayPath, bInPrefix](const Compose::FPropertyPathSetAtLevel& Field)
	{
		const FString Path = Read::MakeDisplayPath(Field.Path);
		return Path == InDisplayPath || (bInPrefix && Path.StartsWith(InDisplayPath));
	});
}

/** The value text of the payload field InPath of InRecord's component InComponent, or "<none>". */
static FString GetValueText(const FEntityMetaDataComposedRecord& InRecord, FName InComponent, const FEntityMetaDataRecordPath& InPath)
{
	const FEntityMetaDataComposedComponent* Found = InRecord.Components.Find(InComponent);
	const FProperty* Field = nullptr;
	const void* Value = Found != nullptr ? Read::FindPayloadFieldValue(*Found, InPath, Field) : nullptr;
	if (Value == nullptr)
	{
		return TEXT("<none>");
	}
	FString Text;
	Field->ExportTextItem_Direct(Text, Value, nullptr, nullptr, PPF_None);
	return Text;
}

/** GetValueText of a level's composed record (FEntityInheritanceLevelsReport::FLevel::Composed), or "<no record>" for a level without a record. */
static FString GetValueText(const TOptional<FEntityMetaDataComposedRecord>& InLevelRecord, FName InComponent, const FEntityMetaDataRecordPath& InPath)
{
	return InLevelRecord.IsSet() ? GetValueText(*InLevelRecord, InComponent, InPath) : FString(TEXT("<no record>"));
}

/**
 * The levels of the record reached from a root by InBaseNames (Tests::GymLookup::FindRecord in InTree's store), read through the record's
 * node of InTree; false, with an error, when the record is not found or its level records cannot be read.
 */
static bool GetRecordLevels(FAutomationTestBase& InTest, const Read::FResolvedEntityTree& InTree, TArray<FName> InBaseNames, Read::FEntityInheritanceLevelsReport& Out)
{
	const FEntityMetaDataId Id = Tests::GymLookup::FindRecord(InTree.GetStore(), InBaseNames);
	if (!InTest.TestTrue(FString::Printf(TEXT("'%s' has a record"), *Tests::GymLookup::DescribeBaseNamePath(InBaseNames)), Id.IsSet()))
	{
		return false;
	}
	return InTest.TestTrue(FString::Printf(TEXT("'%s' has level records"), *Tests::GymLookup::DescribeBaseNamePath(InBaseNames)), Read::GetEntityLevelsReport(InTree, InTree.FindByStoreEntity(Id), Out));
}

/** The first component of InLevel with this operation (Add or Modified: the removals are in FLevel::ComponentRemovals), or None. */
static FName FindComponentWithOperation(const Read::FEntityInheritanceLevelsReport::FLevel& InLevel, EOverriddenPropertyOperation InOperation)
{
	for (const TPair<FName, Read::FEntityInheritanceLevelsReport::FLevel::FComponent>& Pair : InLevel.Components)
	{
		if (Pair.Value.Operation == InOperation)
		{
			return Pair.Key;
		}
	}
	return NAME_None;
}

/**
 * Checks every entity of the world store, records and template-only alike (every node of InTree): each of the entity's levels
 * that has a record folds again to exactly the composed record and issues compose stored for the level's node (the levels report folds each
 * level with compose's own function and inputs), and the instance level comes first exactly when the entity has a record. Returns the number
 * of levels with a record; OutNumEntities the number of entities, OutNumTemplateOnly the number of entities without a record, OutNumWritten
 * the number of written fields seen.
 */
static int32 CheckEveryEntityMatchesCompose(FAutomationTestBase& InTest, const Read::FResolvedEntityTree& InTree, const TCHAR* InMapName, int32& OutNumEntities, int32& OutNumTemplateOnly, int32& OutNumWritten)
{
	int32 NumLevels = 0;
	OutNumEntities = 0;
	OutNumTemplateOnly = 0;
	OutNumWritten = 0;
	InTree.ForEachDepthFirst([&](Read::FResolvedEntityId Entity, int32 Depth)
	{
		Read::FEntityInheritanceLevelsReport Records;
		Read::GetEntityLevelsReport(InTree, Entity, Records);
		++OutNumEntities;
		OutNumTemplateOnly += InTree.HasStoreEntity(Entity) ? 0 : 1;
		const bool bInstanceFirst = !Records.Levels.IsEmpty() && Records.Levels[0].Kind == Read::EInheritanceLevelKind::Instance;
		if (bInstanceFirst != InTree.HasStoreEntity(Entity))
		{
			InTest.AddError(FString::Printf(TEXT("%s: '%s': the instance level comes first exactly when the entity has a record"), InMapName, *Records.EntityPath.ToString()));
		}
		for (const Read::FEntityInheritanceLevelsReport::FLevel& Level : Records.Levels)
		{
			if (!Level.HasRecord())
			{
				continue;
			}
			++NumLevels;
			if (!Tests::DoesLevelMatchCompose(InTree.GetStore(), InTree.GetClassMetaData(), Level))
			{
				InTest.AddError(FString::Printf(TEXT("%s: level '%s' of '%s' reads again differently from what compose stored"), InMapName, *Level.DisplayName.ToString(), *Records.EntityPath.ToString()));
			}
			for (const TPair<FName, Read::FEntityInheritanceLevelsReport::FLevel::FComponent>& Pair : Level.Components)
			{
				OutNumWritten += Pair.Value.SetPaths.Num();
			}
		}
	});
	return NumLevels;
}

} // namespace UE::EntityMetaData::Tests::EntityLevelsReport

/**
 * GetEntityLevelsReport on the gym (PrepareGym), the data the metadata viewer's grid shows. The cases are instances placed in the gym map:
 * Case24 to Case26 of the prefab Prefab_MatrixL1, Case28 to Case32 of the prefab Prefab_MatrixL2, which derives from Prefab_MatrixL1.
 *   - every entity: each level with a record folds again exactly to the composed record compose stored for it, and the instance level comes
 *     first when the entity has a record;
 *   - the levels of an entity of a derived prefab, nearest first, each named after its object (Case30's child MidFlags: the instance level
 *     named MidFlags, then Prefab_MatrixL2, then Prefab_MatrixL1), with their packages;
 *   - the fields each level wrote and the value each level holds: Case30's MidFlags mesh sort priority is written by the instance (17) and
 *     by Prefab_MatrixL2 (13), not by Prefab_MatrixL1 (which created the mesh with its class default); Case29's MidValue transform is
 *     written by the instance over Prefab_MatrixL2's; Case28's LeafValue transform is written by the instance alone;
 *   - the component operations: Case32's MidCompAdd mesh is added at Prefab_MatrixL2 and removed at the instance (and listed in the entity's
 *     removed components); Case26's LeafCompDrop mesh is removed and Case25's LeafCompAdd mesh is added at the instance; Case24's child
 *     LeafDrop is removed at the instance;
 *   - the class of a removed child (GetRemovedChildren), from the template stores: LeafDrop, removed by Case24 and by Case34 (an
 *     instance of Prefab_MatrixL3, derived from Prefab_MatrixL2), has the class its sibling LeafValue resolves to;
 *   - VisitResolvedEntity reaches a child (Case30's MidFlags) from its parent's record by name.
 */
bool FEntityMetaDataGymReadersTestBase::CheckEntityLevelsReport(const FGym& Gym)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::EntityLevelsReport;
	namespace GymLookup = UE::EntityMetaData::Tests::GymLookup;

	const FString& MapFilename = Gym.MapFilename;
	FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	UWorld* World = GEditor != nullptr ? GEditor->GetEditorWorldContext().World() : nullptr;
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("The gym world has entity metadata", WorldMetaData);
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const FEntityMetaDataStore& Store = WorldMetaData->GetStore();
	Read::FResolvedEntityTree* Tree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(World);
	UTEST_NOT_NULL("The gym world has a resolved entity tree", Tree);

	int32 NumEntities = 0;
	int32 NumTemplateOnly = 0;
	int32 NumWritten = 0;
	const int32 NumLevels = CheckEveryEntityMatchesCompose(*this, *Tree, TEXT("Gym"), NumEntities, NumTemplateOnly, NumWritten);
	AddInfo(FString::Printf(TEXT("Gym: %d entities (%d template-only), %d levels with a record, %d written fields"), NumEntities, NumTemplateOnly, NumLevels, NumWritten));
	TestTrue(TEXT("The gym's levels were read"), NumLevels > 50 && NumWritten > 0);

	const FString L1Package = UE::EntityMetaData::Tests::Content::GymPackage(Gym.GymFolder, TEXT("Prefab_MatrixL1"));
	const FString L2Package = UE::EntityMetaData::Tests::Content::GymPackage(Gym.GymFolder, TEXT("Prefab_MatrixL2"));

	// Case30: the mesh sort priority written by the instance and by Prefab_MatrixL2
	{
		Read::FEntityInheritanceLevelsReport Records;
		if (GetRecordLevels(*this, *Tree, { TEXT("Case30_L2MidFlags"), TEXT("MidFlags") }, Records) && TestEqual(TEXT("Case30 MidFlags: three levels"), Records.Levels.Num(), 3))
		{
			const Read::FEntityInheritanceLevelsReport::FLevel& Instance = Records.Levels[0];
			const Read::FEntityInheritanceLevelsReport::FLevel& L2 = Records.Levels[1];
			const Read::FEntityInheritanceLevelsReport::FLevel& L1 = Records.Levels[2];
			TestTrue(TEXT("Case30: the instance level first, named after the entity"), Instance.Kind == Read::EInheritanceLevelKind::Instance && GymLookup::BaseNameOf(Instance.DisplayName) == FName(TEXT("MidFlags")) && Instance.ObjectPath == Records.EntityPath);
			TestTrue(TEXT("Case30: then Prefab_MatrixL2, named after its asset, with its package"), L2.Kind == Read::EInheritanceLevelKind::Prefab && L2.DisplayName == FName(TEXT("Prefab_MatrixL2")) && L2.PackageName == FName(*L2Package));
			TestTrue(TEXT("Case30: then Prefab_MatrixL1"), L1.Kind == Read::EInheritanceLevelKind::Prefab && L1.DisplayName == FName(TEXT("Prefab_MatrixL1")) && L1.PackageName == FName(*L1Package));
			const FName Mesh = FindComponentName(Records.GetComposedOrEmpty(), Records.GetComposedOrEmpty().FindComponentOfKeyType<verse::mesh_component>());
			const Compose::FPropertyPathSetAtLevel* ByInstance = FindWritten(Instance, Mesh, TEXT("TranslucencySortPriority"));
			const Compose::FPropertyPathSetAtLevel* ByL2 = FindWritten(L2, Mesh, TEXT("TranslucencySortPriority"));
			const Read::FEntityInheritanceLevelsReport::FLevel::FComponent* L1Mesh = L1.Components.Find(Mesh);
			if (TestNotNull(TEXT("Case30: the instance wrote the mesh's sort priority"), ByInstance) && TestNotNull(TEXT("Case30: Prefab_MatrixL2 wrote it"), ByL2))
			{
				TestEqual(TEXT("Case30: the instance's value"), GetValueText(Instance.Composed, Mesh, ByInstance->Path), FString(TEXT("17")));
				TestEqual(TEXT("Case30: Prefab_MatrixL2's value"), GetValueText(L2.Composed, Mesh, ByL2->Path), FString(TEXT("13")));
				TestEqual(TEXT("Case30: the composed value is the nearest level's"), GetValueText(Records.GetComposedOrEmpty(), Mesh, ByInstance->Path), FString(TEXT("17")));
				// A mesh set whole at Prefab_MatrixL1 lists every top-level field with Replace, the sort priority included (with its class default)
				const Compose::FPropertyPathSetAtLevel* ByL1 = FindWritten(L1, Mesh, TEXT("TranslucencySortPriority"));
				TestTrue(TEXT("Case30: Prefab_MatrixL1 did not write it (it created the mesh, with its class default), or set the mesh whole"), L1Mesh == nullptr ? ByL1 == nullptr : L1Mesh->bWholeComponent ? ByL1 != nullptr && ByL1->Operation == EOverriddenPropertyOperation::Replace : ByL1 == nullptr && L1Mesh->Operation == EOverriddenPropertyOperation::Add);
			}
			TestTrue(TEXT("Case30: the instance modified the mesh, Prefab_MatrixL2 too"), Instance.Components.Contains(Mesh) && Instance.Components[Mesh].Operation == EOverriddenPropertyOperation::Modified && L2.Components.Contains(Mesh) && L2.Components[Mesh].Operation == EOverriddenPropertyOperation::Modified);
			TestTrue(TEXT("Case30: the entity reads Valid"), Records.EntityReadResult.Status == Read::EReadStatus::Valid);
			TestTrue(TEXT("Case30: the mesh component reads Valid"), Records.ComponentReadResults.Contains(Mesh) && Records.ComponentReadResults[Mesh].Status == Read::EReadStatus::Valid);
		}
	}

	// Case29: a transform written by the instance over Prefab_MatrixL2's; Case28: by the instance alone
	{
		Read::FEntityInheritanceLevelsReport Records;
		if (GetRecordLevels(*this, *Tree, { TEXT("Case29_L2MidValue"), TEXT("MidValue") }, Records) && TestEqual(TEXT("Case29 MidValue: three levels"), Records.Levels.Num(), 3))
		{
			const FName Transform = FindComponentName(Records.GetComposedOrEmpty(), Records.GetComposedOrEmpty().FindComponentOfKeyType<verse::transform_component>());
			const Compose::FPropertyPathSetAtLevel* ByInstance = FindWritten(Records.Levels[0], Transform, TEXT("LocalTransform"), /*bPrefix*/ true);
			const Compose::FPropertyPathSetAtLevel* ByL2 = FindWritten(Records.Levels[1], Transform, TEXT("LocalTransform"), /*bPrefix*/ true);
			if (TestNotNull(TEXT("Case29: the instance wrote the transform"), ByInstance) && TestNotNull(TEXT("Case29: Prefab_MatrixL2 wrote it"), ByL2))
			{
				TestNotEqual(TEXT("Case29: the two levels' values differ"), GetValueText(Records.Levels[0].Composed, Transform, ByInstance->Path), GetValueText(Records.Levels[1].Composed, Transform, ByL2->Path));
				TestEqual(TEXT("Case29: the composed value is the instance's"), GetValueText(Records.GetComposedOrEmpty(), Transform, ByInstance->Path), GetValueText(Records.Levels[0].Composed, Transform, ByInstance->Path));
			}
		}
	}
	{
		Read::FEntityInheritanceLevelsReport Records;
		if (GetRecordLevels(*this, *Tree, { TEXT("Case28_L2LeafValue"), TEXT("LeafValue") }, Records) && TestEqual(TEXT("Case28 LeafValue: three levels"), Records.Levels.Num(), 3))
		{
			const FName Transform = FindComponentName(Records.GetComposedOrEmpty(), Records.GetComposedOrEmpty().FindComponentOfKeyType<verse::transform_component>());
			const bool bByInstance = FindWritten(Records.Levels[0], Transform, TEXT("LocalTransform"), /*bPrefix*/ true) != nullptr;
			const bool bByL2 = FindWritten(Records.Levels[1], Transform, TEXT("LocalTransform"), /*bPrefix*/ true) != nullptr;
			if (!TestTrue(TEXT("Case28: the instance wrote the transform"), bByInstance))
			{
				for (int32 LevelIndex = 0; LevelIndex < Records.Levels.Num(); ++LevelIndex)
				{
					for (const TPair<FName, Read::FEntityInheritanceLevelsReport::FLevel::FComponent>& Pair : Records.Levels[LevelIndex].Components)
					{
						TArray<FString> Fields;
						for (const Compose::FPropertyPathSetAtLevel& Field : Pair.Value.SetPaths)
						{
							Fields.Add(Read::MakeDisplayPath(Field.Path));
						}
						AddInfo(FString::Printf(TEXT("Case28 level %d '%s': %s op %d whole %d: %s"), LevelIndex, *Records.Levels[LevelIndex].DisplayName.ToString(), *Pair.Key.ToString(), int32(Pair.Value.Operation), Pair.Value.bWholeComponent ? 1 : 0, *FString::Join(Fields, TEXT(", "))));
					}
				}
			}
			TestFalse(TEXT("Case28: Prefab_MatrixL2 did not"), bByL2);
		}
	}

	// Component operations
	{
		Read::FEntityInheritanceLevelsReport Records;
		if (GetRecordLevels(*this, *Tree, { TEXT("Case32_L2DropMidComp"), TEXT("MidCompAdd") }, Records) && TestEqual(TEXT("Case32 MidCompAdd: three levels"), Records.Levels.Num(), 3))
		{
			const FName Removed = Records.Levels[0].ComponentRemovals.IsEmpty() ? NAME_None : Records.Levels[0].ComponentRemovals[0];
			TestFalse(TEXT("Case32: the instance removed a component"), Removed.IsNone());
			TestTrue(TEXT("Case32: Prefab_MatrixL2 added it"), Records.Levels[1].Components.Contains(Removed) && Records.Levels[1].Components[Removed].Operation == EOverriddenPropertyOperation::Add);
			TestTrue(TEXT("Case32: it is in the entity's removed components"), Records.RemovedComponents.Contains(Removed));
			TestFalse(TEXT("Case32: it is not composed"), Records.GetComposedOrEmpty().Components.Contains(Removed));
		}
	}
	{
		Read::FEntityInheritanceLevelsReport Records;
		if (GetRecordLevels(*this, *Tree, { TEXT("Case26_L1DropComponent"), TEXT("LeafCompDrop") }, Records) && TestTrue(TEXT("Case26: levels"), !Records.Levels.IsEmpty()))
		{
			TestFalse(TEXT("Case26: the instance removed a component"), Records.Levels[0].ComponentRemovals.IsEmpty());
		}
	}
	{
		Read::FEntityInheritanceLevelsReport Records;
		if (GetRecordLevels(*this, *Tree, { TEXT("Case25_L1AddComponent"), TEXT("LeafCompAdd") }, Records) && TestTrue(TEXT("Case25: levels"), !Records.Levels.IsEmpty()))
		{
			const FName Added = FindComponentWithOperation(Records.Levels[0], EOverriddenPropertyOperation::Add);
			TestTrue(TEXT("Case25: the instance added a component, with its class"), !Added.IsNone() && !Records.Levels[0].Components[Added].ClassPath.IsNull());
			TestTrue(TEXT("Case25: the added component is composed"), Records.GetComposedOrEmpty().Components.Contains(Added));
		}
	}
	{
		Read::FEntityInheritanceLevelsReport Records;
		if (GetRecordLevels(*this, *Tree, { TEXT("Case24_L1DropChild") }, Records) && TestTrue(TEXT("Case24: levels"), !Records.Levels.IsEmpty()))
		{
			TArray<Read::FRemovedChild> Removed;
			Read::GetRemovedChildren(*Tree, Tree->FindByStoreEntity(GymLookup::FindRecord(Store, { TEXT("Case24_L1DropChild") })), Removed);
			TestTrue(TEXT("Case24: the instance removed the child LeafDrop"), Removed.ContainsByPredicate([&Records](const Read::FRemovedChild& Child) { return GymLookup::BaseNameOf(Child.Name) == FName(TEXT("LeafDrop")) && Child.LevelObjectPath == Records.Levels[0].ObjectPath; }));
		}
	}

	// The class of a removed child, from the template stores: Case24 removes LeafDrop at the instance (Prefab_MatrixL1 has the child),
	// Case34 removes it two levels deeper (Prefab_MatrixL3, derived from Prefab_MatrixL2, derived from Prefab_MatrixL1). LeafDrop is a plain
	// entity like its sibling LeafValue, which no case edits: both get the class Prefab_MatrixL1's template gives them.
	const TCHAR* const DropChildCases[] = { TEXT("Case24_L1DropChild"), TEXT("Case34_L3DropChild") };
	for (const TCHAR* CaseName : DropChildCases)
	{
		const FEntityMetaDataId Id = GymLookup::FindRecord(Store, { FName(CaseName) });
		if (!TestTrue(FString::Printf(TEXT("%s has a record"), CaseName), Id.IsSet()))
		{
			continue;
		}
		const Read::FResolvedEntityId Entity = Tree->FindByStoreEntity(Id);
		TArray<Read::FRemovedChild> Removed;
		Read::GetRemovedChildren(*Tree, Entity, Removed);
		const Read::FRemovedChild* LeafDrop = Removed.FindByPredicate([](const Read::FRemovedChild& Child) { return GymLookup::BaseNameOf(Child.Name) == FName(TEXT("LeafDrop")); });
		const Read::FResolvedEntityId LeafValue = GymLookup::FindResolvedChild(*Tree, Entity, FName(TEXT("LeafValue")));
		if (TestNotNull(FString::Printf(TEXT("%s: LeafDrop is a removed child"), CaseName), LeafDrop) && TestTrue(FString::Printf(TEXT("%s: LeafValue is a child"), CaseName), LeafValue.IsSet()))
		{
			TestFalse(FString::Printf(TEXT("%s: LeafDrop's class is known"), CaseName), LeafDrop->ClassPath.IsNull());
			FTopLevelAssetPath LeafValueClass;
			TestTrue(FString::Printf(TEXT("%s: LeafValue's class reads"), CaseName), Read::GetEntityClass(*Tree, LeafValue, LeafValueClass).HasOutput());
			TestEqual(FString::Printf(TEXT("%s: LeafDrop's class is the one its sibling LeafValue resolves to"), CaseName), LeafDrop->ClassPath, LeafValueClass);
		}
	}

	// A child reached from its parent's record by name
	{
		const FEntityMetaDataId Parent = GymLookup::FindRecord(Store, { TEXT("Case30_L2MidFlags") });
		const FEntityMetaDataId Child = GymLookup::FindRecord(Store, { TEXT("Case30_L2MidFlags"), TEXT("MidFlags") });
		if (TestTrue(TEXT("Case30 and its child have records"), Parent.IsSet() && Child.IsSet()))
		{
			const Read::FResolvedEntityId ParentNode = Tree->FindByStoreEntity(Parent);
			const Read::FResolvedEntityId ChildNode = Tree->FindChild(ParentNode, Store.GetRecord(Child).Name);
			TestTrue(TEXT("The tree finds the child by its parent and its name"), ChildNode.IsSet());
			TestEqual(TEXT("The child's path"), Tree->GetPath(ChildNode), Store.GetRecord(Child).Path);
			TestFalse(TEXT("No child of an unknown name"), Tree->FindChild(ParentNode, FName(TEXT("NoSuchChild"))).IsSet());
		}
	}
	return true;
}

/**
 * GetEntityLevelsReport on the truck map (PrepareTruckMap), which holds two instances of the truck prefab:
 *   - every level of every entity folds again to the composed record compose stored for it;
 *   - the first instance, Truck_Instance, wrote its Tan wrapper's scalar parameter MyScalarParam (2) under the slot's subobject property path, over
 *     the prefab's value (0.6), and the composed value is the instance's (2);
 *   - the second instance, Truck_Instance2, has a Base slot wrapper of its own (a subobject starting from its class's defaults at the
 *     instance level, or a mesh component set whole there).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataEntityLevelsReportTruckTest, UE_ENTITY_METADATA_MANUAL_TESTS ".EntityLevelsReport.Truck", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataEntityLevelsReportTruckTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::EntityLevelsReport;

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("EntityLevelsReportTruck"));
	UE::EntityMetaData::Tests::Content::FTruckMapContent Truck;
	if (!UE::EntityMetaData::Tests::Content::PrepareTruckMap(*this, TestContent.GetPackagePath(), Truck))
	{
		return true;
	}
	FEditorFileUtils::LoadMap(Truck.MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	UWorld* World = GEditor != nullptr ? GEditor->GetEditorWorldContext().World() : nullptr;
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("The truck world has entity metadata", WorldMetaData);
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	Read::FResolvedEntityTree* Tree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(World);
	UTEST_NOT_NULL("The truck world has a resolved entity tree", Tree);

	int32 NumEntities = 0;
	int32 NumTemplateOnly = 0;
	int32 NumWritten = 0;
	const int32 NumLevels = CheckEveryEntityMatchesCompose(*this, *Tree, TEXT("Truck"), NumEntities, NumTemplateOnly, NumWritten);
	AddInfo(FString::Printf(TEXT("Truck map: %d entities (%d template-only), %d levels with a record, %d written fields"), NumEntities, NumTemplateOnly, NumLevels, NumWritten));

	// The first instance: its Tan wrapper's scalar parameter, under the slot's subobject property path
	{
		Read::FEntityInheritanceLevelsReport Records;
		if (GetRecordLevels(*this, *Tree, { TEXT("Truck_Instance") }, Records) && TestTrue(TEXT("Truck_Instance: an instance level and the prefab's"), Records.Levels.Num() >= 2))
		{
			const FName Mesh = FindComponentName(Records.GetComposedOrEmpty(), Records.GetComposedOrEmpty().FindComponentOfKeyType<verse::mesh_component>());
			const Read::FEntityInheritanceLevelsReport::FLevel::FComponent* InstanceMesh = Records.Levels[0].Components.Find(Mesh);
			const Compose::FPropertyPathSetAtLevel* Scalar = InstanceMesh != nullptr ? InstanceMesh->SetPaths.FindByPredicate([](const Compose::FPropertyPathSetAtLevel& Field) { return Read::MakeDisplayPath(Field.Path).EndsWith(TEXT("MyScalarParam")); }) : nullptr;
			if (TestNotNull(TEXT("Truck_Instance wrote its Tan wrapper's MyScalarParam"), Scalar))
			{
				TestTrue(TEXT("Under the slot's subobject property path"), Read::MakeDisplayPath(Scalar->Path).Contains(TEXT(".")));
				// "<none>" and "<no record>" read as 0, which fails both values
				TestEqual(TEXT("Its value at the instance level: 2"), FCString::Atod(*GetValueText(Records.Levels[0].Composed, Mesh, Scalar->Path)), 2.0, 1.e-4);
				TestEqual(TEXT("Its value at the prefab level: 0.6"), FCString::Atod(*GetValueText(Records.Levels[1].Composed, Mesh, Scalar->Path)), 0.6, 1.e-4);
				TestEqual(TEXT("Composed: the instance's"), FCString::Atod(*GetValueText(Records.GetComposedOrEmpty(), Mesh, Scalar->Path)), 2.0, 1.e-4);
			}
		}
	}
	// The second instance: its Base slot holds a wrapper of its own
	{
		Read::FEntityInheritanceLevelsReport Records;
		if (GetRecordLevels(*this, *Tree, { TEXT("Truck_Instance2") }, Records) && TestTrue(TEXT("Truck_Instance2: levels"), !Records.Levels.IsEmpty()))
		{
			const FName Mesh = FindComponentName(Records.GetComposedOrEmpty(), Records.GetComposedOrEmpty().FindComponentOfKeyType<verse::mesh_component>());
			const Read::FEntityInheritanceLevelsReport::FLevel::FComponent* InstanceMesh = Records.Levels[0].Components.Find(Mesh);
			const bool bOwnWrapper = InstanceMesh != nullptr && (InstanceMesh->bWholeComponent || InstanceMesh->NewSubObjects.ContainsByPredicate([](const FEntityMetaDataRecordPath& Path) { return Read::MakeDisplayPath(Path).Contains(TEXT("Base")); }) || InstanceMesh->SetPaths.ContainsByPredicate([](const Compose::FPropertyPathSetAtLevel& Field) { return Field.Operation != EOverriddenPropertyOperation::Modified && Read::MakeDisplayPath(Field.Path).Contains(TEXT("Base")); }));
			TestTrue(TEXT("Truck_Instance2's Base slot holds a wrapper of its own"), bOwnWrapper);
		}
	}
	return true;
}

/**
 * GetEntityLevelsReport's RemovedComponents leaves out a component name that a nearer level added again: a component removed at a parent
 * level and added again under the same name at a nearer level is created by loading, so it is not listed as removed.
 *
 * The content (single session, in the test's own folder): a prefab LRR_Base whose root has a mesh component Headlight (of the truck prefab's
 * mesh class, PrepareTruckPrefab); a prefab LRR_Derived derived from LRR_Base that deletes Headlight; and LRR_Truck, an instance of
 * LRR_Derived in the map LRR_Map that adds a new mesh component named Headlight (code that names a component itself). For LRR_Truck: the
 * LRR_Derived level removes Headlight, the composed record has a component Headlight, and RemovedComponents does not list Headlight.
 *
 * Then the same map read without loading while the mesh class is redirected to a class that a package on disk does not hold, so compose
 * cannot resolve LRR_Truck's Headlight (an uncomposed component): RemovedComponents does not list it either.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataEntityLevelsReportReAddedTest, UE_ENTITY_METADATA_MANUAL_TESTS ".EntityLevelsReport.ReAddedComponentNotRemoved", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataEntityLevelsReportReAddedTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::EntityLevelsReport;

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("EntityLevelsReportReAdded"));
	const FString Folder = TestContent.GetPackagePath();
	const UEntityPrefab* TruckPrefab = UE::EntityMetaData::Tests::Content::PrepareTruckPrefab(*this, Folder);
	if (TruckPrefab == nullptr)
	{
		return true;
	}
	UClass* MeshClass = nullptr;
	if (const verse::entity* TruckRoot = Cast<verse::entity>(TruckPrefab->GeneratedClass->GetDefaultObject()))
	{
		for (TNonNullPtr<verse::component> Component : TruckRoot->GetComponents())
		{
			MeshClass = Component->IsA<verse::mesh_component>() ? Component->GetClass() : MeshClass;
		}
	}
	UTEST_NOT_NULL("The truck prefab's mesh class", MeshClass);
	const FName Headlight(TEXT("Headlight"));

	const FString BasePackage = Folder / TEXT("LRR_Base");
	UEntityPrefab* Base = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("LRR_Base"), BasePackage);
	UTEST_NOT_NULL("LRR_Base created", Base);
	verse::entity* BaseRoot = Cast<verse::entity>(Base->GeneratedClass->GetDefaultObject());
	UTEST_NOT_NULL("LRR_Base's root", BaseRoot);
	UTEST_NOT_NULL("LRR_Base adds Headlight", AddComponentNamed(MeshClass, Headlight, *BaseRoot));
	UTEST_TRUE("LRR_Base saved", SavePrefab(*Base));

	const FString DerivedPackage = Folder / TEXT("LRR_Derived");
	UEntityPrefab* Derived = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(Base->GeneratedClass.Get()), TEXT("LRR_Derived"), DerivedPackage);
	UTEST_NOT_NULL("LRR_Derived created", Derived);
	verse::entity* DerivedRoot = Cast<verse::entity>(Derived->GeneratedClass->GetDefaultObject());
	UTEST_NOT_NULL("LRR_Derived's root", DerivedRoot);
	verse::component* InheritedHeadlight = FindComponentNamed(*DerivedRoot, Headlight);
	UTEST_NOT_NULL("LRR_Derived inherits Headlight", InheritedHeadlight);
	UTEST_TRUE("LRR_Derived deletes the inherited Headlight", UE::SceneGraphAPI::RemoveComponent(DerivedRoot, InheritedHeadlight));
	UTEST_TRUE("LRR_Derived saved", SavePrefab(*Derived));

	const FString MapPackage = Folder / TEXT("LRR_Map");
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("LRR_Map saved (first)", UEditorLoadingAndSavingUtils::SaveMap(World, MapPackage));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* Truck = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Derived->GeneratedClass)).SetEntityName(TEXT("LRR_Truck")));
	UTEST_NOT_NULL("LRR_Truck placed", Truck);
	UTEST_NULL("LRR_Truck has no Headlight before adding one", FindComponentNamed(*Truck, Headlight));
	UTEST_NOT_NULL("LRR_Truck adds a new Headlight", AddComponentNamed(MeshClass, Headlight, *Truck));
	const FSoftObjectPath TruckPath(Truck);
	UTEST_TRUE("LRR_Map saved (instance)", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ Folder }, /*bSaveMapPackages*/ true));

	FEditorFileUtils::LoadMap(FPackageName::LongPackageNameToFilename(MapPackage, FPackageName::GetMapPackageExtension()), /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	World = GEditor->GetEditorWorldContext().World();
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("LRR_Map has entity metadata", WorldMetaData);
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	Read::FResolvedEntityTree* Tree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(World);
	UTEST_NOT_NULL("LRR_Map has a resolved entity tree", Tree);

	Read::FEntityInheritanceLevelsReport Records;
	if (!GetRecordLevels(*this, *Tree, { TEXT("LRR_Truck") }, Records))
	{
		return false;
	}
	UTEST_EQUAL("LRR_Truck: three levels (the instance, LRR_Derived, LRR_Base)", Records.Levels.Num(), 3);
	TestTrue(TEXT("The scenario holds: LRR_Derived removes Headlight"), Records.Levels[1].ComponentRemovals.Contains(Headlight));
	TestTrue(TEXT("The composed record has a component Headlight (LRR_Truck's)"), Records.GetComposedOrEmpty().Components.Contains(Headlight));
	TestFalse(TEXT("RemovedComponents does not list Headlight, which a nearer level added again"), Records.RemovedComponents.Contains(Headlight));

	// The re-added Headlight with a class compose cannot resolve: the mesh class redirected, for this read only, to a class of LRR_Base's
	// package (on disk, holding no such class), the map read without loading into a store of the test's own
	{
		const TCHAR* RedirectSource = TEXT("EntityLevelsReportReAddedTest");
		const TArray<FCoreRedirect> Redirects = { FCoreRedirect(ECoreRedirectFlags::Type_Class, FCoreRedirectObjectName(MeshClass->GetPathName()), FCoreRedirectObjectName(BasePackage + TEXT(".NoSuchClassForReAddedTest"))) };
		AddExpectedMessage(TEXT("which is not in memory"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ 0);
		// Its Headlight left out, LRR_Truck's record is reported not usable (StaleRecord), once
		AddExpectedMessagePlain(TEXT("is not usable: StaleRecord"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		FCoreRedirects::AddRedirectList(Redirects, RedirectSource);
		ON_SCOPE_EXIT
		{
			FCoreRedirects::RemoveRedirectList(Redirects, RedirectSource);
		};
		FEntityMetaDataStore Store;
		UE::EntityMetaData::Tests::Utils::ScanAndComposeMap(MapPackage, ClassMetaData, Store);
		const FEntityMetaDataId TruckId = Store.FindEntity(TruckPath);
		const TUniquePtr<Read::FResolvedEntityTree> UnresolvedTree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
		Read::FEntityInheritanceLevelsReport Unresolved;
		UTEST_TRUE("Unresolved class: LRR_Truck has level records", TruckId.IsSet() && Read::GetEntityLevelsReport(*UnresolvedTree, UnresolvedTree->FindByStoreEntity(TruckId), Unresolved));
		const FEntityMetaDataComposedRecord& Composed = Unresolved.GetComposedOrEmpty();
		TestTrue(TEXT("Unresolved class: the scenario holds, LRR_Truck's Headlight is uncomposed"), !Composed.Components.Contains(Headlight) && Composed.UncomposedComponents.ContainsByPredicate([&Headlight](const FEntityMetaDataUncomposedComponent& Entry) { return Entry.Name == Headlight; }));
		TestFalse(TEXT("Unresolved class: RemovedComponents does not list the re-added Headlight"), Unresolved.RemovedComponents.Contains(Headlight));
	}
	return true;
}

/**
 * The levels report lists a child removed by an owner that saves its owned entities in packages of their own: such an owner records the
 * removal only as a removal placeholder (no inline removal in its record), which the metadata reads (Read::GetResolvedChildren,
 * HierarchyLoadingRules::IsRemovedByRemovalPlaceholder); GetRemovedChildren reads it too, at the owner's level.
 *
 * The content (single session, in the test's own folder): a prefab LRP_Prefab whose root has a child entity LRP_Child; the map LRP_Map, saved
 * under its name first, then LRP_Truck, an instance of LRP_Prefab set to save its owned entities in packages of their own, which deletes
 * LRP_Child, saved with the packages of the map's folder. Read without loading (the map scanned and composed): the metadata does not list
 * LRP_Child among LRP_Truck's children, and GetRemovedChildren lists LRP_Child as removed at LRP_Truck's level, the instance level of
 * LRP_Truck's levels report.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataEntityLevelsReportRemovalPlaceholderTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".EntityLevelsReport.RemovalPlaceholder", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataEntityLevelsReportRemovalPlaceholderTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::EntityLevelsReport;
	using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("LevelsReportRemovalPlaceholder"));
	const FString Folder = TestContent.GetPackagePath();
	const FName ChildName(TEXT("LRP_Child"));
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);

	UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("LRP_Prefab"), Folder / TEXT("LRP_Prefab"));
	UTEST_NOT_NULL("LRP_Prefab created", Prefab);
	UTEST_TRUE("LRP_Prefab has its generated class", Prefab->GeneratedClass != nullptr);
	verse::entity* PrefabRoot = Cast<verse::entity>(Prefab->GeneratedClass->GetDefaultObject());
	UTEST_NOT_NULL("LRP_Prefab's root", PrefabRoot);
	UE::SceneGraphAPI::CreateEntity(PrefabRoot, verse::entity::StaticClass(), ChildName);
	UTEST_TRUE("LRP_Prefab saved", SavePrefab(*Prefab));

	// The map is saved under its name before the instance is set to save its owned entities in packages of their own: the packages of a
	// never-saved map's entities keep the temporary name the unsaved map had
	const FString MapPath = Folder / TEXT("LRP_Map");
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("LRP_Map saved (first)", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* Truck = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Prefab->GeneratedClass)).SetEntityName(TEXT("LRP_Truck")));
	UTEST_NOT_NULL("LRP_Truck placed", Truck);
	UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(Truck, true);
	verse::entity* Child = nullptr;
	for (TNonNullPtr<verse::entity> Candidate : Truck->GetEntities())
	{
		Child = BaseNameOf(Candidate->GetFName()) == ChildName ? Candidate.Get() : Child;
	}
	UTEST_NOT_NULL("LRP_Truck has LRP_Prefab's template child", Child);
	UTEST_TRUE("LRP_Truck deletes it", UE::SceneGraphAPI::RemoveOwnedEntity(Truck, Child));
	const FSoftObjectPath TruckPath(Truck);
	UTEST_TRUE("LRP_Map saved with the packages of its folder", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ Folder }, /*bSaveMapPackages*/ true));

	FEntityMetaDataStore Store;
	UE::EntityMetaData::Tests::Utils::ScanAndComposeMap(MapPath, ClassMetaData, Store);
	const FEntityMetaDataId TruckId = Store.FindEntity(TruckPath);
	UTEST_TRUE("LRP_Truck has a record", TruckId.IsSet());
	UTEST_NOT_NULL("The removal is saved as a removal placeholder (otherwise the test checks nothing new)", Store.FindRemovalPlaceholderPaths(TruckId));
	const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
	const Read::FResolvedEntityId Resolved = Tree->FindByStoreEntity(TruckId);
	UTEST_TRUE("LRP_Truck is a node of the resolved tree", Resolved.IsSet());
	auto IsChild = [ChildName](FName Name) { return BaseNameOf(Name) == ChildName; };

	bool bListed = false;
	Tree->ForEachChild(Resolved, [&Tree, &IsChild, &bListed](Read::FResolvedEntityId Entity) { bListed |= IsChild(Tree->GetName(Entity)); });
	TestFalse(TEXT("The metadata does not list the child LRP_Truck removed"), bListed);

	TArray<Read::FRemovedChild> Removed;
	Read::GetRemovedChildren(*Tree, Resolved, Removed);
	const Read::FRemovedChild* Found = Removed.FindByPredicate([&IsChild](const Read::FRemovedChild& Entry) { return IsChild(Entry.Name); });
	UTEST_NOT_NULL("GetRemovedChildren lists the child removed by the placeholder", Found);
	TestEqual(TEXT("It was removed at LRP_Truck's level"), Found->LevelObjectPath, TruckPath);

	Read::FEntityInheritanceLevelsReport Report;
	UTEST_TRUE("LRP_Truck has level records", Read::GetEntityLevelsReport(*Tree, Resolved, Report));
	UTEST_TRUE("The instance level comes first", !Report.Levels.IsEmpty() && Report.Levels[0].Kind == Read::EInheritanceLevelKind::Instance);
	TestEqual(TEXT("The level that removed the child is the instance level"), Found->LevelObjectPath, Report.Levels[0].ObjectPath);
	return true;
}

/**
 * A level that removes an inherited component and holds a component of its own that compose renames into the removed name keeps both in its
 * levels report: its own component in FLevel::Components, under the name compose gave it, and the removal in FLevel::RemovedComponents.
 *
 * The content (single session, in the test's own folder): a prefab LRN_Prefab whose root has a mesh component Horn_1 (of the truck prefab's
 * mesh class, PrepareTruckPrefab); the map LRN_Map with LRN_Truck, an instance of LRN_Prefab that deletes the inherited Horn_1 and adds a mesh
 * component Horn_0 (code that names a component itself), saved; then LRN_Prefab gains a transform component Horn_0, saved, the map not saved
 * again. Read without loading (the map scanned and composed): LRN_Truck's Horn_0 now has the name of an inherited component of another class,
 * so compose renames it out of the way (EComponentClassConflict::Rename) into the first free name, Horn_1, the name LRN_Truck removed.
 * LRN_Truck's level lists Horn_1 as its own added component (saved as Horn_0) and Horn_1 as removed.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataEntityLevelsReportRenamedIntoRemovedNameTest, UE_ENTITY_METADATA_MANUAL_TESTS ".EntityLevelsReport.RenamedIntoRemovedName", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataEntityLevelsReportRenamedIntoRemovedNameTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::EntityLevelsReport;

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("LevelsReportRenamedIntoRemovedName"));
	const FString Folder = TestContent.GetPackagePath();
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const UEntityPrefab* TruckPrefab = UE::EntityMetaData::Tests::Content::PrepareTruckPrefab(*this, Folder);
	if (TruckPrefab == nullptr)
	{
		return true;
	}
	UClass* MeshClass = nullptr;
	if (const verse::entity* TruckRoot = Cast<verse::entity>(TruckPrefab->GeneratedClass->GetDefaultObject()))
	{
		for (TNonNullPtr<verse::component> Component : TruckRoot->GetComponents())
		{
			MeshClass = Component->IsA<verse::mesh_component>() ? Component->GetClass() : MeshClass;
		}
	}
	UTEST_NOT_NULL("The truck prefab's mesh class", MeshClass);
	const FName Horn0(TEXT("Horn_0"));
	const FName Horn1(TEXT("Horn_1"));

	UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("LRN_Prefab"), Folder / TEXT("LRN_Prefab"));
	UTEST_NOT_NULL("LRN_Prefab created", Prefab);
	UTEST_TRUE("LRN_Prefab has its generated class", Prefab->GeneratedClass != nullptr);
	verse::entity* PrefabRoot = Cast<verse::entity>(Prefab->GeneratedClass->GetDefaultObject());
	UTEST_NOT_NULL("LRN_Prefab's root", PrefabRoot);
	UTEST_NOT_NULL("LRN_Prefab adds the mesh Horn_1", AddComponentNamed(MeshClass, Horn1, *PrefabRoot));
	UTEST_TRUE("LRN_Prefab saved", SavePrefab(*Prefab));

	const FString MapPath = Folder / TEXT("LRN_Map");
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("LRN_Map saved (first)", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* Truck = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Prefab->GeneratedClass)).SetEntityName(TEXT("LRN_Truck")));
	UTEST_NOT_NULL("LRN_Truck placed", Truck);
	verse::component* InheritedHorn = FindComponentNamed(*Truck, Horn1);
	UTEST_NOT_NULL("LRN_Truck inherits Horn_1", InheritedHorn);
	UTEST_TRUE("LRN_Truck deletes the inherited Horn_1", UE::SceneGraphAPI::RemoveComponent(Truck, InheritedHorn));
	UTEST_NOT_NULL("LRN_Truck adds the mesh Horn_0", AddComponentNamed(MeshClass, Horn0, *Truck));
	const FSoftObjectPath TruckPath(Truck);
	UTEST_TRUE("LRN_Map saved (instance)", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ Folder }, /*bSaveMapPackages*/ true));

	// The map left first, so that LRN_Prefab's change reaches no placed instance and the map's record stays as saved
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	// The save's compile replaced the template entities: the root is taken again
	PrefabRoot = Cast<verse::entity>(Prefab->GeneratedClass->GetDefaultObject());
	UTEST_NOT_NULL("LRN_Prefab's root (after its first save)", PrefabRoot);
	UTEST_NOT_NULL("LRN_Prefab adds a transform component Horn_0", AddComponentNamed(verse::transform_component::StaticClass(), Horn0, *PrefabRoot));
	UTEST_TRUE("LRN_Prefab saved (Horn_0 added)", SavePrefab(*Prefab));

	FEntityMetaDataStore Store;
	UE::EntityMetaData::Tests::Utils::ScanAndComposeMap(MapPath, ClassMetaData, Store);
	const FEntityMetaDataId TruckId = Store.FindEntity(TruckPath);
	UTEST_TRUE("LRN_Truck has a record", TruckId.IsSet());
	const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
	const Read::FResolvedEntityId Resolved = Tree->FindByStoreEntity(TruckId);
	UTEST_TRUE("LRN_Truck is a node of the resolved tree", Resolved.IsSet());
	Read::FEntityInheritanceLevelsReport Report;
	UTEST_TRUE("LRN_Truck has level records", Read::GetEntityLevelsReport(*Tree, Resolved, Report));
	UTEST_TRUE("The instance level comes first", !Report.Levels.IsEmpty() && Report.Levels[0].Kind == Read::EInheritanceLevelKind::Instance);

	// The scenario: LRN_Prefab's level adds the transform component Horn_0, and LRN_Truck's composed Horn_1 is a mesh. The composed record
	// has no Horn_0: LRN_Truck's own transform component (placing an entity adds one) keeps its key type (one component per key type)
	UTEST_TRUE("Two levels (the instance, LRN_Prefab)", Report.Levels.Num() == 2);
	const Read::FEntityInheritanceLevelsReport::FLevel::FComponent* PrefabHorn0 = Report.Levels[1].Components.Find(Horn0);
	UTEST_TRUE("The scenario holds: LRN_Prefab's level adds the transform component Horn_0", PrefabHorn0 != nullptr && PrefabHorn0->Operation == EOverriddenPropertyOperation::Add && PrefabHorn0->ClassPath == FTopLevelAssetPath(verse::transform_component::StaticClass()));
	const FEntityMetaDataComposedComponent* ComposedHorn1 = Report.GetComposedOrEmpty().Components.Find(Horn1);
	UTEST_TRUE("The scenario holds: the composed Horn_1 is a mesh", ComposedHorn1 != nullptr && ComposedHorn1->Class == MeshClass);

	const Read::FEntityInheritanceLevelsReport::FLevel& Instance = Report.Levels[0];
	const Read::FEntityInheritanceLevelsReport::FLevel::FComponent* Own = Instance.Components.Find(Horn1);
	TestTrue(TEXT("LRN_Truck's level lists Horn_1 as the component it added, saved as Horn_0"), Own != nullptr && Own->Operation == EOverriddenPropertyOperation::Add && Own->SavedName == Horn0 && Own->bClassReplaced);
	TestTrue(TEXT("LRN_Truck's level lists the inherited Horn_1 it removed, apart"), Instance.ComponentRemovals.Contains(Horn1));
	TestFalse(TEXT("LRN_Truck's own Horn_1 is not listed as a removed component of the entity"), Report.RemovedComponents.Contains(Horn1));
	return true;
}

/**
 * The levels report reads a component that compose kept without values (an inherited component a parent level could not compose, or one whose
 * class has no defaults level) as Unavailable, as every value reader of it reads it, rather than Valid.
 *
 * The store holds a map's entity A with a saved record; its composed record is then given what compose gives: a transform component with
 * neither header nor payload. A's levels report (GetEntityLevelsReport, through A's node of the store's resolved entity tree) lists the
 * component with the status ReadComponentValues gives it: Unavailable.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataEntityLevelsReportComponentWithoutValuesTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".EntityLevelsReport.ComponentWithoutValues", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataEntityLevelsReportComponentWithoutValuesTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	static const TCHAR* const MapPackage = TEXT("/Temp/EntityMetaDataLevelsReportWithoutValues");
	static const TCHAR* const APath = TEXT("/Temp/EntityMetaDataLevelsReportWithoutValues.EntityMetaDataLevelsReportWithoutValues:PersistentLevel.LevelEntity.A");

	const UE::EntityMetaData::Tests::Utils::FScopedMetaDataEnabled MetaDataEnabled;
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("The class metadata, which compose needs", ClassMetaData);
	FEntityMetaDataStore Store;
	FPackageContents Contents;
	Contents.PackageName = FName(MapPackage);
	FPackageEntity& Entity = Contents.Entities.AddDefaulted_GetRef();
	Entity.Path = FSoftObjectPath(APath);
	Entity.Metadata.AddDefaulted_GetRef().Value = FInstancedStruct::Make(FEntityMetaDataSavedRecord());
	Store.ApplyPackage(Contents);
	Compose::ComposeDirtyEntities(ClassMetaData, Store);
	const FEntityMetaDataId A = Store.FindEntity(FSoftObjectPath(APath));
	UTEST_TRUE("A is in the store", A.IsSet());
	FEntityMetaDataComposedRecord* ARecord = const_cast<FEntityMetaDataComposedRecord*>(Store.FindComposedRecord(A));
	UTEST_NOT_NULL("A has a composed record", ARecord);
	const FName TransformName(TEXT("transform_component"));
	FEntityMetaDataComposedComponent& WithoutValues = ARecord->Components.Add(TransformName);
	WithoutValues.ClassPath = FTopLevelAssetPath(verse::transform_component::StaticClass());
	WithoutValues.Class = verse::transform_component::StaticClass();

	// Read through A's node of the store's resolved entity tree, made once A's composed record holds what compose gives
	const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
	FEntityMetaDataTransformComponentValues Values;
	const Read::FReadResult ValuesResult = Read::ReadComponentValues(*Tree, Tree->FindByStoreEntity(A), Values);
	UTEST_TRUE(*FString::Printf(TEXT("The scenario holds: the transform's values read Unavailable (status %d)"), int32(ValuesResult.Status)), ValuesResult.Status == Read::EReadStatus::Unavailable);
	Read::FEntityInheritanceLevelsReport Report;
	UTEST_TRUE("A has level records", Read::GetEntityLevelsReport(*Tree, Tree->FindByStoreEntity(A), Report));
	const Read::FReadResult* ComponentResult = Report.ComponentReadResults.Find(TransformName);
	UTEST_NOT_NULL("The levels report lists the transform component", ComponentResult);
	TestTrue(*FString::Printf(TEXT("The levels report reads the transform component, held without values, Unavailable as its values read (status %d)"), int32(ComponentResult->Status)), ComponentResult->Status == ValuesResult.Status);
	TestTrue(TEXT("Unavailable: no stale entry"), !ComponentResult->HasStaleEntries());
	return true;
}

namespace UE::EntityMetaData::Tests::StructureRecord
{

namespace GymLookup = UE::EntityMetaData::Tests::GymLookup;

static UClass* LoadShapeClass(const TCHAR* InShapeName)
{
	return LoadClass<verse::mesh_component>(nullptr, *FString::Printf(TEXT("/VerseEngineAssets/_Verse/VNI/VerseEngineAssets.%s"), InShapeName));
}

static verse::mesh_component* FindMesh(const verse::entity& InEntity)
{
	for (TNonNullPtr<verse::component> Component : InEntity.GetComponents())
	{
		if (verse::mesh_component* Mesh = Cast<verse::mesh_component>(static_cast<verse::component*>(Component)))
		{
			return Mesh;
		}
	}
	return nullptr;
}

/** What an entity's resolved record says the entity is made of: component classes by key, and child entity base names. */
struct FRecordStructure
{
	TMap<FName, FString> ComponentClassByKey;
	TArray<FName> ChildBaseNames;
};

/**
 * The components the resolved record lists, and the children the metadata resolves for the entity. Child entities are not
 * in their parent's record: each has its own, and the resolved tree (the node's children, FResolvedEntityTree::ForEachChild) is what the
 * metadata says exists.
 */
static void ReadRecordStructure(const UE::EntityMetaData::Read::FResolvedEntityTree& InTree, UE::EntityMetaData::Read::FResolvedEntityId InNode, const FEntityMetaDataComposedRecord* InRecord, FRecordStructure& Out)
{
	TArray<TPair<FName, FTopLevelAssetPath>> Components;
	UE::EntityMetaData::Read::GetComponentClasses(*InRecord, Components);
	for (const TPair<FName, FTopLevelAssetPath>& Component : Components)
	{
		const UClass* Class = Component.Value.IsValid() ? FindObject<UClass>(Component.Value) : nullptr;
		if (Class != nullptr && Class->IsChildOf(verse::component::StaticClass()))
		{
			Out.ComponentClassByKey.Add(Component.Key, Component.Value.ToString());
		}
	}

	InTree.ForEachChild(InNode, [&InTree, &Out](UE::EntityMetaData::Read::FResolvedEntityId Child)
	{
		Out.ChildBaseNames.Add(GymLookup::BaseNameOf(InTree.GetName(Child)));
	});
}

/**
 * The live entity's structure, its transient components left out: runtime objects (a level root's replication component) are not part
 * of the metadata. InOutNumTransient counts them.
 */
static void ReadLiveStructure(const verse::entity& InLive, int32& InOutNumTransient, FRecordStructure& Out)
{
	for (TNonNullPtr<verse::component> Component : InLive.GetComponents())
	{
		if (Component->HasAnyFlags(RF_Transient))
		{
			++InOutNumTransient;
			continue;
		}
		Out.ComponentClassByKey.Add(Component->GetFName(), FTopLevelAssetPath(Component->GetClass()).ToString());
	}
	for (TNonNullPtr<verse::entity> Child : InLive.GetEntities())
	{
		Out.ChildBaseNames.Add(GymLookup::BaseNameOf(Child->GetFName()));
	}
}

/** Differences between two structures as one line, or an empty string when they describe the same entity. */
static FString DescribeStructureDifferences(const FRecordStructure& InRecord, const FRecordStructure& InLive)
{
	TArray<FString> Differences;
	for (const TPair<FName, FString>& Pair : InLive.ComponentClassByKey)
	{
		const FString* Recorded = InRecord.ComponentClassByKey.Find(Pair.Key);
		if (Recorded == nullptr)
		{
			Differences.Add(FString::Printf(TEXT("component '%s' (%s) is not in the record"), *Pair.Key.ToString(), *Pair.Value));
		}
		else if (*Recorded != Pair.Value)
		{
			Differences.Add(FString::Printf(TEXT("component '%s' is %s in the record, %s live"), *Pair.Key.ToString(), **Recorded, *Pair.Value));
		}
	}
	for (const TPair<FName, FString>& Pair : InRecord.ComponentClassByKey)
	{
		if (!InLive.ComponentClassByKey.Contains(Pair.Key))
		{
			Differences.Add(FString::Printf(TEXT("the record lists component '%s' (%s), which the entity does not have"), *Pair.Key.ToString(), *Pair.Value));
		}
	}

	TArray<FName> RecordChildren = InRecord.ChildBaseNames;
	TArray<FName> LiveChildren = InLive.ChildBaseNames;
	RecordChildren.Sort(FNameLexicalLess());
	LiveChildren.Sort(FNameLexicalLess());
	if (RecordChildren != LiveChildren)
	{
		auto Join = [](const TArray<FName>& Names)
		{
			TArray<FString> Strings;
			for (const FName Name : Names)
			{
				Strings.Add(Name.ToString());
			}
			return FString::Join(Strings, TEXT(", "));
		};
		Differences.Add(FString::Printf(TEXT("children are [%s] in the record, [%s] live"), *Join(RecordChildren), *Join(LiveChildren)));
	}
	return FString::Join(Differences, TEXT("; "));
}

/** What the mesh draws in one slot, live: the wrapper's material, or the mesh's own when the wrapper names the unassigned default or nothing. */
static FString LiveSlotMaterial(const verse::mesh_component& InMesh, const UStaticMesh& InStaticMesh, const FObjectProperty& InSlotField)
{
	const int32 SlotIndex = InStaticMesh.GetMaterialIndex(::Verse::Names::UEPropToVerseFName(InSlotField.GetFName()));
	verse::material* Wrapper = Cast<verse::material>(InSlotField.GetObjectPropertyValue_InContainer(&InMesh));
	UMaterialInterface* Material = Wrapper != nullptr ? Wrapper->Get<UMaterialInterface>() : nullptr;
	if (Material == nullptr || Material == UMaterial::GetDefaultMaterial(MD_Surface))
	{
		Material = InStaticMesh.GetMaterial(SlotIndex);
	}
	return GetPathNameSafe(Material);
}

/** What the metadata says the mesh draws in one slot: the rebuilt material (a MID's parent), or the mesh's own. */
static FString RebuiltSlotMaterial(const TArray<TObjectPtr<UMaterialInterface>>& InRebuilt, const UStaticMesh& InStaticMesh, int32 InSlotIndex)
{
	UMaterialInterface* Material = InRebuilt.IsValidIndex(InSlotIndex) ? InRebuilt[InSlotIndex].Get() : nullptr;
	if (const UMaterialInstanceDynamic* MID = Cast<UMaterialInstanceDynamic>(Material))
	{
		Material = MID->Parent.Get();
	}
	return GetPathNameSafe(Material != nullptr ? Material : InStaticMesh.GetMaterial(InSlotIndex));
}

/**
 * The mesh of one entity checked against its resolved record: the record's mesh node has the live class, the
 * visualization built from the record alone matches the live component, and so does every slot's material.
 */
static void CheckMeshAgainstRecord(FAutomationTestBase& InTest, const FString& InWhere, const verse::mesh_component& InMesh, const FEntityMetaDataComposedRecord* InComposed)
{
	if (!InTest.TestTrue(FString::Printf(TEXT("'%s' resolves a mesh component node"), *InWhere), !UE::EntityMetaData::Tests::Utils::GetMeshComponentClassOfRecord(*InComposed).IsNull()))
	{
		return;
	}
	InTest.TestEqual(FString::Printf(TEXT("'%s' mesh component class from the record"), *InWhere), UE::EntityMetaData::Tests::Utils::GetMeshComponentClassOfRecord(*InComposed).ToString(), FTopLevelAssetPath(InMesh.GetClass()).ToString());

	const FEntityMetaDataMeshComponentValues Live = UE::EntityMetaData::Tests::Utils::ReadLiveMeshValues(InMesh);
	FEntityMetaDataMeshComponentValues Derived;
	if (InTest.TestTrue(FString::Printf(TEXT("'%s' mesh values build from the record alone"), *InWhere), UE::EntityMetaData::Read::BuildMeshComponentValues(*InComposed, Derived)))
	{
		InTest.TestEqual(FString::Printf(TEXT("'%s' mesh values from the record match the live component"), *InWhere), UE::EntityMetaData::Tests::Utils::MeshValuesText(Derived), UE::EntityMetaData::Tests::Utils::MeshValuesText(Live));
		InTest.TestEqual(FString::Printf(TEXT("'%s' visibility from the record matches the live component"), *InWhere), Derived.IsVisible(), InMesh.IsVisible());
	}

	const UStaticMesh* StaticMesh = Cast<UStaticMesh>(InMesh.GetUEAsset());
	if (StaticMesh == nullptr)
	{
		return;
	}

	TArray<TObjectPtr<UMaterialInterface>> Rebuilt;
	UE::EntityMetaData::Tests::Utils::BuildRecordMaterials(*InComposed, *StaticMesh, nullptr, Rebuilt);
	for (TFieldIterator<FObjectProperty> It(InMesh.GetClass()); It; ++It)
	{
		if (!UE::SceneGraph::MeshMaterialSlots::IsSlotField(**It))
		{
			continue;
		}
		const int32 SlotIndex = StaticMesh->GetMaterialIndex(::Verse::Names::UEPropToVerseFName(It->GetFName()));
		if (SlotIndex == INDEX_NONE)
		{
			continue;
		}
		InTest.TestEqual(FString::Printf(TEXT("'%s' slot '%s' draws the same material from the record as live"), *InWhere, *::Verse::Names::UEPropToVerseFName(It->GetFName()).ToString()), RebuiltSlotMaterial(Rebuilt, *StaticMesh, SlotIndex), LiveSlotMaterial(InMesh, *StaticMesh, **It));
	}
}

/**
 * The composed record of the node of InTree bound to InEntity's record, or null. The caller holds a FMetaDataUseScope across the call and
 * every use of the record.
 */
static const FEntityMetaDataComposedRecord* ResolveRecordOf(const UE::EntityMetaData::Read::FResolvedEntityTree& InTree, const verse::entity& InEntity)
{
	const UE::EntityMetaData::FEntityMetaDataId StoreEntityId = InTree.GetStore().FindEntity(FSoftObjectPath(&InEntity));
	return StoreEntityId.IsSet() ? UE::EntityMetaData::Read::FindComposedRecord(InTree, InTree.FindByStoreEntity(StoreEntityId)) : nullptr;
}

/** A mesh component's boolean visualization property by its Verse name, or null. */
static const FBoolProperty* FindBoolProperty(const verse::mesh_component& InMesh, const TCHAR* InVerseName)
{
	return CastField<FBoolProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(InMesh.GetClass(), FName(InVerseName)));
}

/** The live mesh at a gym path of base names after a load of the gym map (InMapFilename), its resolved record, and the check that they agree. */
static void CheckLoadedMeshAgainstMetaData(FAutomationTestBase& InTest, const FString& InMapFilename, TConstArrayView<FName> InBaseNames, const TCHAR* InLabel, bool bInExpectCastShadow, int64 InExpectTranslucencySortPriority)
{
	// A failed load would leave the map open as the prefab edit left it in memory, not as loading builds it
	if (!InTest.TestTrue(FString::Printf(TEXT("[%s] the gym map loaded"), InLabel), FEditorFileUtils::LoadMap(InMapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false)))
	{
		return;
	}
	UWorld* World = GEditor->GetEditorWorldContext().World();
	UEntityWorldMetaData* WorldMetaData = World != nullptr ? UEntityWorldMetaData::Get(World) : nullptr;
	if (!InTest.TestNotNull(FString::Printf(TEXT("[%s] the gym world has entity metadata"), InLabel), WorldMetaData))
	{
		return;
	}
	WorldMetaData->Refresh();
	const UE::EntityMetaData::FEntityMetaDataStore& Store = WorldMetaData->GetStore();
	const UE::EntityMetaData::FEntityMetaDataId StoreEntityId = GymLookup::FindRecord(Store, InBaseNames);
	if (!InTest.TestTrue(FString::Printf(TEXT("[%s] the entity is in the metadata"), InLabel), StoreEntityId.IsSet()))
	{
		return;
	}

	const verse::entity* Live = Cast<verse::entity>(Store.GetEntityPath(StoreEntityId).ResolveObject());
	const verse::mesh_component* LiveMesh = Live != nullptr ? FindMesh(*Live) : nullptr;
	UE::EntityMetaData::Read::FResolvedEntityTree* Tree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(World);
	const UE::EntityMetaData::FMetaDataUseScope UseScope;
	const FEntityMetaDataComposedRecord* Composed = Tree != nullptr ? UE::EntityMetaData::Read::FindComposedRecord(*Tree, Tree->FindByStoreEntity(StoreEntityId)) : nullptr;
	if (!InTest.TestNotNull(FString::Printf(TEXT("[%s] the entity is loaded"), InLabel), Live) || !InTest.TestNotNull(FString::Printf(TEXT("[%s] the loaded entity has a mesh"), InLabel), LiveMesh) || !InTest.TestTrue(FString::Printf(TEXT("[%s] the entity resolves a record"), InLabel), Composed != nullptr))
	{
		return;
	}

	int32 NumMeshes = 0;
	for (TNonNullPtr<verse::component> Component : Live->GetComponents())
	{
		NumMeshes += Component->IsA<verse::mesh_component>() ? 1 : 0;
	}

	// What loading does today, measured: the two components of one class and name are one component, the instance's
	// override over the prefab's value. Checked so a change in the engine's behavior shows up here first: see KEB_ArchetypeByClassAndName in
	// EntityMetaDataKnownEngineBehaviors.h.
	InTest.AddInfo(FString::Printf(TEXT("[%s] loaded: %d mesh(es), '%s' archetype '%s', CastShadow %d, TranslucencySortPriority %lld"), InLabel, NumMeshes, *LiveMesh->GetName(), *GetPathNameSafe(LiveMesh->GetArchetype()), LiveMesh->GetCastShadow(), LiveMesh->GetTranslucencySortPriority()));
	InTest.TestEqual(FString::Printf(TEXT("[%s] loading keeps one mesh (if this fails, known engine behavior KEB_ArchetypeByClassAndName changed)"), InLabel), NumMeshes, 1);
	InTest.TestEqual(FString::Printf(TEXT("[%s] loading keeps the instance's CastShadow (if this fails, known engine behavior KEB_ArchetypeByClassAndName changed)"), InLabel), LiveMesh->GetCastShadow(), bInExpectCastShadow);
	InTest.TestEqual(FString::Printf(TEXT("[%s] loading takes the prefab's TranslucencySortPriority (if this fails, known engine behavior KEB_ArchetypeByClassAndName changed)"), InLabel), LiveMesh->GetTranslucencySortPriority(), InExpectTranslucencySortPriority);

	// And the metadata has to say the same.
	CheckMeshAgainstRecord(InTest, InLabel, *LiveMesh, Composed);
}

} // namespace UE::EntityMetaData::Tests::StructureRecord

/**
 * The override record describes the same hierarchy the loaded entities are, entity for entity: which components each has
 * (key type and class) and which children, and for every mesh, the visualization and slot materials built from the
 * record alone -- no live component, the class taken from the record -- match the live component.
 *
 * Runs on the gym, whose cases cover the structural edits: components added (case 9), replaced by another class of the
 * same key type (case 10) and removed (case 7), children added and removed, on instances and along prefab chains. The gym is
 * generated in the test's own folder (PrepareGym).
 */
bool FEntityMetaDataGymReadersTestBase::CheckStructureRecordMatchesLiveTree(const FGym& Gym)
{
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS_WITH(/*bOneFilePerEntity*/ true, /*bVerseMaterialsWithoutRendering*/ false);
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::StructureRecord;

	const FString& MapFilename = Gym.MapFilename;

	FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	UWorld* World = GEditor->GetEditorWorldContext().World();
	UTEST_NOT_NULL("The gym map loaded", World);
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("The gym world has entity metadata", WorldMetaData);
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata is available to resolve against", ClassMetaData);
	Read::FResolvedEntityTree* Tree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(World);
	UTEST_NOT_NULL("The gym world has a resolved entity tree", Tree);
	const UE::EntityMetaData::FMetaDataUseScope UseScope;

	int32 Visited = 0;
	int32 Compared = 0;
	int32 TemplateOnly = 0;
	int32 Meshes = 0;
	int32 TransientComponents = 0;
	Tree->ForEachDepthFirst([&](Read::FResolvedEntityId Entity, int32)
	{
		++Visited;
		TemplateOnly += Tree->HasStoreEntity(Entity) ? 0 : 1;
		const FString PathText = Tree->GetPath(Entity).ToString();
		const verse::entity* Live = Cast<verse::entity>(Tree->GetPath(Entity).ResolveObject());
		if (Live == nullptr)
		{
			return;
		}

		const FEntityMetaDataComposedRecord* Composed = Read::FindComposedRecord(*Tree, Entity);
		if (Composed == nullptr)
		{
			if (!Live->GetComponents().IsEmpty() || !Live->GetEntities().IsEmpty())
			{
				AddError(FString::Printf(TEXT("'%s' has components or children and resolves no override record."), *PathText));
			}
			return;
		}

		FRecordStructure FromRecord;
		FRecordStructure FromLive;
		ReadRecordStructure(*Tree, Entity, Composed, FromRecord);
		ReadLiveStructure(*Live, TransientComponents, FromLive);
		const FString Differences = DescribeStructureDifferences(FromRecord, FromLive);
		TestTrue(FString::Printf(TEXT("'%s' record structure matches the live entity%s%s"), *PathText, Differences.IsEmpty() ? TEXT("") : TEXT(": "), *Differences), Differences.IsEmpty());
		++Compared;

		if (const verse::mesh_component* Mesh = FindMesh(*Live))
		{
			CheckMeshAgainstRecord(*this, PathText, *Mesh, Composed);
			++Meshes;
		}
	});

	AddInfo(FString::Printf(TEXT("Walked %d resolved entities (%d template-only), compared %d structures and %d meshes against the record; %d transient live components left out."), Visited, TemplateOnly, Compared, Meshes, TransientComponents));
	UTEST_TRUE("Structures were compared", Compared > 0);
	UTEST_TRUE("Meshes were compared", Meshes > 0);
	return true;
}

/**
 * An instance added a component, and then the instance's prefab added one of the same key type: the instance keeps its own,
 * as the post-load dedup keeps the instance's component on the loaded entity; an instance that added nothing gets the
 * prefab's. Without a map resave.
 *
 * Case09_AddComponent of the gym (generated in the test's own folder, PrepareGym) added a cube mesh to an instance of Prefab_Base,
 * whose root has none. The test adds a cylinder mesh to Prefab_Base's root. Expected: Case09_AddComponent draws its cube (its own
 * component wins), Case01_Untouched, an instance of Prefab_Base that added nothing, draws the prefab's cylinder.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataStructureRecordInstanceAddWinsTest, UE_ENTITY_METADATA_MANUAL_TESTS ".StructureRecord.InstanceAddWinsOverPrefabAdd", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataStructureRecordInstanceAddWinsTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::StructureRecord;

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("StructureRecordInstanceAddWins"));
	FString MapFilename;
	if (!UE::EntityMetaData::Tests::Content::PrepareGym(*this, TestContent.GetPackagePath(), MapFilename))
	{
		return true;
	}

	UClass* CubeClass = LoadShapeClass(TEXT("BasicShapes_cube"));
	UClass* CylinderClass = LoadShapeClass(TEXT("BasicShapes_cylinder"));
	UTEST_NOT_NULL("The cube mesh class loads", CubeClass);
	UTEST_NOT_NULL("The shape mesh classes load", CylinderClass);

	UEntityPrefab* Prefab = LoadObject<UEntityPrefab>(nullptr, *UE::EntityMetaData::Tests::Content::GymPrefabPath(TestContent.GetPackagePath(), TEXT("Prefab_Base")));
	UTEST_NOT_NULL("Prefab_Base loaded", Prefab);
	verse::entity* Template = Prefab->GeneratedClass != nullptr ? Prefab->GeneratedClass->GetDefaultObject<verse::entity>() : nullptr;
	UTEST_NOT_NULL("Prefab_Base has a template", Template);
	UTEST_NULL("Prefab_Base's root has no mesh to begin with", FindMesh(*Template));

	using UE::EntityMetaData::Tests::Utils::SavePrefab;

	UTEST_NOT_NULL("A cylinder mesh was added to Prefab_Base's root", UE::SceneGraphAPI::CreateComponent(Template, CylinderClass));
	FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
	UTEST_TRUE("Prefab_Base was saved with its new mesh", SavePrefab(*Prefab));

	// Loaded after the edit, so the live instances are built from the edited template: the post-load dedup keeps
	// Case09's own cube, and every untouched instance gets the cylinder.
	FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	UWorld* World = GEditor->GetEditorWorldContext().World();
	UTEST_NOT_NULL("The gym map loaded", World);
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("The gym world has entity metadata", WorldMetaData);
	const FEntityMetaDataStore& Store = WorldMetaData->GetStore();
	Read::FResolvedEntityTree* Tree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(World);
	UTEST_NOT_NULL("The gym world has a resolved entity tree", Tree);
	const UE::EntityMetaData::FMetaDataUseScope UseScope;

	for (const TPair<const TCHAR*, UClass*>& Case : { TPair<const TCHAR*, UClass*>(TEXT("Case09_AddComponent"), CubeClass), TPair<const TCHAR*, UClass*>(TEXT("Case01_Untouched"), CylinderClass) })
	{
		const FName CaseName(Case.Key);
		const UE::EntityMetaData::FEntityMetaDataId StoreEntityId = GymLookup::FindRecord(Store, TConstArrayView<FName>(&CaseName, 1));
		if (!TestTrue(FString::Printf(TEXT("'%s' is in the metadata"), Case.Key), StoreEntityId.IsSet()))
		{
			continue;
		}
		const verse::entity* Live = Cast<verse::entity>(Store.GetEntityPath(StoreEntityId).ResolveObject());
		const verse::mesh_component* LiveMesh = Live != nullptr ? FindMesh(*Live) : nullptr;
		const FEntityMetaDataComposedRecord* Composed = Read::FindComposedRecord(*Tree, Tree->FindByStoreEntity(StoreEntityId));
		if (!TestNotNull(FString::Printf(TEXT("'%s' is loaded with a mesh"), Case.Key), LiveMesh) || !TestTrue(FString::Printf(TEXT("'%s' resolves a record"), Case.Key), Composed != nullptr))
		{
			continue;
		}

		TestEqual(FString::Printf(TEXT("'%s' live mesh class (if this fails, known engine behavior KEB_OneComponentPerKeyTypeAfterLoad changed: see EntityMetaDataKnownEngineBehaviors.h)"), Case.Key), GetPathNameSafe(LiveMesh->GetClass()), GetPathNameSafe(Case.Value));
		CheckMeshAgainstRecord(*this, Case.Key, *LiveMesh, Composed);
	}
	return true;
}

/**
 * Replacing an instance's component, checked against the entity a load of the saved package produces.
 *
 * - Another class of the same key type: the record holds the new component whole, at the instance's level, and nothing
 *   the prefab said about the replaced one reaches it -- the slot material the prefab overrode falls back to the new
 *   class's default, as it does live.
 * - The same class: the new component reuses the template component's name, and with it its archetype. In the session
 *   that made it, it starts from its class defaults; once the map is loaded again, every property it did not override
 *   comes from the template component, so the prefab's slot material is back. The record follows the load: the
 *   component is a modification of the inherited one. Checked after a reload, which is the state the package describes.
 *
 * Runs on the truck map generated in the test's own folder (PrepareTruckMap), whose prefab overrides a slot material.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataStructureRecordReplacementTest, UE_ENTITY_METADATA_MANUAL_TESTS ".StructureRecord.ComponentReplacement", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataStructureRecordReplacementTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::StructureRecord;

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("StructureRecordComponentReplacement"));
	UE::EntityMetaData::Tests::Content::FTruckMapContent Truck;
	if (!UE::EntityMetaData::Tests::Content::PrepareTruckMap(*this, TestContent.GetPackagePath(), Truck))
	{
		return true;
	}
	const FString MapFilename = Truck.MapFilename;

	FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	UWorld* World = GEditor->GetEditorWorldContext().World();
	UTEST_NOT_NULL("The truck map loaded", World);

	// A placed prefab instance with a mesh.
	FString EntityPath;
	for (TObjectIterator<verse::entity> It; It; ++It)
	{
		// Only entities saved in the map's own package: this test saves the map package alone, which would not save an entity stored in its
		// own package (one file per entity)
		if (It->GetPackage() == World->GetPackage() && !It->IsTemplate() && Cast<UEntityPrefab>(It->GetClass()->ClassGeneratedBy) != nullptr && FindMesh(**It) != nullptr)
		{
			EntityPath = It->GetPathName();
			break;
		}
	}
	UTEST_FALSE("The truck map places a prefab instance with a mesh", EntityPath.IsEmpty());

	auto Check = [&](const TCHAR* Label, UClass* ExpectedClass, bool bExpectAuthoredHere)
	{
		UWorld* CurrentWorld = GEditor->GetEditorWorldContext().World();
		UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(CurrentWorld);
		if (!TestNotNull(FString::Printf(TEXT("[%s] the world has entity metadata"), Label), WorldMetaData))
		{
			return;
		}
		WorldMetaData->Refresh();
		UE::EntityMetaData::Read::FResolvedEntityTree* Tree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(CurrentWorld);
		if (!TestNotNull(FString::Printf(TEXT("[%s] the world has a resolved entity tree"), Label), Tree))
		{
			return;
		}
		const UE::EntityMetaData::FMetaDataUseScope UseScope;
		const verse::entity* Entity = FindObject<verse::entity>(nullptr, *EntityPath);
		const verse::mesh_component* Mesh = Entity != nullptr ? FindMesh(*Entity) : nullptr;
		const FEntityMetaDataComposedRecord* Composed = Entity != nullptr ? ResolveRecordOf(*Tree, *Entity) : nullptr;
		if (!TestNotNull(FString::Printf(TEXT("[%s] the instance has a mesh"), Label), Mesh) || !TestTrue(FString::Printf(TEXT("[%s] the instance resolves a record"), Label), Composed != nullptr))
		{
			return;
		}
		TestEqual(FString::Printf(TEXT("[%s] live mesh class"), Label), GetPathNameSafe(Mesh->GetClass()), GetPathNameSafe(ExpectedClass));
		CheckMeshAgainstRecord(*this, FString::Printf(TEXT("[%s] %s"), Label, *EntityPath), *Mesh, Composed);

		// The instance's own level, as its package holds it: a component replacing the inherited one under a name of its
		// own, with the inherited one removed, or else the inherited component itself, under its name with nothing removed. Read
		// from the operations of the instance's own level in its levels report (the entity's own level comes first, each component with the
		// operation composing decodes, by the name its package saved it under).
		const UE::EntityMetaData::FEntityMetaDataId OwnStoreEntityId = WorldMetaData->GetStore().FindEntity(FSoftObjectPath(Entity));
		UE::EntityMetaData::Read::FEntityInheritanceLevelsReport Report;
		const bool bReported = OwnStoreEntityId.IsSet() && UE::EntityMetaData::Read::GetEntityLevelsReport(*Tree, Tree->FindByStoreEntity(OwnStoreEntityId), Report);
		const bool bOwnLevelRead = bReported && !Report.Levels.IsEmpty() && Report.Levels[0].Kind == UE::EntityMetaData::Read::EInheritanceLevelKind::Instance && Report.Levels[0].bComponentOperationsRead;
		if (!TestTrue(FString::Printf(TEXT("[%s] the store keeps the instance's own record"), Label), bOwnLevelRead))
		{
			return;
		}
		TMap<FName, EOverriddenPropertyOperation> Operations;
		for (const TPair<FName, UE::EntityMetaData::Read::FEntityInheritanceLevelsReport::FLevel::FComponent>& Pair : Report.Levels[0].Components)
		{
			Operations.Add(Pair.Value.SavedName, Pair.Value.Operation);
		}
		const EOverriddenPropertyOperation* MeshOperation = Operations.Find(Mesh->GetFName());
		const bool bAnyRemoved = !Report.Levels[0].ComponentRemovals.IsEmpty();
		const bool bAuthored = MeshOperation != nullptr && *MeshOperation == EOverriddenPropertyOperation::Add && bAnyRemoved;
		// The same class keeps the inherited component's name and removes nothing; its package can still list it as an Add under that name
		// (measured after a reload and after a resave), so only the replacement form is refused here
		TestEqual(FString::Printf(TEXT("[%s] the instance's own record holds the component %s"), Label, bExpectAuthoredHere ? TEXT("as a replacement, the inherited one removed") : TEXT("as the inherited one")), bAuthored, bExpectAuthoredHere);
	};
	auto Reload = [&]()
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	};

	auto Replace = [&](UClass* NewClass)
	{
		verse::entity* Entity = FindObject<verse::entity>(nullptr, *EntityPath);
		verse::mesh_component* OldMesh = Entity != nullptr ? FindMesh(*Entity) : nullptr;
		if (OldMesh == nullptr)
		{
			return false;
		}
		const FScopedTransaction Transaction(NSLOCTEXT("StructureRecordTest", "ReplaceComponent", "Replace component"));
		const bool bRemoved = UE::SceneGraphAPI::DestroyComponent(Entity, OldMesh);
		return bRemoved && UE::SceneGraphAPI::CreateComponent(Entity, NewClass) != nullptr;
	};
	auto SaveMap = []()
	{
		return UEditorLoadingAndSavingUtils::SavePackages({ GEditor->GetEditorWorldContext().World()->GetPackage() }, /*bOnlyDirty*/ false);
	};

	UClass* OriginalClass = FindMesh(*FindObject<verse::entity>(nullptr, *EntityPath))->GetClass();
	UClass* CubeClass = LoadShapeClass(TEXT("BasicShapes_cube"));
	UTEST_NOT_NULL("The cube mesh class loads", CubeClass);

	// Same class: checked on the entity the saved map loads as, then once more after saving that again with no edit.
	UTEST_TRUE("The mesh was replaced by one of the same class", Replace(OriginalClass));
	UTEST_TRUE("The map was saved", SaveMap());
	Reload();
	Check(TEXT("same class, reloaded"), OriginalClass, /*bExpectAuthoredHere*/ false);
	UTEST_TRUE("The reloaded map was saved", SaveMap());
	Check(TEXT("same class, resaved"), OriginalClass, /*bExpectAuthoredHere*/ false);

	// Another class of the same key type, before and after a reload.
	UTEST_TRUE("The mesh was replaced by a cube", Replace(CubeClass));
	UTEST_TRUE("The map was saved", SaveMap());
	Check(TEXT("other class"), CubeClass, /*bExpectAuthoredHere*/ true);
	Reload();
	Check(TEXT("other class, reloaded"), CubeClass, /*bExpectAuthoredHere*/ true);
	return true;
}

/**
 * An instance added a component, then the instance's prefab added one of the same class, which gets the same generated name:
 * after a load the two are one component, the instance's overrides over the prefab's values, and the metadata says the same.
 *
 * Case09_AddComponent of the gym added a cube mesh to an instance of Prefab_Base, whose root has none. The test turns CastShadow off
 * on that cube and saves the map, then adds a cube to Prefab_Base's root with a TranslucencySortPriority of 5 and saves only the
 * prefab, then loads the map. Expected, live and in the metadata: one mesh, CastShadow off (the instance's override) and
 * TranslucencySortPriority 5 (the prefab's value). The gym is generated in the test's own folder (PrepareGym).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataStructureRecordSameNameComponentTest, UE_ENTITY_METADATA_MANUAL_TESTS ".StructureRecord.SameNameComponentMerges", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataStructureRecordSameNameComponentTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::StructureRecord;

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("StructureRecordSameNameComponent"));
	FString MapFilename;
	if (!UE::EntityMetaData::Tests::Content::PrepareGym(*this, TestContent.GetPackagePath(), MapFilename))
	{
		return true;
	}

	UClass* CubeClass = LoadShapeClass(TEXT("BasicShapes_cube"));
	UTEST_NOT_NULL("The cube mesh class loads", CubeClass);

	// The instance's override, saved with the map.
	FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	UWorld* World = GEditor->GetEditorWorldContext().World();
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("The gym world has entity metadata", WorldMetaData);
	const FName Case09(TEXT("Case09_AddComponent"));
	const UE::EntityMetaData::FEntityMetaDataId CaseStoreEntityId = GymLookup::FindRecord(WorldMetaData->GetStore(), TConstArrayView<FName>(&Case09, 1));
	verse::entity* Instance = CaseStoreEntityId.IsSet() ? Cast<verse::entity>(WorldMetaData->GetStore().GetEntityPath(CaseStoreEntityId).ResolveObject()) : nullptr;
	verse::mesh_component* InstanceMesh = Instance != nullptr ? FindMesh(*Instance) : nullptr;
	UTEST_NOT_NULL("Case09 has its added cube", InstanceMesh);
	const FBoolProperty* CastShadow = FindBoolProperty(*InstanceMesh, TEXT("CastShadow"));
	UTEST_NOT_NULL("The mesh has a CastShadow property", CastShadow);
	UTEST_TRUE("Case09's cube casts shadows to begin with", InstanceMesh->GetCastShadow());
	UE::EntityMetaData::Tests::Utils::EditLikeDetailsPanel(*CastShadow, [&]() { InstanceMesh->SetCastShadow(false); }, *InstanceMesh);
	const FName InstanceMeshName = InstanceMesh->GetFName();
	// The map package is saved alone, without its entity packages: the map then names the entity package of AddedAfterMapSave, the child
	// Prefab_LateChild gained after the gym saved the map (Case43_UnsavedPrefabChild), which is not on disk, and loading the map back for
	// the comparison logs once that its override cannot be applied
	AddExpectedMessagePlain(TEXT("Force loading an external object outside of dynamic imports"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("SkipPackage"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("Could not load external asset"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	UTEST_TRUE("The map was saved with Case09's override", UEditorLoadingAndSavingUtils::SavePackages({ World->GetPackage() }, /*bOnlyDirty*/ false));

	// The prefab's cube, added afterwards and saved alone.
	UEntityPrefab* Prefab = LoadObject<UEntityPrefab>(nullptr, *UE::EntityMetaData::Tests::Content::GymPrefabPath(TestContent.GetPackagePath(), TEXT("Prefab_Base")));
	UTEST_NOT_NULL("Prefab_Base loaded", Prefab);
	verse::entity* Template = Prefab != nullptr && Prefab->GeneratedClass != nullptr ? Prefab->GeneratedClass->GetDefaultObject<verse::entity>() : nullptr;
	UTEST_NOT_NULL("Prefab_Base has a template", Template);
	UTEST_NULL("Prefab_Base's root has no mesh to begin with", FindMesh(*Template));
	verse::mesh_component* PrefabMesh = Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(Template, CubeClass));
	UTEST_NOT_NULL("A cube was added to Prefab_Base's root", PrefabMesh);
	AddInfo(FString::Printf(TEXT("Case09's cube is '%s'; the prefab's new cube is '%s'."), *InstanceMeshName.ToString(), *PrefabMesh->GetName()));
	UTEST_EQUAL("The prefab's cube gets the same generated name as Case09's", PrefabMesh->GetFName(), InstanceMeshName);
	PrefabMesh->SetTranslucencySortPriority(5);
	FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
	UTEST_TRUE("Prefab_Base was saved with its cube", UE::EntityMetaData::Tests::Utils::SavePrefab(*Prefab));

	CheckLoadedMeshAgainstMetaData(*this, MapFilename, TConstArrayView<FName>(&Case09, 1), TEXT("Case09"), /*bExpectCastShadow*/ false, /*ExpectTranslucencySortPriority*/ 5);
	return true;
}

/**
 * The same for a child entity: an instance added a child, then its prefab added a child of the same class and name.
 * Loading merges the two as it merges components. The editor gives every new entity a unique name, so this only happens
 * with content authored another way; the test forces the name.
 *
 * Inline02_AddChild of the gym's inline map added a child AddedChild with a cone mesh to an instance of Prefab_Base, saved in the map
 * package. The test turns CastShadow off on that cone and saves the map, then gives Prefab_Base's root a child of the same name with a
 * cone of its own, with a TranslucencySortPriority of 5, saves only the prefab, and loads the map. Expected, live and in the metadata: one
 * mesh on the child, CastShadow off (the instance's override) and TranslucencySortPriority 5 (the prefab's value). The gym is generated in
 * the test's own folder (PrepareGym).
 * @todo_sg_metadata the same with the instance's added child in a package of its own (the main map's Case08_AddEntity): loading lists the
 * merged child twice among the instance's owned entities and asserts in entity::Initialize: applying the external package's Add override
 * appends the child the template already gave the instance (FExternalObjectsOverrideHelper::ApplyTo); run it there once loading merges them
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataStructureRecordSameNameChildTest, UE_ENTITY_METADATA_MANUAL_TESTS ".StructureRecord.SameNameChildEntityMerges", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataStructureRecordSameNameChildTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::StructureRecord;

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("StructureRecordSameNameChild"));
	FString MainMapFilename;
	FString MapFilename;
	if (!UE::EntityMetaData::Tests::Content::PrepareGym(*this, TestContent.GetPackagePath(), MainMapFilename, &MapFilename))
	{
		return true;
	}

	UClass* ConeClass = LoadShapeClass(TEXT("BasicShapes_cone"));
	UTEST_NOT_NULL("The cone mesh class loads", ConeClass);

	FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	UWorld* World = GEditor->GetEditorWorldContext().World();
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("The gym world has entity metadata", WorldMetaData);
	const FName ChildPath[] = { FName(TEXT("Inline02_AddChild")), FName(TEXT("AddedChild")) };
	const UE::EntityMetaData::FEntityMetaDataId ChildStoreEntityId = GymLookup::FindRecord(WorldMetaData->GetStore(), ChildPath);
	verse::entity* AddedChild = ChildStoreEntityId.IsSet() ? Cast<verse::entity>(WorldMetaData->GetStore().GetEntityPath(ChildStoreEntityId).ResolveObject()) : nullptr;
	UTEST_NOT_NULL("Inline02 has its added child", AddedChild);
	verse::mesh_component* ChildMesh = AddedChild != nullptr ? FindMesh(*AddedChild) : nullptr;
	UTEST_NOT_NULL("Inline02 has its added child with a cone", ChildMesh);
	const FBoolProperty* CastShadow = FindBoolProperty(*ChildMesh, TEXT("CastShadow"));
	UTEST_NOT_NULL("The mesh has a CastShadow property", CastShadow);
	UE::EntityMetaData::Tests::Utils::EditLikeDetailsPanel(*CastShadow, [&]() { ChildMesh->SetCastShadow(false); }, *ChildMesh);
	const FName ChildName = AddedChild->GetFName();
	const FName ChildMeshName = ChildMesh->GetFName();
	UTEST_TRUE("The map was saved with Inline02's override", UEditorLoadingAndSavingUtils::SavePackages({ World->GetPackage() }, /*bOnlyDirty*/ false));

	UEntityPrefab* Prefab = LoadObject<UEntityPrefab>(nullptr, *UE::EntityMetaData::Tests::Content::GymPrefabPath(TestContent.GetPackagePath(), TEXT("Prefab_Base")));
	UTEST_NOT_NULL("Prefab_Base loaded", Prefab);
	verse::entity* Template = Prefab != nullptr && Prefab->GeneratedClass != nullptr ? Prefab->GeneratedClass->GetDefaultObject<verse::entity>() : nullptr;
	UTEST_NOT_NULL("Prefab_Base has a template", Template);
	verse::entity* PrefabChild = UE::SceneGraphAPI::CreateEntity(Template, verse::entity::StaticClass(), FName(TEXT("AddedChild")));
	UTEST_NOT_NULL("A child was added to Prefab_Base's root", PrefabChild);
	UTEST_TRUE("The prefab's child takes the name of Inline02's", PrefabChild->Rename(*ChildName.ToString(), nullptr, REN_DontCreateRedirectors | REN_NonTransactional));
	UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(PrefabChild);
	verse::mesh_component* PrefabMesh = Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(PrefabChild, ConeClass));
	UTEST_NOT_NULL("The prefab's child has a cone", PrefabMesh);
	UTEST_EQUAL("The prefab child's cone gets the same generated name as Inline02's", PrefabMesh->GetFName(), ChildMeshName);
	PrefabMesh->SetTranslucencySortPriority(5);
	FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
	UTEST_TRUE("Prefab_Base was saved with its child", UE::EntityMetaData::Tests::Utils::SavePrefab(*Prefab));

	CheckLoadedMeshAgainstMetaData(*this, MapFilename, ChildPath, TEXT("Inline02 child"), /*bExpectCastShadow*/ false, /*ExpectTranslucencySortPriority*/ 5);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
