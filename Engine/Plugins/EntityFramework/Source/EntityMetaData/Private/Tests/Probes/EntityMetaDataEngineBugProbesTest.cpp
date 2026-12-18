// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Algo/AnyOf.h"
#include "Editor.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityClassMetaData.h"
#include "EntityMetaDataPackageScan.h"
#include "Read/EntityMetaDataResolve.h"
#include "Read/EntityMetaDataReadersPrivate.h"
#include "Read/EntityMetaDataResolvePrivate.h"
#include "Read/EntityMetaDataReaders.h"
#include "Read/EntityMetaDataNodeReaders.h"
#include "Read/EntityMetaDataResolvedEntityTree.h"
#include "EntityMetaDataStore.h"
#include "Tests/EntityMetaDataGymLookup.h"
#include "EntityNameHelpers.h"
#include "MetaData/Rules/EntityMetaDataRecordRules.h"
#include "EntityMetaDataTestHooksPrivate.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "Tests/EntityMetaDataReadTestUtils.h"
#include "Tests/Read/EntityMetaDataComposedStoreDescription.h"
#include "EntityPrefab.h"
#include "EntityWorldMetaData.h"
#include "FileHelpers.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "LevelEntity.h"
#include "MetaData/MeshComponentMetaData.h"
#include "Compose/EntityMetaDataCompose.h"
#include "MetaData/MeshComponentMetaDataReaders.h"
#include "MetaData/Record/EntityMetaDataRecordFormatInternal.h"
#include "MeshEntityComponent.h"
#include "Misc/CommandLine.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/Parse.h"
#include "SceneGraphUtil.h"
#include "ScopedTransaction.h"
#include "TransformEntityComponent.h"
#include "UObject/OverridableManager.h"
#include "UObject/OverriddenPropertySet.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/UObjectGlobals.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Component.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "Misc/FileHelper.h"
#include "Misc/ScopeExit.h"
#include "UObject/UObjectIterator.h"
#include "Tests/EntityMetaDataTestContent.h"

namespace UE::EntityMetaData::Tests::EngineBugProbe
{

/** Every test of this file keeps its content in a folder of its own per run (FScopedTestContentFolder), deleted at the end. */

/**
 * The cases where a prefab change leaves a map holding data for a child entity the prefab no longer has.
 *
 * Each case authors a prefab BasePrefab whose template has the child entities entityX (a cube mesh) and entityY (a sphere mesh; case B
 * has no entityY), places an instance of BasePrefab in a map, has the instance change entityX (or add its own child entityW), saves the
 * map, then makes one change to BasePrefab. What loading then shows for the instance (ExpectedLoadedLines):
 * - B: BasePrefab renames entityX to entityX_Renamed; the instance had turned CastShadow off on entityX. Loading shows entityX_Renamed
 *   with CastShadow on (the instance's override is lost with the rename).
 * - C: BasePrefab moves entityX under entityY; the instance had turned CastShadow off on entityX. Loading shows entityY/entityX with
 *   CastShadow on (the instance's override is lost with the move).
 * - D: BasePrefab deletes entityX; the instance had turned CastShadow off on entityX. Loading shows only entityY (entityX is gone,
 *   and the override with it).
 * - W: BasePrefab deletes entityY; the instance had added its own child entityW and turned CastShadow off on entityW, had added a
 *   child entityE with no component at all, and had left entityY alone. Loading shows entityX, entityW with CastShadow off and entityE
 *   (the children the instance added are kept), and no entityY.
 */
static const TCHAR* const ChildCases[] = { TEXT("B"), TEXT("C"), TEXT("D"), TEXT("W") };

/**
 * The cases where a prefab change leaves a map holding data for a component the prefab no longer has. Same prefab BasePrefab
 * (child entities entityX and entityY) and map instance of BasePrefab as ChildCases, then one change to BasePrefab:
 * - K: BasePrefab removes entityX's mesh component; the instance had turned CastShadow off on that mesh component. Loading shows
 *   entityX with no mesh (the override is gone with the component).
 * - R: entityX's mesh component is named Chimney, and the instance deleted the Chimney component. Then BasePrefab removes the
 *   Chimney component and gives entityX a child entity named Chimney. Loading creates the child entity Chimney (the instance deleted
 *   a component, not a child entity). A removal is matched against objects of the removal's own kind; a name alone would also hide
 *   the child entity.
 */
static const TCHAR* const ComponentCases[] = { TEXT("K"), TEXT("R") };

static bool IsComponentCase(const TCHAR* InCase)
{
	return FCString::Strcmp(InCase, TEXT("K")) == 0 || FCString::Strcmp(InCase, TEXT("R")) == 0;
}

/**
 * The cases where the instance, not the prefab, changes a child entity the instance inherited, while the instance saves its owned
 * entities in their own packages (one file per entity). Same prefab BasePrefab (child entities entityX and entityY) as ChildCases, with
 * the owned entities of the map's instance of BasePrefab external. What loading then shows for the instance (ExpectedLoadedLines):
 * - O: the instance deletes entityX, inherited from BasePrefab, and the editor saves what the deletion dirtied. The engine records
 *   such a removal in a placeholder package next to the children's packages
 *   (FExternalObjectsOverrideHelper::CreateExternalRemoveObjectPackage), not in the instance's own package: the save writes
 *   <instance>/entityX_removed, the only package in the map's entity folder. Loading shows only entityY (the placeholder removes
 *   entityX).
 * - P: the same deletion is saved, then undone, and the editor saves again. The session shows entityX back, but the
 *   placeholder package stays on disk (the undo dirties it, the save keeps it), so loading shows only entityY: see
 *   KEB_UndoneExternalChildRemovalKeptOnDisk in EntityMetaDataKnownEngineBehaviors.h.
 * - Q: the deletion is saved, then the instance stops saving its owned entities in their own packages ("Save Entities As
 *   Internal Files", outside any transaction, as the entity's context menu does), and the editor saves again. That step dirties the
 *   map and the placeholder package, and the save deletes the placeholder package (the entity folder is then empty); the map holds
 *   the owned entities without entityX. Loading shows only entityY: see KEB_RemovalPlaceholderCountsOnlyWhenExternal.
 * - V: as Q, then the deletion is undone and the editor saves again: the undo dirties the map only, and the instance's own package
 *   has entityX again; no placeholder package is on disk. Loading shows entityX and entityY. The undo also brings the "external"
 *   flag back without RF_HasDynamicImports, and the map then fails to save (KEB_UndoAfterInternalizeLeavesOwnerUnsavable), so the
 *   owned entities are made internal again before saving (MakeInternalAfterUndo).
 * - U: as V, then the instance saves its owned entities in their own packages again, and the editor saves again: the save writes
 *   the packages of entityX and entityY, the only packages in the entity folder (no placeholder is left to count again). Loading
 *   shows entityX and entityY.
 */
static const TCHAR* const OwnedEntityCases[] = { TEXT("O"), TEXT("P"), TEXT("Q"), TEXT("V"), TEXT("U") };

static bool IsOwnedEntityCase(const TCHAR* InCase)
{
	return Algo::AnyOf(OwnedEntityCases, [InCase](const TCHAR* Owned) { return FCString::Strcmp(InCase, Owned) == 0; });
}

/** Whether the owned entity case stops saving the owned entities in their own packages after the deletion was saved. */
static bool IsInternalAfterRemovalCase(const TCHAR* InCase)
{
	return FCString::Strcmp(InCase, TEXT("Q")) == 0 || FCString::Strcmp(InCase, TEXT("V")) == 0 || FCString::Strcmp(InCase, TEXT("U")) == 0;
}

/**
 * Whether the owned entity case undoes the deletion after saving the deletion; with the owned entities still external, the session
 * shows the child back and loading does not (KEB_UndoneExternalChildRemovalKeptOnDisk).
 */
static bool IsReAddCase(const TCHAR* InCase)
{
	return FCString::Strcmp(InCase, TEXT("P")) == 0 || FCString::Strcmp(InCase, TEXT("V")) == 0 || FCString::Strcmp(InCase, TEXT("U")) == 0;
}

/** Whether the owned entity case saves the owned entities in their own packages again after the undo was saved. */
static bool IsReExternalizedCase(const TCHAR* InCase)
{
	return FCString::Strcmp(InCase, TEXT("U")) == 0;
}

/**
 * The known engine behavior of the catalog (EntityMetaDataKnownEngineBehaviors.h) a probe case depends on, or null for the
 * component cases (ComponentCases), which no catalog entry describes: the behavior of a component case is the case's own description.
 * - ChildCases: the prefab's child gone, KEB_InheritedChildNeedsTemplateChild.
 * - O: the deletion recorded in a removal placeholder while the owned entities are external,
 *   KEB_RemovalPlaceholderCountsOnlyWhenExternal.
 * - P: the undone deletion's placeholder kept on disk, KEB_UndoneExternalChildRemovalKeptOnDisk.
 * - Q, V, U: the owned entities made internal after the deletion was saved (the save deletes the placeholder),
 *   KEB_RemovalPlaceholderCountsOnlyWhenExternal.
 */
static const TCHAR* EngineBehaviorForCase(const TCHAR* InCase)
{
	if (IsComponentCase(InCase))
	{
		return nullptr;
	}
	if (!IsOwnedEntityCase(InCase))
	{
		return TEXT("KEB_InheritedChildNeedsTemplateChild");
	}
	return IsReAddCase(InCase) && !IsInternalAfterRemovalCase(InCase) ? TEXT("KEB_UndoneExternalChildRemovalKeptOnDisk") : TEXT("KEB_RemovalPlaceholderCountsOnlyWhenExternal");
}

/** Name of entityX's mesh component in case R, which a child entity of entityX takes once the component is gone. */
static const TCHAR* const ReusedName = TEXT("Chimney");

static FString CasePackage(const TCHAR* InFolder, const TCHAR* InCase, const TCHAR* InSuffix)
{
	return FString::Printf(TEXT("%s/Bug%s_%s"), InFolder, InCase, InSuffix);
}

static FString AssetNameOf(const FString& InPackage)
{
	return FPackageName::GetShortName(InPackage);
}

static UClass* LoadShapeClass(const TCHAR* InShapeName)
{
	return LoadClass<verse::mesh_component>(nullptr, *FString::Printf(TEXT("/VerseEngineAssets/_Verse/VNI/VerseEngineAssets.%s"), InShapeName));
}

static verse::entity* AddShapeChild(const TCHAR* InNamePrefix, const TCHAR* InShapeName, verse::entity& InOutParent)
{
	verse::entity* Child = UE::SceneGraphAPI::CreateEntity(&InOutParent, verse::entity::StaticClass(), FName(InNamePrefix));
	if (Child != nullptr)
	{
		UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Child);
		if (UClass* ShapeClass = LoadShapeClass(InShapeName))
		{
			UE::SceneGraphAPI::CreateComponent(Child, ShapeClass);
		}
	}
	return Child;
}

static verse::entity* FindChildByBaseName(const verse::entity& InParent, const TCHAR* InBaseName)
{
	for (TNonNullPtr<verse::entity> Child : InParent.GetEntities())
	{
		if (UE::EntityNameHelpers::GetEntityNameWithoutGuid(Child->GetFName()) == FName(InBaseName))
		{
			return Child;
		}
	}
	return nullptr;
}


/** Turns CastShadow off on an entity's mesh the way the details panel does, so it is an override. */
static bool OverrideCastShadow(verse::entity& InOutEntity)
{
	verse::mesh_component* Mesh = Tests::Utils::FindMeshComponent(InOutEntity);
	const FProperty* CastShadow = Mesh != nullptr ? UE::EntityMetaData::Tests::Utils::FindByVerseName(Mesh->GetClass(), TEXT("CastShadow")) : nullptr;
	if (Mesh == nullptr || CastShadow == nullptr)
	{
		return false;
	}
	Tests::Utils::EditLikeDetailsPanel(*CastShadow, [Mesh]() { Mesh->SetCastShadow(false); }, *Mesh);
	return true;
}

static UEntityPrefab* LoadPrefab(const FString& InPackage)
{
	return LoadObject<UEntityPrefab>(nullptr, *FString::Printf(TEXT("%s.%s"), *InPackage, *AssetNameOf(InPackage)));
}

static verse::entity* GetTemplate(const FString& InPackage)
{
	UEntityPrefab* Prefab = LoadPrefab(InPackage);
	return Prefab != nullptr && Prefab->GeneratedClass != nullptr ? Prefab->GeneratedClass->GetDefaultObject<verse::entity>() : nullptr;
}

/** Loads the prefab saved in the package InPackage (a long package name) and saves it (Utils::SavePrefab). */
static bool SavePrefabAt(const FString& InPackage)
{
	UEntityPrefab* Prefab = LoadPrefab(InPackage);
	if (Prefab == nullptr)
	{
		return false;
	}
	return Tests::Utils::SavePrefab(*Prefab);
}

/**
 * One line per entity of a live tree, InEntity first, each named by InPath and the base names (without the unique suffix) of the entities
 * from InEntity down to that entity: "<path>: mesh <class> CastShadow <0|1>", or "<path>: no mesh".
 */
static void DescribeLiveTree(const verse::entity& InEntity, const FString& InPath, TArray<FString>& OutLines)
{
	const verse::mesh_component* Mesh = Tests::Utils::FindMeshComponent(InEntity);
	OutLines.Add(FString::Printf(TEXT("%s: %s"), *InPath, Mesh != nullptr ? *FString::Printf(TEXT("mesh %s CastShadow %d"), *Mesh->GetClass()->GetName(), Mesh->GetCastShadow()) : TEXT("no mesh")));
	for (TNonNullPtr<verse::entity> Child : InEntity.GetEntities())
	{
		DescribeLiveTree(*Child, InPath / UE::EntityNameHelpers::GetEntityNameWithoutGuid(Child->GetFName()).ToString(), OutLines);
	}
}

/**
 * The same lines for what the metadata resolves: the entity tree a consumer enumerates (the node InNode of InTree and its descendants), with
 * the visualization built from each record.
 */
static void DescribeMetaDataNodes(const UE::EntityMetaData::Read::FResolvedEntityTree& InTree, UE::EntityMetaData::Read::FResolvedEntityId InNode, const FString& InPath, TArray<FString>& OutLines)
{
	const UE::EntityMetaData::FMetaDataUseScope UseScope;
	const FEntityMetaDataComposedRecord* Record = UE::EntityMetaData::Read::FindComposedRecord(InTree, InNode);
	FEntityMetaDataMeshComponentValues Visualization;
	const bool bHasMesh = Record != nullptr && UE::EntityMetaData::Read::BuildMeshComponentValues(*Record, Visualization);
	FString MeshClass;
	if (bHasMesh && Record != nullptr)
	{
		MeshClass = UE::EntityMetaData::Tests::Utils::GetMeshComponentClassOfRecord(*Record).GetAssetName().ToString();
	}
	OutLines.Add(FString::Printf(TEXT("%s: %s"), *InPath, bHasMesh ? *FString::Printf(TEXT("mesh %s CastShadow %d"), *MeshClass, int32(Visualization.CastShadow)) : TEXT("no mesh")));

	InTree.ForEachChild(InNode, [&InTree, &InPath, &OutLines](UE::EntityMetaData::Read::FResolvedEntityId Child)
	{
		// The last component of the entity's path (its name), without its unique suffix.
		const FString ChildName = UE::EntityNameHelpers::GetEntityNameWithoutGuid(InTree.GetName(Child)).ToString();
		DescribeMetaDataNodes(InTree, Child, InPath / ChildName, OutLines);
	});
}

/**
 * DescribeMetaDataNodes for the record InStoreEntityId of InStore and its descendants, read through a resolved entity tree of InStore. A record
 * loading does not create has no node: one line "<path>: not in the resolved tree".
 */
static void DescribeMetaDataTree(const UE::EntityMetaData::FEntityMetaDataStore& InStore, UE::EntityMetaData::FEntityMetaDataId InStoreEntityId, const FString& InPath, UEntityClassMetaData* InClassMetaData, TArray<FString>& OutLines)
{
	const TUniquePtr<UE::EntityMetaData::Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(InStore, InClassMetaData);
	const UE::EntityMetaData::Read::FResolvedEntityId Node = Tree->FindByStoreEntity(InStoreEntityId);
	if (!Node.IsSet())
	{
		OutLines.Add(FString::Printf(TEXT("%s: not in the resolved tree"), *InPath));
		return;
	}
	DescribeMetaDataNodes(*Tree, Node, InPath, OutLines);
}

/** Reports two trees (their lines sorted) and returns whether the two trees agree; with bInRequireEqual, a disagreement also fails the test. */
static bool CompareTrees(FAutomationTestBase& InTest, const FString& InLabel, const TCHAR* InLeftName, TArray<FString> InLeft, const TCHAR* InRightName, TArray<FString> InRight, bool bInRequireEqual)
{
	InLeft.Sort();
	InRight.Sort();
	InTest.AddInfo(FString::Printf(TEXT("[%s] %s: %s"), *InLabel, InLeftName, *FString::Join(InLeft, TEXT(" | "))));
	InTest.AddInfo(FString::Printf(TEXT("[%s] %s: %s"), *InLabel, InRightName, *FString::Join(InRight, TEXT(" | "))));
	const bool bEqual = InLeft == InRight;
	InTest.AddInfo(FString::Printf(TEXT("[%s] %s"), *InLabel, bEqual ? TEXT("AGREE") : TEXT("DISAGREE")));
	if (bInRequireEqual)
	{
		InTest.TestTrue(FString::Printf(TEXT("[%s] the %s shows what the %s shows"), *InLabel, InRightName, InLeftName), bEqual);
	}
	return bEqual;
}

/**
 * Authors in InOutWorld a root entity ProbeRoot with one child entity per entry of InChildren (base name, shape), and makes ProbeRoot into
 * the prefab saved at InPackage, which replaces ProbeRoot with an instance of the prefab. With InXMeshName set, entityX's mesh component is
 * renamed to InXMeshName.
 */
static UEntityPrefab* AuthorBasePrefab(UWorld& InOutWorld, const FString& InPackage, TConstArrayView<TPair<const TCHAR*, const TCHAR*>> InChildren, const TCHAR* InXMeshName = nullptr)
{
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(InOutWorld.PersistentLevel)->GetLevelEntity();
	verse::entity* Root = UE::SceneGraphAPI::CreateEntity(LevelRoot, verse::entity::StaticClass(), FName(TEXT("ProbeRoot")));
	UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Root);
	for (const TPair<const TCHAR*, const TCHAR*>& Child : InChildren)
	{
		verse::entity* Added = AddShapeChild(Child.Key, Child.Value, *Root);
		verse::mesh_component* Mesh = Added != nullptr ? Tests::Utils::FindMeshComponent(*Added) : nullptr;
		if (InXMeshName != nullptr && Mesh != nullptr && FCString::Strcmp(Child.Key, TEXT("entityX")) == 0)
		{
			Mesh->Rename(InXMeshName, nullptr, REN_DontCreateRedirectors | REN_NonTransactional);
		}
	}
	UEntityPrefab* Prefab = UE::SceneGraphUtil::CreateEmptyPrefab(AssetNameOf(InPackage), InPackage);
	return Prefab != nullptr && UE::SceneGraphUtil::CreatePrefabFromEntity(Root, Prefab) != nullptr ? Prefab : nullptr;
}

static verse::entity* PlaceInstance(UWorld& InOutWorld, UClass& InPrefabClass, const FString& InName)
{
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(InOutWorld.PersistentLevel)->GetLevelEntity();
	return UE::SceneGraphAPI::CreateEntity(LevelRoot, &InPrefabClass, FName(*InName));
}

/**
 * Authors one of ChildCases or ComponentCases in InFolder: the prefab BasePrefab, and a saved map with an instance of BasePrefab that
 * changed entityX (or added entityW and entityE, case W) as the case describes.
 */
static bool AuthorChildCase(FAutomationTestBase& InTest, const TCHAR* InFolder, const TCHAR* InCase)
{
	const bool bHasY = FCString::Strcmp(InCase, TEXT("B")) != 0;
	const bool bW = FCString::Strcmp(InCase, TEXT("W")) == 0;
	const bool bR = FCString::Strcmp(InCase, TEXT("R")) == 0;

	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	TArray<TPair<const TCHAR*, const TCHAR*>> Children = { { TEXT("entityX"), TEXT("BasicShapes_cube") } };
	if (bHasY)
	{
		Children.Add({ TEXT("entityY"), TEXT("BasicShapes_sphere") });
	}
	UEntityPrefab* Base = AuthorBasePrefab(*World, CasePackage(InFolder, InCase, TEXT("Base")), Children, bR ? ReusedName : nullptr);
	if (!InTest.TestNotNull(FString::Printf(TEXT("[%s] BasePrefab was authored"), InCase), Base))
	{
		return false;
	}

	verse::entity* Instance = PlaceInstance(*World, *Base->GeneratedClass.Get(), FString::Printf(TEXT("Bug%s_Instance"), InCase));
	verse::entity* Touched = nullptr;
	if (Instance != nullptr)
	{
		Touched = bW ? AddShapeChild(TEXT("entityW"), TEXT("BasicShapes_cube"), *Instance) : FindChildByBaseName(*Instance, TEXT("entityX"));
	}
	if (bR)
	{
		verse::mesh_component* Mesh = Touched != nullptr ? Tests::Utils::FindMeshComponent(*Touched) : nullptr;
		if (!InTest.TestTrue(FString::Printf(TEXT("[%s] the instance deleted entityX's mesh component, named %s"), InCase, ReusedName), Mesh != nullptr && Mesh->GetFName() == FName(ReusedName) && UE::SceneGraphAPI::RemoveComponent(Touched, Mesh)))
		{
			return false;
		}
	}
	else if (!InTest.TestTrue(FString::Printf(TEXT("[%s] the instance turned CastShadow off on %s"), InCase, bW ? TEXT("its own entityW") : TEXT("entityX")), Touched != nullptr && OverrideCastShadow(*Touched)))
	{
		return false;
	}

	// Case W also adds entityE, a child entity with nothing in it: entityE's record holds no value, only the flag that entityE was
	// created at this level (the map). CreateEntity never returns null.
	if (bW)
	{
		UE::SceneGraphAPI::CreateEntity(Instance, verse::entity::StaticClass(), FName(TEXT("entityE")));
	}

	return InTest.TestTrue(FString::Printf(TEXT("[%s] the map was saved"), InCase), UEditorLoadingAndSavingUtils::SaveMap(World, CasePackage(InFolder, InCase, TEXT("Map"))))
		&& InTest.TestTrue(FString::Printf(TEXT("[%s] the prefab was saved"), InCase), Tests::Utils::SavePrefab(*Base));
}

/**
 * Authors one of OwnedEntityCases in InFolder: the prefab BasePrefab (child entities entityX and entityY), and a saved map with an
 * instance of BasePrefab whose owned entities are saved in their own packages and which changed nothing.
 */
static bool AuthorOwnedEntityCase(FAutomationTestBase& InTest, const TCHAR* InFolder, const TCHAR* InCase)
{
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	const TPair<const TCHAR*, const TCHAR*> Children[] = { { TEXT("entityX"), TEXT("BasicShapes_cube") }, { TEXT("entityY"), TEXT("BasicShapes_sphere") } };
	UEntityPrefab* Base = AuthorBasePrefab(*World, CasePackage(InFolder, InCase, TEXT("Base")), Children);
	if (!InTest.TestNotNull(FString::Printf(TEXT("[%s] BasePrefab was authored"), InCase), Base))
	{
		return false;
	}

	verse::entity* Instance = PlaceInstance(*World, *Base->GeneratedClass.Get(), FString::Printf(TEXT("Bug%s_Instance"), InCase));
	if (!InTest.TestNotNull(FString::Printf(TEXT("[%s] the instance was placed"), InCase), Instance))
	{
		return false;
	}
	UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(Instance, true);
	InTest.TestTrue(FString::Printf(TEXT("[%s] the instance saves its owned entities in their own packages"), InCase), Instance->GetSaveOwnedEntitiesAsExternalFiles());

	return InTest.TestTrue(FString::Printf(TEXT("[%s] the map was saved"), InCase), UEditorLoadingAndSavingUtils::SaveMap(World, CasePackage(InFolder, InCase, TEXT("Map"))))
		&& InTest.TestTrue(FString::Printf(TEXT("[%s] the prefab was saved"), InCase), Tests::Utils::SavePrefab(*Base));
}

/**
 * Reports the names of every dirty package under InLabel, then saves, as Save All writes them, the dirty packages the test owns
 * (SaveOwnedDirtyPackages with the map's folder: the packages of that folder and their external packages); never a package of other
 * content left dirty in memory. SaveDirtyPackages is not used: SaveDirtyPackages would ask where to put a package never saved before.
 * Then reports which removal placeholder packages are on disk in the map's entity folder, and how many packages that folder holds.
 */
static bool SaveDirtyPackagesAndReport(FAutomationTestBase& InTest, const FString& InLabel, const FString& InMapFilename)
{
	FString MapPackage;
	if (!InTest.TestTrue(FString::Printf(TEXT("[%s] the map file names a package"), *InLabel), FPackageName::TryConvertFilenameToLongPackageName(InMapFilename, MapPackage)))
	{
		return false;
	}
	const FString MapFolder = FPackageName::GetLongPackagePath(MapPackage);

	TArray<UPackage*> Dirty;
	FEditorFileUtils::GetDirtyWorldPackages(Dirty);
	FEditorFileUtils::GetDirtyContentPackages(Dirty);
	TArray<FString> DirtyNames;
	for (const UPackage* Package : Dirty)
	{
		DirtyNames.Add(Package->GetName());
	}
	DirtyNames.Sort();
	InTest.AddInfo(FString::Printf(TEXT("[%s] dirty packages: %s"), *InLabel, *FString::Join(DirtyNames, TEXT(", "))));

	// Not one SavePackages of the list above: a world's save can delete and collect an external package listed after it (see SaveOwnedDirtyPackages)
	const bool bSaved = UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ MapFolder }, /*bInSaveMapPackages*/ true);

	TArray<FString> Placeholders;
	IFileManager::Get().FindFilesRecursive(Placeholders, *FPaths::ChangeExtension(InMapFilename, TEXT("")), TEXT("*_removed*"), /*Files*/ true, /*Directories*/ false);
	InTest.AddInfo(FString::Printf(TEXT("[%s] removal placeholder packages on disk: %s"), *InLabel, Placeholders.IsEmpty() ? TEXT("none") : *FString::Join(Placeholders, TEXT(", "))));
	TArray<FString> EntityPackages;
	IFileManager::Get().FindFilesRecursive(EntityPackages, *FPaths::ChangeExtension(InMapFilename, TEXT("")), TEXT("*.uasset"), /*Files*/ true, /*Directories*/ false);
	InTest.AddInfo(FString::Printf(TEXT("[%s] packages in the map's entity folder: %d"), *InLabel, EntityPackages.Num()));
	return bSaved;
}

/**
 * After undoing a deletion that was saved before the owned entities were made internal: the undo restores the "external"
 * flag recorded with the deletion but not RF_HasDynamicImports, which the entity checks when the entity saves, and the map then
 * fails to save (KEB_UndoAfterInternalizeLeavesOwnerUnsavable). Making the owned entities internal again gives the state a user
 * reaches after fixing the map. Reports an error when the undo stops leaving that inconsistency.
 */
static void MakeInternalAfterUndo(FAutomationTestBase& InTest, const TCHAR* InCase, verse::entity& InOutInstance)
{
	const bool bExternal = InOutInstance.GetSaveOwnedEntitiesAsExternalFiles();
	const bool bDynamicImports = InOutInstance.HasAnyFlags(RF_HasDynamicImports);
	InTest.AddInfo(FString::Printf(TEXT("[%s] after the undo: owned entities external %d, dynamic imports %d"), InCase, bExternal ? 1 : 0, bDynamicImports ? 1 : 0));
	if (!bExternal || bDynamicImports)
	{
		InTest.AddError(FString::Printf(TEXT("[%s] Known engine behavior KEB_UndoAfterInternalizeLeavesOwnerUnsavable changed: see EntityMetaDataKnownEngineBehaviors.h"), InCase));
	}
	UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(&InOutInstance, false);
}

/**
 * Makes the change of one of OwnedEntityCases in a fresh editor: loads the map, deletes the instance's inherited entityX
 * the way the editor does, and saves the dirty packages the way Save All does; then, per case, makes the owned entities
 * internal, undoes the deletion and makes the owned entities external again, saving after each step. Reports which packages each
 * step dirtied and which removal placeholder packages are on disk after each step.
 */
static bool EditOwnedEntityCase(FAutomationTestBase& InTest, const TCHAR* InFolder, const TCHAR* InCase)
{
	const FString MapPackage = CasePackage(InFolder, InCase, TEXT("Map"));
	FString MapFilename;
	if (!InTest.TestTrue(FString::Printf(TEXT("[%s] the map exists"), InCase), FPackageName::DoesPackageExist(MapPackage, &MapFilename)))
	{
		return false;
	}
	FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	UWorld* World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = nullptr;
	if (World != nullptr)
	{
		LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	}
	verse::entity* Instance = LevelRoot != nullptr ? FindChildByBaseName(*LevelRoot, *FString::Printf(TEXT("Bug%s_Instance"), InCase)) : nullptr;
	verse::entity* X = Instance != nullptr ? FindChildByBaseName(*Instance, TEXT("entityX")) : nullptr;
	if (!InTest.TestNotNull(FString::Printf(TEXT("[%s] the instance is loaded"), InCase), Instance) || !InTest.TestNotNull(FString::Printf(TEXT("[%s] the instance and its entityX are loaded"), InCase), X))
	{
		return false;
	}
	InTest.AddInfo(FString::Printf(TEXT("[%s] before the deletion: instance owned entities external %d, entityX in its own package %d (%s)"), InCase, Instance->GetSaveOwnedEntitiesAsExternalFiles(), X->IsPackageExternal(), *X->GetPackage()->GetName()));

	bool bRemoved = false;
	{
		const FScopedTransaction Transaction(NSLOCTEXT("EngineBugProbe", "DeleteInherited", "Delete inherited entity"));
		bRemoved = UE::SceneGraphAPI::RemoveOwnedEntity(Instance, X);
	}
	if (!InTest.TestTrue(FString::Printf(TEXT("[%s] the instance deleted entityX"), InCase), bRemoved))
	{
		return false;
	}

	if (!InTest.TestTrue(FString::Printf(TEXT("[%s] the deletion was saved"), InCase), SaveDirtyPackagesAndReport(InTest, FString::Printf(TEXT("%s deletion"), InCase), MapFilename)))
	{
		return false;
	}
	if (IsInternalAfterRemovalCase(InCase))
	{
		// Outside any transaction, as the entity's context menu does, so that an undo afterwards undoes the deletion.
		UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(Instance, false);
		if (!InTest.TestFalse(FString::Printf(TEXT("[%s] the instance saves its owned entities in its own package"), InCase), Instance->GetSaveOwnedEntitiesAsExternalFiles())
			|| !InTest.TestTrue(FString::Printf(TEXT("[%s] the owned entities were made internal and saved"), InCase), SaveDirtyPackagesAndReport(InTest, FString::Printf(TEXT("%s internal"), InCase), MapFilename)))
		{
			return false;
		}
	}
	if (!IsReAddCase(InCase))
	{
		return true;
	}

	if (!InTest.TestTrue(FString::Printf(TEXT("[%s] the deletion was undone"), InCase), GEditor->UndoTransaction()))
	{
		return false;
	}
	InTest.TestNotNull(FString::Printf(TEXT("[%s] entityX is back on the instance"), InCase), FindChildByBaseName(*Instance, TEXT("entityX")));
	if (IsInternalAfterRemovalCase(InCase))
	{
		MakeInternalAfterUndo(InTest, InCase, *Instance);
	}
	if (!InTest.TestTrue(FString::Printf(TEXT("[%s] the undo was saved"), InCase), SaveDirtyPackagesAndReport(InTest, FString::Printf(TEXT("%s undo"), InCase), MapFilename)))
	{
		return false;
	}
	if (IsReExternalizedCase(InCase))
	{
		UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(Instance, true);
		return InTest.TestTrue(FString::Printf(TEXT("[%s] the owned entities were made external again and saved"), InCase), SaveDirtyPackagesAndReport(InTest, FString::Printf(TEXT("%s external"), InCase), MapFilename));
	}
	return true;
}

/** Makes the change of one of ChildCases or ComponentCases to BasePrefab, then compiles and saves BasePrefab; the map is not saved again. */
static bool EditChildCase(FAutomationTestBase& InTest, const TCHAR* InFolder, const TCHAR* InCase)
{
	const FString BasePackage = CasePackage(InFolder, InCase, TEXT("Base"));
	verse::entity* Template = GetTemplate(BasePackage);
	verse::entity* X = Template != nullptr ? FindChildByBaseName(*Template, TEXT("entityX")) : nullptr;
	verse::entity* Y = Template != nullptr ? FindChildByBaseName(*Template, TEXT("entityY")) : nullptr;

	bool bEdited = false;
	if (FCString::Strcmp(InCase, TEXT("B")) == 0)
	{
		bEdited = X != nullptr && UE::SceneGraphUtil::RenameEntity(X, TEXT("entityX_Renamed"));
	}
	else if (FCString::Strcmp(InCase, TEXT("C")) == 0)
	{
		const FScopedTransaction Transaction(NSLOCTEXT("EngineBugProbe", "Move", "Move entity"));
		bEdited = X != nullptr && Y != nullptr && UE::SceneGraphAPI::AddEntity(Y, X);
	}
	else if (FCString::Strcmp(InCase, TEXT("D")) == 0)
	{
		bEdited = X != nullptr && UE::SceneGraphAPI::RemoveOwnedEntity(Template, X);
	}
	else if (FCString::Strcmp(InCase, TEXT("R")) == 0)
	{
		// The mesh component is removed (and moved to the transient package) first, so that the name Chimney is free for the child entity.
		verse::mesh_component* Mesh = X != nullptr ? Tests::Utils::FindMeshComponent(*X) : nullptr;
		if (Mesh != nullptr && UE::SceneGraphAPI::RemoveComponent(X, Mesh))
		{
			Mesh->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_NonTransactional);
			verse::entity* Child = UE::SceneGraphAPI::CreateEntity(X, verse::entity::StaticClass(), FName(ReusedName));
			UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Child);
			bEdited = Child->Rename(ReusedName, nullptr, REN_DontCreateRedirectors | REN_NonTransactional);
		}
	}
	else if (IsComponentCase(InCase))
	{
		verse::mesh_component* Mesh = X != nullptr ? Tests::Utils::FindMeshComponent(*X) : nullptr;
		bEdited = Mesh != nullptr && UE::SceneGraphAPI::RemoveComponent(X, Mesh);
	}
	else
	{
		bEdited = Y != nullptr && UE::SceneGraphAPI::RemoveOwnedEntity(Template, Y);
	}

	return InTest.TestTrue(FString::Printf(TEXT("[%s] BasePrefab was changed"), InCase), bEdited)
		&& InTest.TestTrue(FString::Printf(TEXT("[%s] BasePrefab was saved"), InCase), SavePrefabAt(BasePackage));
}

/**
 * What loading shows for the instance of a probe case (ChildCases, ComponentCases, OwnedEntityCases) after the change, as measured
 * with this probe's Check step after an editor restart: the prefab's current children, the instance's overrides on a child the
 * prefab no longer has gone with that child, and a child the instance added kept.
 *
 * Example - case D, where BasePrefab deleted entityX after the instance had turned CastShadow off on entityX: "Instance: no mesh"
 * and "Instance/entityY: mesh BasicShapes_sphere CastShadow 1" (entityX is gone, and the instance's override with entityX).
 */
static TArray<FString> ExpectedLoadedLines(const TCHAR* InCase)
{
	if (FCString::Strcmp(InCase, TEXT("B")) == 0)
	{
		return { TEXT("Instance: no mesh"), TEXT("Instance/entityX_Renamed: mesh BasicShapes_cube CastShadow 1") };
	}
	if (FCString::Strcmp(InCase, TEXT("C")) == 0)
	{
		return { TEXT("Instance: no mesh"), TEXT("Instance/entityY: mesh BasicShapes_sphere CastShadow 1"), TEXT("Instance/entityY/entityX: mesh BasicShapes_cube CastShadow 1") };
	}
	if (FCString::Strcmp(InCase, TEXT("V")) == 0 || FCString::Strcmp(InCase, TEXT("U")) == 0)
	{
		return { TEXT("Instance: no mesh"), TEXT("Instance/entityX: mesh BasicShapes_cube CastShadow 1"), TEXT("Instance/entityY: mesh BasicShapes_sphere CastShadow 1") };
	}
	if (FCString::Strcmp(InCase, TEXT("D")) == 0 || IsOwnedEntityCase(InCase))
	{
		return { TEXT("Instance: no mesh"), TEXT("Instance/entityY: mesh BasicShapes_sphere CastShadow 1") };
	}
	if (FCString::Strcmp(InCase, TEXT("R")) == 0)
	{
		return { TEXT("Instance: no mesh"), TEXT("Instance/entityX: no mesh"), FString::Printf(TEXT("Instance/entityX/%s: no mesh"), ReusedName), TEXT("Instance/entityY: mesh BasicShapes_sphere CastShadow 1") };
	}
	if (IsComponentCase(InCase))
	{
		return { TEXT("Instance: no mesh"), TEXT("Instance/entityX: no mesh"), TEXT("Instance/entityY: mesh BasicShapes_sphere CastShadow 1") };
	}
	return { TEXT("Instance: no mesh"), TEXT("Instance/entityX: mesh BasicShapes_cube CastShadow 1"), TEXT("Instance/entityW: mesh BasicShapes_cube CastShadow 0"), TEXT("Instance/entityE: no mesh") };
}

/**
 * Loads the map of one probe case (ChildCases, ComponentCases, OwnedEntityCases) and compares what the metadata resolves for the
 * instance with what loading shows (bInLiveIsLoad: the map was loaded by a fresh editor, so the live tree is what loading gives) or
 * with what loading was measured to show (ExpectedLoadedLines; the live tree is then only reported). Also checks that the record
 * the map still holds for the lost child (entityX, or entityY in case W) is flagged TemplateChildMissing, that the children the
 * instance added in case W (entityW, and entityE, which has nothing in it) are not flagged, and that the map's level root, which
 * overrides nothing, still has its record.
 */
static void CheckChildCase(FAutomationTestBase& InTest, const TCHAR* InFolder, const TCHAR* InCase, bool bInLiveIsLoad)
{
	using namespace UE::EntityMetaData;

	FString MapFilename;
	if (!InTest.TestTrue(FString::Printf(TEXT("[%s] the map exists"), InCase), FPackageName::DoesPackageExist(CasePackage(InFolder, InCase, TEXT("Map")), &MapFilename)))
	{
		return;
	}
	FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	UWorld* World = GEditor->GetEditorWorldContext().World();
	UEntityWorldMetaData* WorldMetaData = World != nullptr ? UEntityWorldMetaData::Get(World) : nullptr;
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	if (!InTest.TestNotNull(FString::Printf(TEXT("[%s] the map has world entity metadata"), InCase), WorldMetaData) || !InTest.TestNotNull(FString::Printf(TEXT("[%s] the map has entity metadata"), InCase), ClassMetaData))
	{
		return;
	}
	WorldMetaData->Refresh();
	const FEntityMetaDataStore& Store = WorldMetaData->GetStore();

	const FName InstanceName(*FString::Printf(TEXT("Bug%s_Instance"), InCase));
	const UE::EntityMetaData::FEntityMetaDataId StoreEntityId = Tests::GymLookup::FindRecord(Store, TConstArrayView<FName>(&InstanceName, 1));
	const verse::entity* Live = StoreEntityId.IsSet() ? Cast<verse::entity>(Store.GetEntityPath(StoreEntityId).ResolveObject()) : nullptr;
	if (!InTest.TestNotNull(FString::Printf(TEXT("[%s] the instance is in the metadata and loaded"), InCase), Live))
	{
		return;
	}

	TArray<FString> LiveLines;
	DescribeLiveTree(*Live, TEXT("Instance"), LiveLines);
	TArray<FString> MetaDataLines;
	DescribeMetaDataTree(Store, StoreEntityId, TEXT("Instance"), ClassMetaData, MetaDataLines);

	const FString Label = FString::Printf(TEXT("%s map instance"), InCase);
	if (bInLiveIsLoad)
	{
		CompareTrees(InTest, Label, TEXT("loaded"), LiveLines, TEXT("metadata"), MetaDataLines, /*bRequireEqual*/ true);

		// Canary: what a fresh load shows is still what was measured, the prefab's lost child gone with its overrides.
		if (!CompareTrees(InTest, Label + TEXT(" (engine)"), TEXT("measured load"), ExpectedLoadedLines(InCase), TEXT("loaded"), LiveLines, /*bRequireEqual*/ false))
		{
			if (const TCHAR* Behavior = EngineBehaviorForCase(InCase))
			{
				InTest.AddError(FString::Printf(TEXT("[%s] Known engine behavior %s changed: see EntityMetaDataKnownEngineBehaviors.h"), InCase, Behavior));
			}
			else
			{
				InTest.AddError(FString::Printf(TEXT("[%s] How loading treats component case %s changed; no catalog entry describes it: see ComponentCases in EntityMetaDataEngineBugProbesTest.cpp"), InCase, InCase));
			}
		}
	}
	else
	{
		CompareTrees(InTest, Label, TEXT("measured load"), ExpectedLoadedLines(InCase), TEXT("metadata"), MetaDataLines, /*bRequireEqual*/ true);
		CompareTrees(InTest, Label + TEXT(" (in-session reload, for information)"), TEXT("measured load"), ExpectedLoadedLines(InCase), TEXT("live"), LiveLines, /*bRequireEqual*/ false);
	}

	const bool bW = FCString::Strcmp(InCase, TEXT("W")) == 0;
	// In OwnedEntityCases the prefab still has the deleted child entityX, so entityX is not a lost template child: the instance removed
	// entityX. ComponentCases lose a component, not a child.
	const UE::EntityMetaData::FEntityMetaDataId Lost = (IsComponentCase(InCase) || IsOwnedEntityCase(InCase)) ? UE::EntityMetaData::FEntityMetaDataId() : Tests::GymLookup::FindChildRecord(Store, StoreEntityId, FName(bW ? TEXT("entityY") : TEXT("entityX")));
	if (Lost.IsSet())
	{
		InTest.TestTrue(FString::Printf(TEXT("[%s] the record the map still holds for the lost child is flagged TemplateChildMissing (%s)"), InCase, *LexToString(Store.GetEntityIssues(Lost))), EnumHasAnyFlags(Store.GetEntityIssues(Lost), EIssue::TemplateChildMissing));
		InTest.TestFalse(FString::Printf(TEXT("[%s] the lost child is not usable"), InCase), Store.IsEntityUsable(Lost));
	}
	else if (FCString::Strcmp(InCase, TEXT("C")) != 0 && !IsComponentCase(InCase) && !IsOwnedEntityCase(InCase))
	{
		// In B and D the instance turned CastShadow off on entityX, so the map saved a record for entityX; in W the instance left entityY alone
		if (bW)
		{
			InTest.AddInfo(FString::Printf(TEXT("[%s] the map holds no record for the lost child."), InCase));
		}
		else
		{
			InTest.AddError(FString::Printf(TEXT("[%s] the map holds no record for the lost child entityX, which the instance overrode."), InCase));
		}
	}
	if (bW)
	{
		for (const TCHAR* AddedName : { TEXT("entityW"), TEXT("entityE") })
		{
			const UE::EntityMetaData::FEntityMetaDataId Added = Tests::GymLookup::FindChildRecord(Store, StoreEntityId, FName(AddedName));
			InTest.TestTrue(FString::Printf(TEXT("[%s] the child the instance added, %s, is in the metadata"), InCase, AddedName), Added.IsSet());
			if (!Added.IsSet())
			{
				continue;
			}
			const FEntityMetaDataSavedRecord* AddedRecord = Store.FindMetadata<FEntityMetaDataSavedRecord>(Added);
			InTest.TestTrue(FString::Printf(TEXT("[%s] %s has its own record saying it was created at this level"), InCase, AddedName), UE::EntityMetaData::Tests::Utils::IsCreatedAtThisLevel(AddedRecord));
			InTest.TestTrue(FString::Printf(TEXT("[%s] %s is usable (%s)"), InCase, AddedName, *LexToString(Store.GetEntityIssues(Added))), Store.IsEntityUsable(Added));
		}
	}

	// The level root overrides nothing, and was created in the map: the level root's record holds only the flag that the level root was
	// created at this level, and is still written.
	const UE::EntityMetaData::FEntityMetaDataId LevelRoot = Store.GetParent(StoreEntityId);
	if (InTest.TestTrue(FString::Printf(TEXT("[%s] the instance has a level root in the metadata"), InCase), LevelRoot.IsSet()))
	{
		const FEntityMetaDataSavedRecord* RootRecord = Store.FindMetadata<FEntityMetaDataSavedRecord>(LevelRoot);
		InTest.TestTrue(FString::Printf(TEXT("[%s] the level root has its own record saying it was created in the map"), InCase), UE::EntityMetaData::Tests::Utils::IsCreatedAtThisLevel(RootRecord));
		InTest.TestTrue(FString::Printf(TEXT("[%s] the level root is usable (%s)"), InCase, *LexToString(Store.GetEntityIssues(LevelRoot))), Store.IsEntityUsable(LevelRoot));
	}
}

/**
 * Compares what the metadata resolves for the instance with what loading shows: the live tree when InMeasuredCase is null (the
 * session then shows what was just saved), else the load the probe measured for the case InMeasuredCase (ExpectedLoadedLines; the
 * live tree is then only reported).
 */
static void CompareInstanceInSession(FAutomationTestBase& InTest, const FString& InLabel, const UE::EntityMetaData::FEntityMetaDataStore& InStore, UEntityClassMetaData* InClassMetaData, const FName InInstanceName, const verse::entity& InInstance, const TCHAR* InMeasuredCase = nullptr)
{
	const UE::EntityMetaData::FEntityMetaDataId StoreEntityId = Tests::GymLookup::FindRecord(InStore, TConstArrayView<FName>(&InInstanceName, 1));
	if (!InTest.TestTrue(FString::Printf(TEXT("[%s] the instance is in the metadata"), *InLabel), StoreEntityId.IsSet()))
	{
		return;
	}
	TArray<FString> LiveLines;
	DescribeLiveTree(InInstance, TEXT("Instance"), LiveLines);
	TArray<FString> MetaDataLines;
	DescribeMetaDataTree(InStore, StoreEntityId, TEXT("Instance"), InClassMetaData, MetaDataLines);
	if (InMeasuredCase == nullptr)
	{
		CompareTrees(InTest, InLabel, TEXT("live"), LiveLines, TEXT("metadata"), MetaDataLines, /*bRequireEqual*/ true);
		return;
	}
	CompareTrees(InTest, InLabel, TEXT("measured load"), ExpectedLoadedLines(InMeasuredCase), TEXT("metadata"), MetaDataLines, /*bRequireEqual*/ true);
	CompareTrees(InTest, InLabel + TEXT(" (session, for information)"), TEXT("measured load"), ExpectedLoadedLines(InMeasuredCase), TEXT("live"), LiveLines, /*bRequireEqual*/ false);
}

/** What the override system holds for the removal of one archetype component from an entity's Components array (GetComponentRemovalKeys). */
struct FComponentRemovalKeys
{
	/** One line per element node of the Components array whose operation is Remove: the object the node is keyed on (name and address, None once gone). */
	TArray<FString> RemoveKeys;

	/** The component of the entity's archetype the removal is about, as path and address; empty when the archetype has no component of that name. */
	FString ArchetypeComponent;

	/** Whether a Remove node is keyed on that archetype component: the lookup the record writer makes (RecordLoadingRules::GetComponentsRemovedByOverrides). */
	bool bKeyedOnArchetypeComponent = false;
};

/**
 * The removals the override system holds for InEntity's Components array, and whether one of them is keyed on the component named
 * InComponentName of InEntity's archetype, which is what the save of InEntity writes a removal for.
 *
 * Example: Instance, an instance of a prefab whose template child entityX holds the mesh BasicShapes_cube_0, and Instance's entityX removed
 * that mesh. In the session that removed it, RemoveKeys holds one line naming BasicShapes_cube_0 at the address of entityX's archetype's mesh,
 * and bKeyedOnArchetypeComponent is true. After a load that compiled the prefab, the line names the copy the reinstancing left in the
 * transient package, or None, and bKeyedOnArchetypeComponent is false (KEB_ComponentRemovalLostOnCompileOnLoad).
 */
static FComponentRemovalKeys GetComponentRemovalKeys(const verse::entity& InEntity, FName InComponentName)
{
	FComponentRemovalKeys Result;
	const verse::entity* Archetype = Cast<verse::entity>(InEntity.GetArchetype());
	const verse::component* ArchetypeComponent = nullptr;
	if (Archetype != nullptr)
	{
		for (TNonNullPtr<verse::component> Component : Archetype->GetComponents())
		{
			if (Component->GetFName() == InComponentName)
			{
				ArchetypeComponent = Component.Get();
				break;
			}
		}
	}
	if (ArchetypeComponent != nullptr)
	{
		Result.ArchetypeComponent = FString::Printf(TEXT("%s 0x%p"), *ArchetypeComponent->GetPathName(), ArchetypeComponent);
	}

	const FOverriddenPropertySet* OverriddenSet = FOverridableManager::Get().GetOverriddenProperties(&InEntity);
	const FProperty* ComponentsProperty = verse::entity::StaticClass()->FindPropertyByName(verse::entity::GetComponentsPropertyFName());
	const FOverriddenPropertyNode* ArrayNode = OverriddenSet != nullptr && ComponentsProperty != nullptr ? OverriddenSet->GetOverriddenPropertyNode(FOverriddenPropertyNodeID(ComponentsProperty)) : nullptr;
	if (ArrayNode == nullptr)
	{
		return Result;
	}
	for (const FOverriddenPropertyNode& Node : ArrayNode->GetSubPropertyNodes())
	{
		if (Node.GetOperation() == EOverriddenPropertyOperation::Remove)
		{
			Result.RemoveKeys.Add(Node.GetNodeID().ToDebugString());
		}
	}
	if (ArchetypeComponent != nullptr)
	{
		const FOverriddenPropertyNode* ElementNode = ArrayNode->FindNode(FOverriddenPropertyNodeID(ArchetypeComponent));
		Result.bKeyedOnArchetypeComponent = ElementNode != nullptr && ElementNode->GetOperation() == EOverriddenPropertyOperation::Remove;
	}
	return Result;
}

/**
 * The names of the components the own record of the entity InId of InStore removes (the Remove entries of its components delta); none when
 * the entity has no record of its own (a level that changes nothing writes no record). bOutReadable is false when the delta does not decode.
 */
static TArray<FName> GetRecordedComponentRemovals(const UE::EntityMetaData::FEntityMetaDataStore& InStore, UE::EntityMetaData::FEntityMetaDataId InId, bool& bOutReadable)
{
	TArray<FName> Removed;
	bOutReadable = true;
	const FEntityMetaDataSavedRecord* Record = InId.IsSet() ? InStore.FindMetadata<FEntityMetaDataSavedRecord>(InId) : nullptr;
	if (Record == nullptr || Record->ComponentsDelta.IsEmpty())
	{
		return Removed;
	}
	// Decoded over the record's own names, a superset of the inherited names, so that every Remove the record holds is kept
	FEntityMetaDataSavedComponentLevelMap Map;
	TMap<FName, EOverriddenPropertyOperation> Operations;
	bOutReadable = UE::EntityMetaData::Record::DecodeComponentsDelta(*Record, Record->NameTable, Map, Operations);
	for (const TPair<FName, EOverriddenPropertyOperation>& Operation : Operations)
	{
		if (Operation.Value == EOverriddenPropertyOperation::Remove)
		{
			Removed.Add(Operation.Key);
		}
	}
	return Removed;
}

} // namespace UE::EntityMetaData::Tests::EngineBugProbe

/**
 * Probe for engine bugs around renaming, moving and deleting an entity in a prefab, comparing what loading shows with
 * what the metadata shows. Each case needs an editor restart between the case's steps: the steps Author, Edit and Check run in one
 * session, the session reset between two steps as a new editor process would start
 * (UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep). Content goes in a folder of its own per run
 * (FScopedTestContentFolder), deleted at the end.
 *
 * Case A: a prefab BasePrefab with the child entities entityX and entityY; a prefab DerivedPrefab, deriving from BasePrefab, that
 *    deletes entityX; an instance of DerivedPrefab in a map. Then BasePrefab renames entityX to entityX_Renamed. Reported:
 *    DerivedPrefab and the map instance after a restart. Both show entityX_Renamed (DerivedPrefab's deletion was made against the
 *    name entityX, so the deletion no longer removes the renamed child: KEB_ChildRemovalLostOnBaseRename).
 * Cases B, C, D, W: see ChildCases. K, R: see ComponentCases. O, P, Q, V, U: see OwnedEntityCases.
 *
 * The pass condition of Check is "the metadata shows what loading shows", not "the data survives". Check is also the
 * canary for KEB_InheritedChildNeedsTemplateChild and KEB_ChildRemovalLostOnBaseRename in EntityMetaDataKnownEngineBehaviors.h:
 * Check fails when loading stops showing what was measured.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataEngineBugProbeTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Probe.EngineBugs", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataEngineBugProbeTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	// It saves owned entity packages through the editor while they are still in /Temp
	if (!UE::EntityMetaData::Tests::Utils::RequireUncontrolledChangelists(*this))
	{
		return true;
	}
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::EngineBugProbe;

	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS_WITH(/*bOneFilePerEntity*/ false, /*bVerseMaterialsWithoutRendering*/ false);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("EngineBugs"));
	const FString ProbeFolderPath = TestContent.GetPackagePath();
	const TCHAR* const ProbeFolder = *ProbeFolderPath;
	// Author saves each case's map before the case's prefabs (AuthorChildCase, AuthorOwnedEntityCase, case A as they do): the metadata
	// composed when the map's save ends finds the prefabs not on disk yet and reports each prefab instance of the map, and each entity it
	// holds, not usable (BaseUnavailable), until the prefabs are saved. ProbeRoot, the authored root that CreatePrefabFromEntity replaced with
	// an instance of BasePrefab, counts as one: 5 entities in case A (BugA_Instance's DerivedPrefab deleted entityX), 4 in B, 6 in C, D, K
	// and R, 8 in W, and 4 in each of O, P, Q, V and U
	AddExpectedMessagePlain(TEXT("is not usable: BaseUnavailable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 61);

	const auto RunStep = [&](const FString& Step) -> bool
	{
		if (Step == TEXT("Author"))
		{
			// A
			{
				UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
				const TPair<const TCHAR*, const TCHAR*> Children[] = { { TEXT("entityX"), TEXT("BasicShapes_cube") }, { TEXT("entityY"), TEXT("BasicShapes_sphere") } };
				UEntityPrefab* Base = AuthorBasePrefab(*World, CasePackage(ProbeFolder, TEXT("A"), TEXT("Base")), Children);
				UTEST_NOT_NULL("[A] BasePrefab was authored", Base);
				const FString DerivedPackage = CasePackage(ProbeFolder, TEXT("A"), TEXT("Derived"));
				UEntityPrefab* Derived = UE::SceneGraphUtil::CreatePrefabOfType(static_cast<TSubclassOf<verse::entity>>(Base->GeneratedClass.Get()), AssetNameOf(DerivedPackage), DerivedPackage);
				UTEST_NOT_NULL("[A] DerivedPrefab was created", Derived);
				verse::entity* DerivedTemplate = Derived->GeneratedClass->GetDefaultObject<verse::entity>();
				verse::entity* X = FindChildByBaseName(*DerivedTemplate, TEXT("entityX"));
				UTEST_TRUE("[A] DerivedPrefab deleted entityX", X != nullptr && UE::SceneGraphAPI::RemoveOwnedEntity(DerivedTemplate, X));
				FKismetEditorUtilities::CompileBlueprint(Derived, EBlueprintCompileOptions::SkipSave);
				UTEST_NOT_NULL("[A] DerivedPrefab was instanced in the map", PlaceInstance(*World, *Derived->GeneratedClass.Get(), TEXT("BugA_Instance")));
				UTEST_TRUE("[A] the map was saved", UEditorLoadingAndSavingUtils::SaveMap(World, CasePackage(ProbeFolder, TEXT("A"), TEXT("Map"))));
				UTEST_TRUE("[A] the prefabs were saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*Base) && UE::EntityMetaData::Tests::Utils::SavePrefab(*Derived));
			}

			for (const TCHAR* Case : ChildCases)
			{
				AuthorChildCase(*this, ProbeFolder, Case);
			}
			for (const TCHAR* Case : ComponentCases)
			{
				AuthorChildCase(*this, ProbeFolder, Case);
			}
			for (const TCHAR* Case : OwnedEntityCases)
			{
				AuthorOwnedEntityCase(*this, ProbeFolder, Case);
			}
			return true;
		}

		if (Step == TEXT("Edit"))
		{
			{
				const FString BasePackage = CasePackage(ProbeFolder, TEXT("A"), TEXT("Base"));
				verse::entity* Template = GetTemplate(BasePackage);
				verse::entity* X = Template != nullptr ? FindChildByBaseName(*Template, TEXT("entityX")) : nullptr;
				UTEST_TRUE("[A] entityX was renamed", X != nullptr && UE::SceneGraphUtil::RenameEntity(X, TEXT("entityX_Renamed")));
				UTEST_TRUE("[A] BasePrefab was saved", SavePrefabAt(BasePackage));
			}
			for (const TCHAR* Case : ChildCases)
			{
				EditChildCase(*this, ProbeFolder, Case);
			}
			for (const TCHAR* Case : ComponentCases)
			{
				EditChildCase(*this, ProbeFolder, Case);
			}
			for (const TCHAR* Case : OwnedEntityCases)
			{
				EditOwnedEntityCase(*this, ProbeFolder, Case);
			}
			return true;
		}

		if (Step == TEXT("Check"))
		{
			UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
			UTEST_NOT_NULL("Class metadata is available", ClassMetaData);

			// A: DerivedPrefab itself, as opening it shows it, against its class metadata.
			{
				verse::entity* DerivedTemplate = GetTemplate(CasePackage(ProbeFolder, TEXT("A"), TEXT("Derived")));
				UTEST_NOT_NULL("[A] DerivedPrefab loads", DerivedTemplate);
				TArray<FString> Live;
				DescribeLiveTree(*DerivedTemplate, TEXT("Derived"), Live);
				const UE::EntityMetaData::FEntityClassMetaData* Class = ClassMetaData->FindOrLoad(FTopLevelAssetPath(DerivedTemplate->GetClass()));
				UTEST_NOT_NULL("[A] DerivedPrefab has metadata", Class);
				TArray<FString> MetaData;
				DescribeMetaDataTree(Class->Templates, UE::EntityMetaData::Tests::Utils::FindFirstRoot(Class->Templates), TEXT("Derived"), ClassMetaData, MetaData);
				CompareTrees(*this, TEXT("A DerivedPrefab"), TEXT("loaded"), Live, TEXT("metadata"), MetaData, /*bRequireEqual*/ true);

				// Canary: the deletion made against entityX does not remove the renamed child.
				TestNotNull(TEXT("[A] Known engine behavior KEB_ChildRemovalLostOnBaseRename changed: see EntityMetaDataKnownEngineBehaviors.h (DerivedPrefab no longer shows entityX_Renamed)"), FindChildByBaseName(*DerivedTemplate, TEXT("entityX_Renamed")));
			}

			// A: the map instance.
			{
				FString MapFilename;
				UTEST_TRUE("[A] the map exists", FPackageName::DoesPackageExist(CasePackage(ProbeFolder, TEXT("A"), TEXT("Map")), &MapFilename));
				FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
				UWorld* World = GEditor->GetEditorWorldContext().World();
				UEntityWorldMetaData* WorldMetaData = World != nullptr ? UEntityWorldMetaData::Get(World) : nullptr;
				UTEST_NOT_NULL("[A] the map has entity metadata", WorldMetaData);
				WorldMetaData->Refresh();
				const UE::EntityMetaData::FEntityMetaDataStore& Store = WorldMetaData->GetStore();
				const FName InstanceName(TEXT("BugA_Instance"));
				const UE::EntityMetaData::FEntityMetaDataId StoreEntityId = UE::EntityMetaData::Tests::GymLookup::FindRecord(Store, TConstArrayView<FName>(&InstanceName, 1));
				const verse::entity* Live = StoreEntityId.IsSet() ? Cast<verse::entity>(Store.GetEntityPath(StoreEntityId).ResolveObject()) : nullptr;
				UTEST_NOT_NULL("[A] the instance is in the metadata and loaded", Live);
				TArray<FString> LiveLines;
				DescribeLiveTree(*Live, TEXT("Instance"), LiveLines);
				TArray<FString> MetaDataLines;
				DescribeMetaDataTree(Store, StoreEntityId, TEXT("Instance"), ClassMetaData, MetaDataLines);
				CompareTrees(*this, TEXT("A map instance"), TEXT("loaded"), LiveLines, TEXT("metadata"), MetaDataLines, /*bRequireEqual*/ true);
				TestNotNull(TEXT("[A] Known engine behavior KEB_ChildRemovalLostOnBaseRename changed: see EntityMetaDataKnownEngineBehaviors.h (the map instance no longer shows entityX_Renamed)"), FindChildByBaseName(*Live, TEXT("entityX_Renamed")));
			}

			for (const TCHAR* Case : ChildCases)
			{
				CheckChildCase(*this, ProbeFolder, Case, /*bLiveIsLoad*/ true);
			}
			for (const TCHAR* Case : ComponentCases)
			{
				CheckChildCase(*this, ProbeFolder, Case, /*bLiveIsLoad*/ true);
			}
			for (const TCHAR* Case : OwnedEntityCases)
			{
				CheckChildCase(*this, ProbeFolder, Case, /*bLiveIsLoad*/ true);
			}
			return true;
		}

		AddError(FString::Printf(TEXT("Unknown step '%s': use Author, Edit or Check."), *Step));
		return false;
	};

	// Each step starts as a new editor process would (ResetSessionForNextStep): Edit and Check load what the step before saved
	const UE::EntityMetaData::Tests::Utils::FSessionResetSpec Reset
	{
		.PackageRoots = { FString(ProbeFolder) },
		.ClassNameTokens = { TEXT("BugA_"), TEXT("BugB_"), TEXT("BugC_"), TEXT("BugD_"), TEXT("BugW_"), TEXT("BugK_"), TEXT("BugR_"), TEXT("BugO_"), TEXT("BugP_"), TEXT("BugQ_"), TEXT("BugV_"), TEXT("BugU_") },
		.RescanPaths = { FString(ProbeFolder) },
	};
	for (const TCHAR* Step : { TEXT("Author"), TEXT("Edit"), TEXT("Check") })
	{
		const bool bStepPassed = RunStep(Step);
		UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, Reset, *FString::Printf(TEXT("EngineBugs after %s"), Step));
		if (!bStepPassed)
		{
			return false;
		}
	}
	return true;
}

/**
 * A child entity the prefab no longer has is left out of the metadata the way loading leaves the child out: after the prefab
 * BasePrefab renames, moves or deletes its child entityX, which the map's instance of BasePrefab overrode (B, C, D), or deletes
 * its child entityY, which the instance left alone next to the children entityW and entityE the instance added (W; see
 * ChildCases), what the metadata resolves for the instance equals what loading was measured to show by
 * ManualOnly.EntityMetaData.Probe.EngineBugs after an editor restart, the record the map still holds for the lost child is
 * flagged TemplateChildMissing, and the children the instance added are kept.
 *
 * Runs in one editor session: the metadata is read from the saved packages, which do not depend on what the session
 * still holds, while the live tree after an in-session reload is only reported, since only a fresh editor loads the way
 * the probe measured. Content goes in a folder of its own per run (FScopedTestContentFolder), deleted at the end.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataTemplateChildMissingTest, UE_ENTITY_METADATA_MANUAL_TESTS ".StructureRecord.TemplateChildMissing", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataTemplateChildMissingTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::EngineBugProbe;

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("TemplateChildMissing"));
	const FString TestFolderPath = TestContent.GetPackagePath();
	const TCHAR* const TestFolder = *TestFolderPath;
	// Each case saves its map before BasePrefab (AuthorChildCase): the metadata composed when the map's save ends finds BasePrefab not on disk
	// yet and reports its two instances, ProbeRoot (the authored root, which CreatePrefabFromEntity replaced with an instance) and
	// Bug<case>_Instance, and each entity they hold, not usable (BaseUnavailable): 4 entities in case B, 6 in C and D, 8 in W
	AddExpectedMessagePlain(TEXT("is not usable: BaseUnavailable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 24);

	for (const TCHAR* Case : ChildCases)
	{
		if (AuthorChildCase(*this, TestFolder, Case) && EditChildCase(*this, TestFolder, Case))
		{
			CheckChildCase(*this, TestFolder, Case, /*bLiveIsLoad*/ false);
		}
	}

	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	return true;
}

/**
 * A component the prefab no longer has is left out of the metadata the way loading leaves the component out: after the prefab
 * BasePrefab removes the mesh component of its child entityX, which the map's instance of BasePrefab overrode (K), or after
 * BasePrefab reuses the name Chimney of a component the instance deleted for a new child entity (R; see ComponentCases), what the
 * metadata resolves for the instance equals what loading was measured to show by ManualOnly.EntityMetaData.Probe.EngineBugs after
 * an editor restart. Runs in one editor session, as StructureRecord.TemplateChildMissing does; content goes in a
 * folder of its own per run (FScopedTestContentFolder), deleted at the end.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataComponentRemovedOnPrefabTest, UE_ENTITY_METADATA_MANUAL_TESTS ".StructureRecord.ComponentRemovedOnPrefab", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataComponentRemovedOnPrefabTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::EngineBugProbe;

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ComponentRemovedOnPrefab"));
	const FString TestFolderPath = TestContent.GetPackagePath();
	const TCHAR* const TestFolder = *TestFolderPath;
	// Each case saves its map before BasePrefab (AuthorChildCase): the metadata composed when the map's save ends finds BasePrefab not on disk
	// yet and reports its two instances, ProbeRoot (the authored root, which CreatePrefabFromEntity replaced with an instance) and
	// Bug<case>_Instance, and their entityX and entityY, not usable (BaseUnavailable): 6 entities in each of K and R
	AddExpectedMessagePlain(TEXT("is not usable: BaseUnavailable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 12);

	for (const TCHAR* Case : ComponentCases)
	{
		if (AuthorChildCase(*this, TestFolder, Case) && EditChildCase(*this, TestFolder, Case))
		{
			CheckChildCase(*this, TestFolder, Case, /*bLiveIsLoad*/ false);
		}
	}

	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	return true;
}

/**
 * A child entity that an instance deletes, while the instance saves its owned entities in their own packages, leaves the metadata
 * as soon as the deletion is saved, without rereading the map: the world metadata applies each saved package the way the world
 * metadata does after any save in the editor (at the end of each save, from what the save wrote;
 * UEntityWorldMetaData::FlushPendingPackageChanges for the rest), including the removal placeholder package the deletion writes.
 *
 * The content (case S, authored as OwnedEntityCases are): a prefab BasePrefab with the child entities entityX and entityY, and an
 * instance BugS_Instance of BasePrefab in a map, with the owned entities external. BugS_Instance deletes entityX.
 * - After the deletion: the metadata is compared with the live tree, which is what loading shows (entityY only).
 * - After undoing the deletion and saving again: the placeholder stays on disk, so loading does not create entityX although the
 *   session shows entityX (KEB_UndoneExternalChildRemovalKeptOnDisk). The metadata is compared with the load the probe measured
 *   (case P: entityY only), and the session's tree is reported only.
 * - After changing entityX and saving: entityX's own package is written next to the placeholder, which still wins on load (case P); the
 *   metadata still matches case P, and entityX's own record is not usable either.
 *
 * Content goes in a folder of its own per run (FScopedTestContentFolder), deleted at the end.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataOwnedEntityRemovalInSessionTest, UE_ENTITY_METADATA_MANUAL_TESTS ".StructureRecord.OwnedEntityRemovalInSession", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataOwnedEntityRemovalInSessionTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	// It saves owned entity packages through the editor while they are still in /Temp
	if (!UE::EntityMetaData::Tests::Utils::RequireUncontrolledChangelists(*this))
	{
		return true;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::EngineBugProbe;

	const TCHAR* const Case = TEXT("S");
	// AuthorOwnedEntityCase saves the map before BasePrefab: the metadata composed when the map's save ends finds BasePrefab not on disk yet
	// and reports ProbeRoot (the authored root, which CreatePrefabFromEntity replaced with an instance), its entityX and entityY, and
	// BugS_Instance not usable (BaseUnavailable)
	AddExpectedMessagePlain(TEXT("is not usable: BaseUnavailable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 4);
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("OwnedEntityRemovalInSession"));
	const FString TestFolderPath = TestContent.GetPackagePath();
	const TCHAR* const TestFolder = *TestFolderPath;
	UTEST_TRUE("The map was authored", AuthorOwnedEntityCase(*this, TestFolder, Case));

	FString MapFilename;
	UTEST_TRUE("The map exists", FPackageName::DoesPackageExist(CasePackage(TestFolder, Case, TEXT("Map")), &MapFilename));
	FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	UWorld* World = GEditor->GetEditorWorldContext().World();
	UEntityWorldMetaData* WorldMetaData = World != nullptr ? UEntityWorldMetaData::Get(World) : nullptr;
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("The map has world entity metadata", WorldMetaData);
	UTEST_NOT_NULL("The map has entity metadata", ClassMetaData);
	WorldMetaData->Refresh();
	const UE::EntityMetaData::FEntityMetaDataStore& Store = WorldMetaData->GetStore();

	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	const FName InstanceName(TEXT("BugS_Instance"));
	verse::entity* Instance = FindChildByBaseName(*LevelRoot, *InstanceName.ToString());
	verse::entity* X = Instance != nullptr ? FindChildByBaseName(*Instance, TEXT("entityX")) : nullptr;
	UTEST_NOT_NULL("The instance is in the session", Instance);
	UTEST_NOT_NULL("The instance and its entityX are in the session", X);
	CompareInstanceInSession(*this, TEXT("S before"), Store, ClassMetaData, InstanceName, *Instance);

	bool bRemoved = false;
	{
		const FScopedTransaction Transaction(NSLOCTEXT("EntityMetaDataTests", "DeleteInheritedInSession", "Delete inherited entity"));
		bRemoved = UE::SceneGraphAPI::RemoveOwnedEntity(Instance, X);
	}
	UTEST_TRUE("The instance deleted entityX", bRemoved);
	UTEST_TRUE("The deletion was saved", SaveDirtyPackagesAndReport(*this, TEXT("S deletion"), MapFilename));
	WorldMetaData->FlushPendingPackageChanges();
	CompareInstanceInSession(*this, TEXT("S after the deletion"), Store, ClassMetaData, InstanceName, *Instance);

	UTEST_TRUE("The deletion was undone", GEditor->UndoTransaction());
	UTEST_NOT_NULL("entityX is back on the instance", FindChildByBaseName(*Instance, TEXT("entityX")));
	UTEST_TRUE("The undo was saved", SaveDirtyPackagesAndReport(*this, TEXT("S undo"), MapFilename));
	WorldMetaData->FlushPendingPackageChanges();
	CompareInstanceInSession(*this, TEXT("S after the undo"), Store, ClassMetaData, InstanceName, *Instance, TEXT("P"));

	// entityX changed after the undo and saved: its own package is written next to the removal placeholder that names it, which wins on load
	// (KEB_UndoneExternalChildRemovalKeptOnDisk): loading still does not create entityX (case P). Its store record, read by its id, is not
	// usable either, as the tree leaves it out
	{
		verse::entity* Restored = FindChildByBaseName(*Instance, TEXT("entityX"));
		UTEST_TRUE("S after the undo: entityX's CastShadow overridden", Restored != nullptr && OverrideCastShadow(*Restored));
		UTEST_TRUE("S after the undo: entityX's change was saved", SaveDirtyPackagesAndReport(*this, TEXT("S entityX changed"), MapFilename));
		WorldMetaData->FlushPendingPackageChanges();
		CompareInstanceInSession(*this, TEXT("S after entityX changed"), Store, ClassMetaData, InstanceName, *Instance, TEXT("P"));
		const UE::EntityMetaData::FEntityMetaDataId XId = Store.FindEntity(FSoftObjectPath(Restored));
		if (TestTrue(TEXT("S after entityX changed: entityX's record is in the store"), Store.IsValid(XId)))
		{
			TestFalse(*FString::Printf(TEXT("S after entityX changed: entityX's record is not usable (issues %s)"), *LexToString(Store.GetEntityIssues(XId))), Store.IsEntityUsable(XId));
		}
	}

	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	return true;
}

/**
 * A removal placeholder package counts only while the placeholder's owner saves the owner's owned entities in their own packages, as on
 * load (KEB_RemovalPlaceholderCountsOnlyWhenExternal), and the session's metadata follows the placeholder through the steps that make the
 * owned entities internal and external again.
 *
 * The content (case T, authored as OwnedEntityCases are): a prefab BasePrefab with the child entities entityX and entityY, and an
 * instance BugT_Instance of BasePrefab in a map, with the owned entities external. The steps, each followed by a save:
 * - BugT_Instance deletes the inherited entityX: the save writes the placeholder <instance>/entityX_removed; the metadata matches the
 *   live tree (entityY only).
 * - BugT_Instance makes the owned entities internal: the step dirties the map and the placeholder, and the save deletes the
 *   placeholder (the entity folder is then empty); the metadata matches the live tree (entityY only).
 * - The deletion is undone: BugT_Instance's own package has entityX again; the metadata matches the load the probe measured for
 *   case V (entityX and entityY).
 * - BugT_Instance makes the owned entities external again: the save writes the packages of entityX and entityY, the only packages in
 *   the entity folder; the metadata matches the load the probe measured for case U (entityX and entityY).
 *
 * After each save the metadata applies the saved packages the way the metadata does in the editor, and after the last two saves
 * the metadata is also read again from disk; after the last save the world store also equals a fresh scan of the map. Content goes
 * in a folder of its own per run (FScopedTestContentFolder), deleted at the end.
 *
 * The packages already in an entity's folder are read when the entity starts saving its owned entities in their own packages
 * (UEntityWorldMetaData::UpdateStoreFromSavedPackage, UE::EntityMetaData::UpdateStoreFromOwnedEntityPackages). Since the save of the
 * internal step deletes the placeholder, the folder holds nothing older than the last save here: that rule is guarded by
 * Parity.CommitOnSave.ExternalizeReadsOwnerFolder.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataStalePlaceholderInSessionTest, UE_ENTITY_METADATA_MANUAL_TESTS ".StructureRecord.StalePlaceholderInSession", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataStalePlaceholderInSessionTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	// It saves owned entity packages through the editor while they are still in /Temp
	if (!UE::EntityMetaData::Tests::Utils::RequireUncontrolledChangelists(*this))
	{
		return true;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::EngineBugProbe;

	const TCHAR* const Case = TEXT("T");
	// AuthorOwnedEntityCase saves the map before BasePrefab: the metadata composed when the map's save ends finds BasePrefab not on disk yet
	// and reports ProbeRoot (the authored root, which CreatePrefabFromEntity replaced with an instance), its entityX and entityY, and
	// BugT_Instance not usable (BaseUnavailable)
	AddExpectedMessagePlain(TEXT("is not usable: BaseUnavailable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 4);
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("StalePlaceholderInSession"));
	const FString TestFolderPath = TestContent.GetPackagePath();
	const TCHAR* const TestFolder = *TestFolderPath;
	UTEST_TRUE("The map was authored", AuthorOwnedEntityCase(*this, TestFolder, Case));

	FString MapFilename;
	UTEST_TRUE("The map exists", FPackageName::DoesPackageExist(CasePackage(TestFolder, Case, TEXT("Map")), &MapFilename));
	FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	UWorld* World = GEditor->GetEditorWorldContext().World();
	UEntityWorldMetaData* WorldMetaData = World != nullptr ? UEntityWorldMetaData::Get(World) : nullptr;
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("The map has world entity metadata", WorldMetaData);
	UTEST_NOT_NULL("The map has entity metadata", ClassMetaData);
	WorldMetaData->Refresh();

	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	const FName InstanceName(TEXT("BugT_Instance"));
	verse::entity* Instance = FindChildByBaseName(*LevelRoot, *InstanceName.ToString());
	verse::entity* X = Instance != nullptr ? FindChildByBaseName(*Instance, TEXT("entityX")) : nullptr;
	UTEST_NOT_NULL("The instance is in the session", Instance);
	UTEST_NOT_NULL("The instance and its entityX are in the session", X);

	bool bRemoved = false;
	{
		const FScopedTransaction Transaction(NSLOCTEXT("EntityMetaDataTests", "DeleteInheritedStalePlaceholder", "Delete inherited entity"));
		bRemoved = UE::SceneGraphAPI::RemoveOwnedEntity(Instance, X);
	}
	UTEST_TRUE("The instance deleted entityX", bRemoved);
	UTEST_TRUE("The deletion was saved", SaveDirtyPackagesAndReport(*this, TEXT("T deletion"), MapFilename));
	WorldMetaData->FlushPendingPackageChanges();
	CompareInstanceInSession(*this, TEXT("T after the deletion"), WorldMetaData->GetStore(), ClassMetaData, InstanceName, *Instance);

	// Outside any transaction, as the entity's context menu does, so that the next UndoTransaction undoes the deletion.
	UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(Instance, false);
	UTEST_TRUE("The owned entities were made internal and saved", SaveDirtyPackagesAndReport(*this, TEXT("T internal"), MapFilename));
	WorldMetaData->FlushPendingPackageChanges();
	CompareInstanceInSession(*this, TEXT("T internal"), WorldMetaData->GetStore(), ClassMetaData, InstanceName, *Instance);

	UTEST_TRUE("The deletion was undone", GEditor->UndoTransaction());
	UTEST_NOT_NULL("entityX is back on the instance", FindChildByBaseName(*Instance, TEXT("entityX")));
	MakeInternalAfterUndo(*this, Case, *Instance);
	UTEST_TRUE("The undo was saved", SaveDirtyPackagesAndReport(*this, TEXT("T undo"), MapFilename));
	WorldMetaData->FlushPendingPackageChanges();
	CompareInstanceInSession(*this, TEXT("T after the undo"), WorldMetaData->GetStore(), ClassMetaData, InstanceName, *Instance, TEXT("V"));
	WorldMetaData->Refresh();
	CompareInstanceInSession(*this, TEXT("T after the undo, read from disk"), WorldMetaData->GetStore(), ClassMetaData, InstanceName, *Instance, TEXT("V"));

	UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(Instance, true);
	UTEST_TRUE("The owned entities were made external again and saved", SaveDirtyPackagesAndReport(*this, TEXT("T external"), MapFilename));
	WorldMetaData->FlushPendingPackageChanges();
	CompareInstanceInSession(*this, TEXT("T external again"), WorldMetaData->GetStore(), ClassMetaData, InstanceName, *Instance, TEXT("U"));
	{
		// The commits alone hold what a fresh scan of the saved map gives
		UE::EntityMetaData::FEntityMetaDataStore Fresh;
		UE::EntityMetaData::FScanOptions Options;
		Options.ClassProvider = ClassMetaData;
		const FString MapPackageName = CasePackage(TestFolder, Case, TEXT("Map"));
		UE::EntityMetaData::ScanPackageMetaData(MapFilename, FName(*MapPackageName), Options, Fresh);
		UE::EntityMetaData::Compose::ComposeDirtyEntities(ClassMetaData, Fresh);
		TMap<FString, FString> Kept;
		TMap<FString, FString> Scanned;
		UE::EntityMetaData::Tests::DescribeComposedStore(WorldMetaData->GetStore(), ClassMetaData, Kept);
		UE::EntityMetaData::Tests::DescribeComposedStore(Fresh, ClassMetaData, Scanned);
		TArray<FString> Diffs;
		UE::EntityMetaData::Tests::DiffComposedStoreDescriptions(Kept, Scanned, Diffs);
		for (int32 Index = 0; Index < FMath::Min(Diffs.Num(), 20); ++Index)
		{
			AddError(FString::Printf(TEXT("T external again: the world store differs from a fresh scan: %s"), *Diffs[Index]));
		}
		TestTrue(*FString::Printf(TEXT("T external again: the world store equals a fresh scan (%d lines)"), Kept.Num()), Diffs.IsEmpty());
	}
	WorldMetaData->Refresh();
	CompareInstanceInSession(*this, TEXT("T external again, read from disk"), WorldMetaData->GetStore(), ClassMetaData, InstanceName, *Instance, TEXT("U"));

	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	return true;
}

/**
 * Probe and canary of KEB_ComponentRemovalLostOnCompileOnLoad (EntityMetaDataKnownEngineBehaviors.h): an instance's removal of a component a
 * child entity of its prefab inherits is lost by a save made after a load that compiled the prefab, when the prefab saves its template
 * entities in their own packages. The steps run in one session, the session reset between two steps as a new editor process would start
 * (UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep):
 * - Author: two prefabs whose template has a child entity entityX holding a cube mesh: CRL_Base, whose template saves its owned entities in
 *   their own packages, as the gym's prefabs do (so its entityX is in a package of its own), and CRL_BaseIn, whose template keeps them in the
 *   prefab's package. A map CRL_Map whose level root saves its owned entities in their own packages, as the gym's map does, holding
 *   CRL_Lost, an instance of CRL_Base, and CRL_Kept, an instance of CRL_BaseIn; each instance's entityX removed the mesh (the removal keyed on
 *   entityX's archetype's mesh). The map and the prefabs saved.
 * - Resave: CRL_Map loaded, which loads both prefabs and compiles them on load (their class default objects reinstanced). Checked per
 *   instance: entityX has no mesh (the file's removal applied) and the files' record of entityX removes the mesh. Then where the removal is
 *   keyed: CRL_Lost's on an object that is no longer entityX's archetype's mesh (the engine behavior), CRL_Kept's still on entityX's
 *   archetype's mesh. Then each entityX's package is saved unchanged, as a resave of it would.
 * - Check: CRL_Map loaded again. CRL_Lost's entityX has the mesh back and its record holds no removal; CRL_Kept's entityX has no mesh and its
 *   record still removes it; for both, what the metadata resolves for the instance equals what loading gives.
 * The day CRL_Lost's removal survives (the key follows the reinstancing, or the resaved package still removes the mesh), the test fails and
 * says to remove the entry; the day CRL_Kept's is lost too, it fails and says to widen the entry.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataComponentRemovalLostOnCompileOnLoadTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Probe.ComponentRemovalLostOnCompileOnLoad", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataComponentRemovalLostOnCompileOnLoadTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	// It saves a new map whose entities save their owned entities in packages of their own, through the editor, while they are in /Temp
	if (!UE::EntityMetaData::Tests::Utils::RequireUncontrolledChangelists(*this))
	{
		return true;
	}
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::EngineBugProbe;

	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ComponentRemovalLostOnCompileOnLoad"));
	const FString Folder = TestContent.GetPackagePath();
	const FString MapPackage = Folder / TEXT("CRL_Map");
	// The two instances, each of its own prefab: whether that prefab's template saves its owned entities in their own packages (CRL_Base) or
	// not (CRL_BaseIn)
	const TPair<const TCHAR*, bool> Instances[] = { { TEXT("CRL_Lost"), true }, { TEXT("CRL_Kept"), false } };
	const auto PrefabPackage = [&Folder](bool bInTemplateExternal) { return Folder / (bInTemplateExternal ? TEXT("CRL_Base") : TEXT("CRL_BaseIn")); };
	const FString Changed = TEXT("Known engine behavior KEB_ComponentRemovalLostOnCompileOnLoad changed: see EntityMetaDataKnownEngineBehaviors.h");
	const FString Survives = Changed + TEXT(". The removal now survives the compile on load: remove the entry and the comments citing it");
	const FString InlineLost = Changed + TEXT(". The removal is now lost with the prefab's template entities saved in the prefab's package too: widen the entry's Behavior");
	// Loading CRL_Map logs a failed import of CRL_Base's template entity entityX (saved in a package of its own) during the load; CRL_Base's
	// template still has its entityX afterwards, the archetype of the instance's entityX, as GetArchetypeMeshName checks
	AddExpectedErrorPlain(TEXT("Failed import for"), EAutomationExpectedErrorFlags::Contains, -1);
	// Author saves CRL_Map before the prefabs. The level root saves each placed entity in a package of its own, and the metadata composed
	// after each of those packages finds the instance's prefab not on disk yet and reports the instance and its entityX not usable
	// (BaseUnavailable): CRL_Lost, CRL_Kept and the two ProbeRoot entities that CreatePrefabFromEntity replaced with instances, 8 entities.
	// Then the save of CRL_Base writes the package of its template entity entityX before CRL_Base's own package, and the metadata composed
	// after it reports CRL_Base's two instances and their entityX again, 4 entities
	AddExpectedMessagePlain(TEXT("is not usable: BaseUnavailable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 12);
	AddInfo(FString::Printf(TEXT("Entity.OneFilePerPrefabEntityEnabled %d, Entity.OneFilePerEntityEnabled %d."), UE::EntityPackage::IsOneFilePerPrefabEntityEnabled() ? 1 : 0, UE::EntityPackage::IsOneFilePerEntityEnabled() ? 1 : 0));

	// Loads CRL_Map; returns its world, or null
	const auto LoadTestMap = [&]() -> UWorld*
	{
		FString MapFilename;
		if (!TestTrue(TEXT("CRL_Map exists"), FPackageName::DoesPackageExist(MapPackage, &MapFilename)))
		{
			return nullptr;
		}
		FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
		return GEditor->GetEditorWorldContext().World();
	};

	// The entityX of the instance named InInstanceName in InWorld, or null
	const auto FindInstanceChild = [](UWorld& InWorld, const TCHAR* InInstanceName, verse::entity*& OutInstance) -> verse::entity*
	{
		verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(InWorld.PersistentLevel)->GetLevelEntity();
		OutInstance = LevelRoot != nullptr ? FindChildByBaseName(*LevelRoot, InInstanceName) : nullptr;
		return OutInstance != nullptr ? FindChildByBaseName(*OutInstance, TEXT("entityX")) : nullptr;
	};

	// The name of the mesh of entityX's archetype (CRL_Base's template child entityX), or None
	const auto GetArchetypeMeshName = [](const verse::entity& InEntityX) -> FName
	{
		const verse::entity* Archetype = Cast<verse::entity>(InEntityX.GetArchetype());
		const verse::mesh_component* Mesh = Archetype != nullptr ? UE::EntityMetaData::Tests::Utils::FindMeshComponent(*Archetype) : nullptr;
		return Mesh != nullptr ? Mesh->GetFName() : FName();
	};

	// The removals the own record of InInstanceName's entityX holds in the files of the loaded map, read again from disk
	const auto ReadRecordedRemovals = [&](UWorld& InWorld, const TCHAR* InInstanceName, UE::EntityMetaData::FEntityMetaDataId& OutInstanceId, bool& bOutReadable) -> TArray<FName>
	{
		bOutReadable = false;
		OutInstanceId = UE::EntityMetaData::FEntityMetaDataId();
		UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(&InWorld);
		if (!TestNotNull(TEXT("CRL_Map has entity metadata"), WorldMetaData))
		{
			return {};
		}
		WorldMetaData->Refresh();
		const UE::EntityMetaData::FEntityMetaDataStore& Store = WorldMetaData->GetStore();
		const FName InstanceName(InInstanceName);
		OutInstanceId = UE::EntityMetaData::Tests::GymLookup::FindRecord(Store, TConstArrayView<FName>(&InstanceName, 1));
		const UE::EntityMetaData::FEntityMetaDataId XId = OutInstanceId.IsSet() ? UE::EntityMetaData::Tests::GymLookup::FindChildRecord(Store, OutInstanceId, FName(TEXT("entityX"))) : UE::EntityMetaData::FEntityMetaDataId();
		AddInfo(FString::Printf(TEXT("[%s] the metadata: the instance %s, its entityX %s."), InInstanceName, OutInstanceId.IsSet() ? TEXT("found") : TEXT("not found"), XId.IsSet() ? TEXT("has an entry") : TEXT("has no entry")));
		return GetRecordedComponentRemovals(Store, XId, bOutReadable);
	};

	const auto JoinNames = [](const TArray<FName>& InNames) -> FString
	{
		return InNames.IsEmpty() ? FString(TEXT("nothing")) : FString::JoinBy(InNames, TEXT(", "), [](FName Name) { return Name.ToString(); });
	};

	const auto RunStep = [&](const FString& Step) -> bool
	{
		if (Step == TEXT("Author"))
		{
			UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
			const TPair<const TCHAR*, const TCHAR*> Children[] = { { TEXT("entityX"), TEXT("BasicShapes_cube") } };
			TArray<UEntityPrefab*> Prefabs;
			for (const TPair<const TCHAR*, bool>& Case : Instances)
			{
				UEntityPrefab* Prefab = AuthorBasePrefab(*World, PrefabPackage(Case.Value), Children);
				UTEST_NOT_NULL(*FString::Printf(TEXT("[%s] its prefab was authored"), Case.Key), Prefab);
				// CRL_Base as the gym's prefabs: its template entities saved in packages of their own
				UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(Prefab->GeneratedClass->GetDefaultObject<verse::entity>(), Case.Value);
				FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
				Prefabs.Add(Prefab);
			}
			// As the gym's map: every entity placed in the map saved in a package of its own
			UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity(), true);
			for (int32 Index = 0; Index < UE_ARRAY_COUNT(Instances); ++Index)
			{
				const TPair<const TCHAR*, bool>& Case = Instances[Index];
				verse::entity* Instance = PlaceInstance(*World, *Prefabs[Index]->GeneratedClass.Get(), Case.Key);
				UTEST_NOT_NULL(*FString::Printf(TEXT("[%s] the instance was placed"), Case.Key), Instance);
				verse::entity* X = FindChildByBaseName(*Instance, TEXT("entityX"));
				UTEST_NOT_NULL(*FString::Printf(TEXT("[%s] the instance has entityX"), Case.Key), X);
				verse::mesh_component* Mesh = X != nullptr ? UE::EntityMetaData::Tests::Utils::FindMeshComponent(*X) : nullptr;
				UTEST_NOT_NULL(*FString::Printf(TEXT("[%s] entityX has the cube mesh of its prefab's entityX"), Case.Key), Mesh);
				const FName MeshName = Mesh->GetFName();
				{
					const FScopedTransaction Transaction(NSLOCTEXT("EngineBugProbe", "RemoveInheritedComponent", "Remove inherited component"));
					UTEST_TRUE(*FString::Printf(TEXT("[%s] entityX removed the mesh"), Case.Key), UE::SceneGraphAPI::DestroyComponent(X, Mesh));
				}
				const FComponentRemovalKeys Keys = GetComponentRemovalKeys(*X, MeshName);
				AddInfo(FString::Printf(TEXT("[%s] Author: entityX's removals: %s; entityX's archetype's mesh: %s."), Case.Key, *FString::Join(Keys.RemoveKeys, TEXT(" | ")), *Keys.ArchetypeComponent));
				UTEST_TRUE(*FString::Printf(TEXT("[%s] in the session that removed it, the removal is keyed on entityX's archetype's mesh"), Case.Key), Keys.bKeyedOnArchetypeComponent);
			}
			UTEST_TRUE("CRL_Map was saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPackage));
			for (UEntityPrefab* Prefab : Prefabs)
			{
				UTEST_TRUE(*FString::Printf(TEXT("'%s' was saved"), *Prefab->GetName()), UE::EntityMetaData::Tests::Utils::SavePrefab(*Prefab));
			}
			return true;
		}

		if (Step == TEXT("Resave"))
		{
			// What the reinstancing during the load replaced: the prefabs' class default objects (Default__CRL_Base_C, Default__CRL_BaseIn_C), and the
			// objects under them (paths in a class default object, as "Default__CRL_Base_C:<child>")
			TSet<FString> ReinstancedDefaultObjects;
			TArray<FString> ReplacedUnderDefaultObjects;
			const FDelegateHandle Handle = FCoreUObjectDelegates::OnObjectsReinstanced.AddLambda([&ReinstancedDefaultObjects, &ReplacedUnderDefaultObjects](const TMap<UObject*, UObject*>& InReplaced)
			{
				for (const TPair<UObject*, UObject*>& Pair : InReplaced)
				{
					if (Pair.Key == nullptr)
					{
						continue;
					}
					if (Pair.Key->HasAnyFlags(RF_ClassDefaultObject) && Pair.Key->GetName().StartsWith(TEXT("Default__CRL_")))
					{
						ReinstancedDefaultObjects.Add(Pair.Key->GetName());
					}
					else if (Pair.Key->GetPathName().Contains(TEXT("Default__CRL_")))
					{
						ReplacedUnderDefaultObjects.Add(Pair.Key->GetPathName());
					}
				}
			});
			UWorld* World = LoadTestMap();
			FCoreUObjectDelegates::OnObjectsReinstanced.Remove(Handle);
			UTEST_NOT_NULL("CRL_Map is loaded", World);
			AddInfo(FString::Printf(TEXT("Resave: loading CRL_Map reinstanced: %s; objects under them the reinstancing replaced: %s."), *FString::Join(ReinstancedDefaultObjects.Array(), TEXT(", ")), ReplacedUnderDefaultObjects.IsEmpty() ? TEXT("none") : *FString::Join(ReplacedUnderDefaultObjects, TEXT(", "))));
			for (const TPair<const TCHAR*, bool>& Case : Instances)
			{
				UEntityPrefab* Prefab = LoadPrefab(PrefabPackage(Case.Value));
				const FString DefaultObjectName = FString::Printf(TEXT("Default__%s_C"), *FPackageName::GetShortName(PrefabPackage(Case.Value)));
				if (Prefab == nullptr || FBlueprintEditorUtils::IsCompileOnLoadDisabled(Prefab) || !ReinstancedDefaultObjects.Contains(DefaultObjectName))
				{
					AddError(FString::Printf(TEXT("[%s] Loading CRL_Map did not compile the instance's prefab on load and reinstance %s: the test no longer reaches the path KEB_ComponentRemovalLostOnCompileOnLoad needs; find how a load compiles a prefab now and update the test."), Case.Key, *DefaultObjectName));
					return false;
				}
			}

			TArray<UPackage*> ToSave;
			for (const TPair<const TCHAR*, bool>& Case : Instances)
			{
				verse::entity* Instance = nullptr;
				verse::entity* X = FindInstanceChild(*World, Case.Key, Instance);
				UTEST_NOT_NULL(*FString::Printf(TEXT("[%s] the instance and its entityX are loaded"), Case.Key), X);
				const FName MeshName = GetArchetypeMeshName(*X);
				UTEST_FALSE(*FString::Printf(TEXT("[%s] entityX's archetype has a mesh"), Case.Key), MeshName.IsNone());
				AddInfo(FString::Printf(TEXT("[%s] Resave: entityX is in the package '%s'."), Case.Key, *X->GetPackage()->GetName()));
				TestNull(*FString::Printf(TEXT("[%s] loading applied the file's removal: entityX has no mesh"), Case.Key), UE::EntityMetaData::Tests::Utils::FindMeshComponent(*X));

				const FComponentRemovalKeys Keys = GetComponentRemovalKeys(*X, MeshName);
				AddInfo(FString::Printf(TEXT("[%s] Resave: entityX's removals: %s; entityX's archetype's mesh: %s."), Case.Key, Keys.RemoveKeys.IsEmpty() ? TEXT("none") : *FString::Join(Keys.RemoveKeys, TEXT(" | ")), *Keys.ArchetypeComponent));
				if (Case.Value)
				{
					// The engine behavior: the removal no longer names the archetype's mesh, so the save of entityX writes none
					if (Keys.bKeyedOnArchetypeComponent)
					{
						AddError(FString::Printf(TEXT("[%s] %s (after the reinstancing, entityX's removal is still keyed on entityX's archetype's mesh)."), Case.Key, *Survives));
					}
					else if (Keys.RemoveKeys.IsEmpty())
					{
						AddError(FString::Printf(TEXT("[%s] %s. After the reinstancing, entityX's override set holds no Remove node at all: update the entry's Behavior and Engine rows."), Case.Key, *Changed));
					}
				}
				else if (!Keys.bKeyedOnArchetypeComponent)
				{
					AddError(FString::Printf(TEXT("[%s] %s (after the reinstancing, entityX's removal is no longer keyed on entityX's archetype's mesh)."), Case.Key, *InlineLost));
				}

				UE::EntityMetaData::FEntityMetaDataId InstanceId;
				bool bReadable = false;
				const TArray<FName> Removed = ReadRecordedRemovals(*World, Case.Key, InstanceId, bReadable);
				TestTrue(*FString::Printf(TEXT("[%s] entityX's record decodes"), Case.Key), bReadable);
				TestTrue(*FString::Printf(TEXT("[%s] before the resave, the files' record of entityX removes '%s' (it removes: %s)"), Case.Key, *MeshName.ToString(), *JoinNames(Removed)), Removed.Contains(MeshName));
				ToSave.AddUnique(X->GetPackage());
			}
			TArray<FString> SavedNames;
			for (const UPackage* Package : ToSave)
			{
				SavedNames.Add(Package->GetName());
			}
			AddInfo(FString::Printf(TEXT("Resave: saving entityX's packages, unchanged: %s."), *FString::Join(SavedNames, TEXT(", "))));
			UTEST_TRUE("entityX's packages were saved", UEditorLoadingAndSavingUtils::SavePackages(ToSave, /*bOnlyDirty*/ false));
			return true;
		}

		if (Step == TEXT("Check"))
		{
			UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
			UTEST_NOT_NULL("Class metadata is available", ClassMetaData);
			UWorld* World = LoadTestMap();
			UTEST_NOT_NULL("CRL_Map is loaded", World);
			for (const TPair<const TCHAR*, bool>& Case : Instances)
			{
				verse::entity* Instance = nullptr;
				const verse::entity* X = FindInstanceChild(*World, Case.Key, Instance);
				UTEST_NOT_NULL(*FString::Printf(TEXT("[%s] the instance and its entityX are loaded"), Case.Key), X);
				const FName MeshName = GetArchetypeMeshName(*X);
				UTEST_FALSE(*FString::Printf(TEXT("[%s] entityX's archetype has a mesh"), Case.Key), MeshName.IsNone());

				const verse::mesh_component* Mesh = UE::EntityMetaData::Tests::Utils::FindMeshComponent(*X);
				const bool bComponentBack = Mesh != nullptr && Mesh->GetFName() == MeshName;
				UE::EntityMetaData::FEntityMetaDataId InstanceId;
				bool bReadable = false;
				const TArray<FName> Removed = ReadRecordedRemovals(*World, Case.Key, InstanceId, bReadable);
				const bool bRecordRemoves = Removed.Contains(MeshName);
				AddInfo(FString::Printf(TEXT("[%s] Check: loading gives entityX %s; entityX's record removes: %s."), Case.Key, bComponentBack ? *FString::Printf(TEXT("its mesh '%s' back"), *MeshName.ToString()) : TEXT("no mesh"), *JoinNames(Removed)));
				TestTrue(*FString::Printf(TEXT("[%s] entityX's record decodes"), Case.Key), bReadable);

				// The metadata against loading: the record removes the mesh exactly when loading does
				TestTrue(FString::Printf(TEXT("[%s] the metadata agrees with loading: entityX's record %s '%s', and loading %s it"), Case.Key, bRecordRemoves ? TEXT("removes") : TEXT("does not remove"), *MeshName.ToString(), bComponentBack ? TEXT("gives") : TEXT("does not give")), bComponentBack != bRecordRemoves);
				UTEST_TRUE(*FString::Printf(TEXT("[%s] the instance is in the metadata"), Case.Key), InstanceId.IsSet());
				TArray<FString> LiveLines;
				DescribeLiveTree(*Instance, TEXT("Instance"), LiveLines);
				TArray<FString> MetaDataLines;
				DescribeMetaDataTree(UEntityWorldMetaData::Get(World)->GetStore(), InstanceId, TEXT("Instance"), ClassMetaData, MetaDataLines);
				CompareTrees(*this, FString::Printf(TEXT("%s map instance"), Case.Key), TEXT("loaded"), LiveLines, TEXT("metadata"), MetaDataLines, /*bRequireEqual*/ true);

				// Canary: with entityX in a package of its own, the save after the compile on load wrote no removal, so the mesh is back; with
				// entityX in its owner's package, the removal survives
				if (Case.Value && !bComponentBack)
				{
					AddError(FString::Printf(TEXT("[%s] %s (loading the resaved package keeps entityX's mesh removed)."), Case.Key, *Survives));
				}
				else if (!Case.Value && bComponentBack)
				{
					AddError(FString::Printf(TEXT("[%s] %s (loading the resaved package gives entityX its mesh back)."), Case.Key, *InlineLost));
				}
			}
			return true;
		}

		AddError(FString::Printf(TEXT("Unknown step '%s': use Author, Resave or Check."), *Step));
		return false;
	};

	// Each step starts as a new editor process would (ResetSessionForNextStep): Resave and Check load what the step before saved, so loading
	// CRL_Map loads CRL_Base from its file and compiles it on load
	const UE::EntityMetaData::Tests::Utils::FSessionResetSpec Reset
	{
		.PackageRoots = { Folder },
		.ClassNameTokens = { TEXT("CRL_") },
		.RescanPaths = { Folder },
	};
	for (const TCHAR* Step : { TEXT("Author"), TEXT("Resave"), TEXT("Check") })
	{
		const bool bStepPassed = RunStep(Step);
		UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, Reset, *FString::Printf(TEXT("ComponentRemovalLostOnCompileOnLoad after %s"), Step));
		if (!bStepPassed)
		{
			return false;
		}
	}
	return true;
}

DEFINE_LOG_CATEGORY_STATIC(LogComponentClassConflictProbe, Log, All);

namespace UE::EntityMetaData::Tests::ComponentClassConflictProbe
{

/** The short name both test component classes have. */
static const TCHAR* const ClassName = TEXT("entity_metadata_probe_conflict_component");

/**
 * The short name of the second pair of test component classes: package A's class (fields Value and Other) and package B's subclass of it
 * (adds Extra). Package B's plugin (CopterGame) depends on package A's (VerseContent), so B's Verse sees A's class.
 */
static const TCHAR* const SubClassName = TEXT("entity_metadata_probe_subclass_component");

/** The Verse names of the int fields the test classes have (each class has some of them). */
static const TCHAR* const FieldNames[] = { TEXT("Value"), TEXT("Other"), TEXT("Extra") };

/** The content root of the two Verse packages that each declare a class named ClassName in their root module. */
static const TCHAR* const PackageRootA = TEXT("/VerseContent/");
static const TCHAR* const PackageRootB = TEXT("/CopterGame/");

/** The Verse file of package A (the VerseContent plugin, Verse path /UnrealEngine.com/Tests), written and deleted by the test. */
static FString VerseFileA()
{
	return FPaths::Combine(FPaths::ProjectPluginsDir(), TEXT("VerseContent/Content"), TEXT("entity_metadata_probe_conflict_a.verse"));
}

/** The Verse file of package B (the CopterGame plugin, Verse path /UnrealEngine.com/CopterGame), written and deleted by the test. */
static FString VerseFileB()
{
	return FPaths::Combine(FPaths::ProjectPluginsDir(), TEXT("CopterGame/Content"), TEXT("entity_metadata_probe_conflict_b.verse"));
}

/**
 * The source of one package's classes: a component named ClassName with an editable int Value; then, for package A ("A"), a component named
 * SubClassName with the editable ints Value and Other, and for package B ("B"), a subclass of package A's SubClassName, of the same short name,
 * that adds the editable int Extra. InPackageLabel goes into the comments.
 */
static FString VerseSource(const TCHAR* InPackageLabel)
{
	FString Source = FString::Printf(TEXT("using { /Verse.org/SceneGraph }\r\nusing { /Verse.org/Simulation }\r\n\r\n# Test type of ManualOnly.EntityMetaData.Parity.ComponentClassConflict, package %s (written and deleted by the test)\r\n%s<public> := class<final_super>(component):\r\n    @editable\r\n    var Value<public> : int = 0\r\n"), InPackageLabel, ClassName);
	if (FCString::Strcmp(InPackageLabel, TEXT("A")) == 0)
	{
		Source += FString::Printf(TEXT("\r\n# Test type of ManualOnly.EntityMetaData.Parity.ComponentClassConflict, package A: the parent of package B's class of the same short name\r\n%s<public> := class<final_super>(component):\r\n    @editable\r\n    var Value<public> : int = 0\r\n    @editable\r\n    var Other<public> : int = 0\r\n"), SubClassName);
	}
	else
	{
		Source += FString::Printf(TEXT("\r\n# Test type of ManualOnly.EntityMetaData.Parity.ComponentClassConflict, package B: a subclass of package A's class of the same short name\r\n%s<public> := class<final_super>((/UnrealEngine.com:)Tests.%s):\r\n    @editable\r\n    var Extra<public> : int = 0\r\n"), SubClassName, SubClassName);
	}
	return Source;
}

/** The run's content folder (FScopedTestContentFolder), set by the test for its duration. */
static FString GContentFolder;

/** Names the steps observe, kept between the steps of the run: "<what>" -> component name. */
static TMap<FString, FName> GNames;

static FString PrefabPackage(const TCHAR* InKey)
{
	return GContentFolder / FString::Printf(TEXT("CCP_Prefab_%s"), InKey);
}

static FString MapPackage()
{
	return GContentFolder / TEXT("CCP_Map");
}

/** Reports one line both as a test message and in the log, so the log alone is a complete record of the run. */
static void Report(FAutomationTestBase& InTest, const FString& InLine)
{
	UE_LOGF(LogComponentClassConflictProbe, Display, "%ls", *InLine);
	InTest.AddInfo(InLine);
}

/** The live class named InClassName (ClassName or SubClassName) whose package is under InPackageRoot, or null. */
static UClass* FindProbeClass(const TCHAR* InPackageRoot, const TCHAR* InClassName = ClassName)
{
	for (TObjectIterator<UClass> It; It; ++It)
	{
		if (It->GetName() == InClassName && !It->HasAnyClassFlags(CLASS_NewerVersionExists) && It->GetOutermost()->GetName().StartsWith(InPackageRoot))
		{
			return *It;
		}
	}
	return nullptr;
}

/** Whether a class short name is one of the test classes' (ClassName or SubClassName). */
static bool IsProbeClassName(const FString& InName)
{
	return InName == ClassName || InName == SubClassName;
}

/** "A" or "B" for a class package under PackageRootA or PackageRootB, else the package name. */
static FString PackageLabel(const FString& InPackage)
{
	return InPackage.StartsWith(PackageRootA) ? FString(TEXT("A")) : (InPackage.StartsWith(PackageRootB) ? FString(TEXT("B")) : InPackage);
}

/** The int field of a probe component with the Verse name InVerseName; unset when the component has no such field. */
static TOptional<int64> GetField(const verse::component& InComponent, const TCHAR* InVerseName)
{
	const FNumericProperty* Field = CastField<FNumericProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(InComponent.GetClass(), InVerseName));
	return Field != nullptr ? TOptional<int64>(Field->GetSignedIntPropertyValue(Field->ContainerPtrToValuePtr<void>(&InComponent))) : TOptional<int64>();
}

/** The Value field of a probe component, read as an integer; INDEX_NONE when the component has no such field. */
static int64 GetValue(const verse::component& InComponent)
{
	return GetField(InComponent, TEXT("Value")).Get(INDEX_NONE);
}

/** Sets the int field InVerseName of a probe component the way the details panel does, so the override is recorded. */
static bool SetField(verse::component& InOutComponent, const TCHAR* InVerseName, int64 InValue)
{
	const FNumericProperty* Field = CastField<FNumericProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(InOutComponent.GetClass(), InVerseName));
	if (Field == nullptr)
	{
		return false;
	}
	UE::EntityMetaData::Tests::Utils::EditLikeDetailsPanel(*Field, [&]() { Field->SetIntPropertyValue(Field->ContainerPtrToValuePtr<void>(&InOutComponent), InValue); }, InOutComponent);
	return true;
}

/** Sets the Value field of a probe component the way the details panel does, so the override is recorded. */
static bool SetValue(verse::component& InOutComponent, int64 InValue)
{
	return SetField(InOutComponent, TEXT("Value"), InValue);
}

/** The fields of FieldNames a live component of SubClassName has, as " Value=N Other=M ..." (empty for the other classes). */
static FString DescribeSubClassValues(const verse::component& InComponent)
{
	FString Values;
	if (InComponent.GetClass()->GetName() == SubClassName)
	{
		for (const TCHAR* FieldName : FieldNames)
		{
			if (const TOptional<int64> Value = GetField(InComponent, FieldName))
			{
				Values += FString::Printf(TEXT(" %s=%lld"), FieldName, Value.GetValue());
			}
		}
	}
	return Values;
}

/** The fields of FieldNames the metadata's component of SubClassName has in its payload, in the form of DescribeSubClassValues. */
static FString DescribeSubClassValues(const FEntityMetaDataComposedComponent& InComponent)
{
	FString Values;
	for (const TCHAR* FieldName : FieldNames)
	{
		const FProperty* Field = nullptr;
		const void* Value = InComponent.FindPayloadValue(FName(FieldName), &Field);
		const FNumericProperty* Numeric = CastField<FNumericProperty>(Field);
		if (Value != nullptr && Numeric != nullptr)
		{
			Values += FString::Printf(TEXT(" %s=%lld"), FieldName, Numeric->GetSignedIntPropertyValue(Value));
		}
	}
	return Values;
}

/** The entity's probe components as "name package Value=N", sorted (A or B for the package of the class; Other and Extra too for SubClassName). */
static FString Describe(const verse::entity& InEntity)
{
	TArray<FString> Parts;
	for (TNonNullPtr<verse::component> Component : InEntity.GetComponents())
	{
		const FString Name = Component->GetClass()->GetName();
		if (!IsProbeClassName(Name))
		{
			continue;
		}
		const FString Label = PackageLabel(Component->GetClass()->GetOutermost()->GetName());
		Parts.Add(Name == SubClassName ? FString::Printf(TEXT("%s %s%s"), *Component->GetName(), *Label, *DescribeSubClassValues(*Component.Get())) : FString::Printf(TEXT("%s %s Value=%lld"), *Component->GetName(), *Label, GetValue(*Component.Get())));
	}
	Parts.Sort();
	return FString::Join(Parts, TEXT(", "));
}

/** The loaded entity's probe components in the form of DescribeMetaData: "name package", with the values for SubClassName, sorted. */
static FString DescribeForComparison(const verse::entity& InEntity)
{
	TArray<FString> Parts;
	for (TNonNullPtr<verse::component> Component : InEntity.GetComponents())
	{
		if (IsProbeClassName(Component->GetClass()->GetName()))
		{
			Parts.Add(FString::Printf(TEXT("%s %s%s"), *Component->GetName(), *PackageLabel(Component->GetClass()->GetOutermost()->GetName()), *DescribeSubClassValues(*Component.Get())));
		}
	}
	Parts.Sort();
	return FString::Join(Parts, TEXT(", "));
}

/** The probe components the metadata composes for an entity, as "name package", with the values for SubClassName, sorted. */
static FString DescribeMetaData(const UE::EntityMetaData::Read::FResolvedEntityTree& InTree, UE::EntityMetaData::Read::FResolvedEntityId InEntity)
{
	const UE::EntityMetaData::FMetaDataUseScope UseScope;
	TArray<FString> Parts;
	if (const FEntityMetaDataComposedRecord* Record = UE::EntityMetaData::Read::FindComposedRecord(InTree, InEntity))
	{
		TArray<TPair<FName, FTopLevelAssetPath>> Classes;
		UE::EntityMetaData::Read::GetComponentClasses(*Record, Classes);
		for (const TPair<FName, FTopLevelAssetPath>& Component : Classes)
		{
			const FString Name = Component.Value.GetAssetName().ToString();
			if (!IsProbeClassName(Name))
			{
				continue;
			}
			const FEntityMetaDataComposedComponent* Composed = Record->Components.Find(Component.Key);
			const FString Values = Name == SubClassName ? (Composed != nullptr ? DescribeSubClassValues(*Composed) : FString(TEXT(" (not composed)"))) : FString();
			Parts.Add(FString::Printf(TEXT("%s %s%s"), *Component.Key.ToString(), *PackageLabel(Component.Value.GetPackageName().ToString()), *Values));
		}
	}
	Parts.Sort();
	return FString::Join(Parts, TEXT(", "));
}

static verse::entity* PrefabRootOf(const UEntityPrefab* InPrefab)
{
	return InPrefab != nullptr && InPrefab->GeneratedClass != nullptr ? Cast<verse::entity>(InPrefab->GeneratedClass->GetDefaultObject()) : nullptr;
}

static UEntityPrefab* LoadPrefab(const TCHAR* InKey)
{
	const FString Package = PrefabPackage(InKey);
	return LoadObject<UEntityPrefab>(nullptr, *(Package + TEXT(".") + FPackageName::GetShortName(Package)));
}

/** The level root's child entity whose base name is InName (entity names get a unique suffix), or null. */
static verse::entity* FindLevelChild(UWorld& InWorld, const TCHAR* InName)
{
	ALevelEntity* LevelActor = ALevelEntity::GetOrCreateLevelEntityActor(InWorld.PersistentLevel);
	if (LevelActor == nullptr)
	{
		return nullptr;
	}
	for (TNonNullPtr<verse::entity> Child : LevelActor->GetLevelEntity()->GetEntities())
	{
		if (UE::EntityMetaData::Tests::GymLookup::BaseNameOf(Child->GetFName()) == FName(InName))
		{
			return Child.Get();
		}
	}
	return nullptr;
}

/** The entity's probe component of InClass, or null. */
static verse::component* FindProbeComponent(const verse::entity& InEntity, const UClass* InClass)
{
	for (TNonNullPtr<verse::component> Component : InEntity.GetComponents())
	{
		if (Component->GetClass() == InClass)
		{
			return Component.Get();
		}
	}
	return nullptr;
}

/** Adds a component of InClass as the details panel's add component menu does (UE::SceneGraphAPI::CreateComponent, in a transaction). */
static verse::component* AddLikeEditor(verse::entity& InOutEntity, UClass* InClass)
{
	const FScopedTransaction Transaction(NSLOCTEXT("EntityComponentClassConflictProbe", "AddComponent", "Add component"));
	return UE::SceneGraphAPI::CreateComponent(&InOutEntity, InClass);
}

/** Deletes a component as the editor's delete command does (Modify on the entity, then UE::SceneGraphAPI::DestroyComponent, in a transaction). */
static bool DeleteLikeEditor(verse::entity& InOutEntity, verse::component& InOutComponent)
{
	const FScopedTransaction Transaction(NSLOCTEXT("EntityComponentClassConflictProbe", "DeleteComponent", "Delete component"));
	InOutEntity.Modify();
	return UE::SceneGraphAPI::DestroyComponent(&InOutEntity, &InOutComponent);
}

/**
 * Reports the component classes of the session (every live class derived from verse::component) that share their short name with a class of
 * another package: what content in memory already has the situation the test builds.
 */
static void ReportSharedShortNames(FAutomationTestBase& InTest)
{
	TMap<FName, TArray<FString>> PackagesByName;
	for (TObjectIterator<UClass> It; It; ++It)
	{
		const FString Package = It->GetOutermost()->GetName();
		const FString Name = It->GetName();
		if (!It->IsChildOf(verse::component::StaticClass()) || It->HasAnyClassFlags(CLASS_NewerVersionExists | CLASS_Deprecated) || Package.StartsWith(TEXT("/Temp/")) || Package.StartsWith(TEXT("/Engine/Transient")) || Name.StartsWith(TEXT("SKEL_")) || Name.StartsWith(TEXT("REINST_")) || Name.StartsWith(TEXT("TRASHCLASS_")))
		{
			continue;
		}
		PackagesByName.FindOrAdd(It->GetFName()).AddUnique(Package);
	}
	TArray<FString> Shared;
	for (const TPair<FName, TArray<FString>>& Pair : PackagesByName)
	{
		if (Pair.Value.Num() > 1)
		{
			Shared.Add(FString::Printf(TEXT("%s (%s)"), *Pair.Key.ToString(), *FString::Join(Pair.Value, TEXT(", "))));
		}
	}
	Shared.Sort();
	Report(InTest, FString::Printf(TEXT("0. Component classes in memory: %d short names; %d of them are shared by classes of different packages%s%s"), PackagesByName.Num(), Shared.Num(), Shared.IsEmpty() ? TEXT("") : TEXT(": "), *FString::Join(Shared, TEXT("; "))));
}

} // namespace UE::EntityMetaData::Tests::ComponentClassConflictProbe

/**
 * Whether the editor gives two components of different classes the same name on two levels of one entity, when two Verse packages each declare a
 * component class of the same short name; and what loading then does.
 *
 * Why: the metadata's component class conflict cases (RecordLoadingRules::EComponentClassConflict) need two components of different classes under
 * one name, one on the inherited level and one on this level. The editor names a new component after its class's short name plus an index
 * (KEB_ComponentNamesAreClassAndIndex), and the package of the class is not part of the name.
 *
 * The two classes: entity_metadata_probe_conflict_component, declared in the root module of two Verse packages, VerseContent (A, Verse path
 * /UnrealEngine.com/Tests) and CopterGame (B, Verse path /UnrealEngine.com/CopterGame), each with an editable int Value. The test writes the two
 * Verse files, builds Verse, and deletes them at the end. Components are added with UE::SceneGraphAPI::CreateComponent and deleted with
 * UE::SceneGraphAPI::DestroyComponent, as the editor's details panel and delete command do; no name is chosen by the test.
 *
 * The subclass pair, for EComponentClassConflict::ReadOverSubclass: entity_metadata_probe_subclass_component, declared in package A (editable ints
 * Value and Other) and in package B as a subclass of package A's (adds the editable int Extra). B's Verse sees A's class because the CopterGame
 * plugin depends on the VerseContent plugin. B names the parent as (/UnrealEngine.com:)Tests.entity_metadata_probe_subclass_component: the
 * qualifier (/UnrealEngine.com/Tests:) does not find it (unknown identifier), and a using of /UnrealEngine.com/Tests makes B's class ambiguous.
 * Below, "SA" is package A's class of the pair and "SB" package B's subclass. Record rules registered for SA for the test's duration (inherited
 * by SB) record the editable fields, so that the metadata's values can be compared with loading's.
 *
 * Content (a folder of its own per run, deleted at the end): the prefabs CCP_Prefab_Add (empty), CCP_Prefab_Replace and CCP_Prefab_Reclass
 * (each with an A), CCP_Prefab_Base (empty), CCP_Prefab_Derived (a prefab of CCP_Prefab_Base that adds an A), CCP_Prefab_SubAdd (empty) and
 * CCP_Prefab_SubReclass (with an SA); the map CCP_Map with the instances CCP_Add (of CCP_Prefab_Add), CCP_Replace (of CCP_Prefab_Replace),
 * CCP_Reclass (of CCP_Prefab_Reclass), CCP_SubAdd (of CCP_Prefab_SubAdd) and CCP_SubReclass (of CCP_Prefab_SubReclass).
 *
 * Steps, the session reset between two steps as a new editor process would start (UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep):
 *   1. Author: CCP_Add adds an A (the story of EComponentClassConflict::Rename); CCP_Replace deletes the A it inherits and adds a B
 *      (ReplaceInPlace); CCP_Reclass sets Value 7 on the A it inherits (LeaveOut); CCP_Prefab_Derived adds an A, Value 5 (ReadAsInheritedClass);
 *      CCP_SubAdd adds an SA, Value 9 (ReadOverSubclass, the level's component added); CCP_SubReclass sets Value 7 on the SA it inherits
 *      (ReadOverSubclass, the level's component modified). Saved.
 *   2. Mutate: CCP_Prefab_Add adds a B; CCP_Prefab_Reclass deletes its A and adds a B; CCP_Prefab_Base adds a B; CCP_Prefab_SubAdd adds an SB,
 *      Value 2, Other 4, Extra 6; CCP_Prefab_SubReclass deletes its SA and adds an SB, Other 4, Extra 6. Saved.
 *   3. Check: the map's metadata read without loading it; the map loaded; CCP_Prefab_Derived loaded.
 * ReadOverSubclass needs the inherited component to be of a subclass of the level component's class, so the level holds SA and the inherited
 * level SB: the level's SA comes first (added, or modified on the inherited SA), and the inherited level gets its SB under the same name later.
 *
 * Results: each step reports the names the editor gave and the components loading gives; "collision" lines say whether a component of A and one
 * of B got the same name on two levels. Checked: that the names collide (the editor names components by class short name and index) and that
 * the metadata lists the components loading gives on the map's instances, with the values of the subclass pair's components.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityComponentClassConflictProbeTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.ComponentClassConflict", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityComponentClassConflictProbeTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	using namespace UE::EntityMetaData::Tests::ComponentClassConflictProbe;
	using namespace UE::EntityMetaData;
	// Its own, not another test's of the same translation unit in a unity build
	using UE::EntityMetaData::Tests::ComponentClassConflictProbe::PrefabRootOf;
	using UE::EntityMetaData::Tests::ComponentClassConflictProbe::LoadPrefab;
	using UE::EntityMetaData::Tests::ComponentClassConflictProbe::FindLevelChild;
	using UE::EntityMetaData::Tests::ComponentClassConflictProbe::PrefabPackage;
	using UE::EntityMetaData::Tests::ComponentClassConflictProbe::MapPackage;
	using UE::EntityMetaData::Tests::ComponentClassConflictProbe::Report;

	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ComponentClassConflictProbe"));
	TGuardValue<FString> ContentFolderGuard(GContentFolder, TestContent.GetPackagePath());
	GNames.Reset();

	// The two Verse files: written, built; deleted and built again at the end, so that their classes are dropped
	ON_SCOPE_EXIT
	{
		IFileManager::Get().Delete(*VerseFileA(), /*RequireExists*/ false);
		IFileManager::Get().Delete(*VerseFileB(), /*RequireExists*/ false);
		IAssetRegistry::GetChecked().ScanFilesSynchronous({ VerseFileA() }, /*bForceRescan*/ true);
		UE::EntityMetaData::Tests::Utils::BuildVerseAsNewSession(*this, VerseFileB());
		GNames.Reset();
	};
	// Files an earlier run left (an editor that crashed or was ended) are deleted before the writes
	IFileManager::Get().Delete(*VerseFileA(), /*RequireExists*/ false);
	IFileManager::Get().Delete(*VerseFileB(), /*RequireExists*/ false);
	UTEST_TRUE("Verse file of package A written", FFileHelper::SaveStringToFile(VerseSource(TEXT("A")), *VerseFileA()));
	UTEST_TRUE("Verse file of package B written", FFileHelper::SaveStringToFile(VerseSource(TEXT("B")), *VerseFileB()));
	IAssetRegistry::GetChecked().ScanFilesSynchronous({ VerseFileA() }, /*bForceRescan*/ true);
	UTEST_TRUE("Verse builds with both files", UE::EntityMetaData::Tests::Utils::BuildVerseAsNewSession(*this, VerseFileB()));
	{
		const UClass* ClassA = FindProbeClass(PackageRootA);
		const UClass* ClassB = FindProbeClass(PackageRootB);
		Report(*this, FString::Printf(TEXT("0. Classes: A '%s', B '%s'"), *GetPathNameSafe(ClassA), *GetPathNameSafe(ClassB)));
		UTEST_TRUE("Both test classes exist, of the same short name in two packages", ClassA != nullptr && ClassB != nullptr && ClassA != ClassB && ClassA->GetFName() == ClassB->GetFName());
		const UClass* SubClassA = FindProbeClass(PackageRootA, SubClassName);
		const UClass* SubClassB = FindProbeClass(PackageRootB, SubClassName);
		Report(*this, FString::Printf(TEXT("0. Subclass pair: A '%s', B '%s' (super '%s')"), *GetPathNameSafe(SubClassA), *GetPathNameSafe(SubClassB), SubClassB != nullptr ? *GetPathNameSafe(SubClassB->GetSuperClass()) : TEXT("")));
		UTEST_TRUE("The subclass pair exists: package B's class derives from package A's class of the same short name", SubClassA != nullptr && SubClassB != nullptr && SubClassA != SubClassB && SubClassA->GetFName() == SubClassB->GetFName() && SubClassB->IsChildOf(SubClassA));
		ReportSharedShortNames(*this);
	}

	// The subclass pair's editable fields recorded (rules found for package B's subclass through its parent), so values can be compared
	const UE::EntityMetaData::Tests::Hooks::FScopedComponentRecordRules SubClassRules([]() -> const UClass* { return FindProbeClass(PackageRootA, SubClassName); }, [](const UObject&)
	{
		const UClass* Parent = FindProbeClass(PackageRootA, SubClassName);
		UE::EntityMetaData::Rules::FComponentRecordRules RecordRules;
		RecordRules.ShouldRecord = [Parent](const UObject& Object, const FProperty& Property)
		{
			return Parent != nullptr && Property.HasAnyPropertyFlags(CPF_Edit) && Property.GetOwnerClass() != nullptr && Property.GetOwnerClass()->IsChildOf(Parent);
		};
		return RecordRules;
	});

	const auto CheckCollision = [&](const TCHAR* InStory, const TCHAR* InFirst, const TCHAR* InSecond)
	{
		const FName First = GNames.FindRef(InFirst);
		const FName Second = GNames.FindRef(InSecond);
		Report(*this, FString::Printf(TEXT("   collision %s: %s '%s', %s '%s': %s"), InStory, InFirst, *First.ToString(), InSecond, *Second.ToString(), First == Second ? TEXT("same name") : TEXT("different names")));
		TestTrue(FString::Printf(TEXT("%s: the editor gives a component of A and a component of B the same name on two levels (%s '%s', %s '%s'); if not, the class conflict cases may be unreachable in the editor"), InStory, InFirst, *First.ToString(), InSecond, *Second.ToString()), !First.IsNone() && First == Second);
	};

	const auto RunStep = [&](const FString& Step) -> bool
	{
		UClass* ClassA = FindProbeClass(PackageRootA);
		UClass* ClassB = FindProbeClass(PackageRootB);
		UTEST_NOT_NULL("Test class A is in memory", ClassA);
		UTEST_NOT_NULL("Both test classes are in memory", ClassB);
		UClass* SubClassA = FindProbeClass(PackageRootA, SubClassName);
		UClass* SubClassB = FindProbeClass(PackageRootB, SubClassName);
		UTEST_NOT_NULL("Subclass A is in memory", SubClassA);
		UTEST_NOT_NULL("Both classes of the subclass pair are in memory", SubClassB);
		const FString MapFilename = FPackageName::LongPackageNameToFilename(MapPackage(), FPackageName::GetMapPackageExtension());

		if (Step == TEXT("Author"))
		{
			TMap<FString, UEntityPrefab*> Prefabs;
			for (const TCHAR* Key : { TEXT("Add"), TEXT("Replace"), TEXT("Reclass"), TEXT("Base"), TEXT("SubAdd"), TEXT("SubReclass") })
			{
				UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), FPackageName::GetShortName(PrefabPackage(Key)), PrefabPackage(Key));
				UTEST_NOT_NULL(*FString::Printf(TEXT("Prefab %s created"), Key), Prefab);
				if (FCString::Strcmp(Key, TEXT("Replace")) == 0 || FCString::Strcmp(Key, TEXT("Reclass")) == 0)
				{
					verse::component* Added = AddLikeEditor(*PrefabRootOf(Prefab), ClassA);
					UTEST_NOT_NULL(*FString::Printf(TEXT("Prefab %s adds an A"), Key), Added);
					GNames.Add(FString::Printf(TEXT("Prefab_%s A"), Key), Added->GetFName());
				}
				if (FCString::Strcmp(Key, TEXT("SubReclass")) == 0)
				{
					verse::component* Added = AddLikeEditor(*PrefabRootOf(Prefab), SubClassA);
					UTEST_NOT_NULL("Prefab SubReclass adds an SA", Added);
					GNames.Add(TEXT("Prefab_SubReclass SA"), Added->GetFName());
				}
				UTEST_TRUE(*FString::Printf(TEXT("Prefab %s saved"), Key), UE::EntityMetaData::Tests::Utils::SavePrefab(*Prefab));
				Prefabs.Add(Key, Prefab);
			}
			{
				UEntityPrefab* Derived = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(Prefabs[TEXT("Base")]->GeneratedClass), FPackageName::GetShortName(PrefabPackage(TEXT("Derived"))), PrefabPackage(TEXT("Derived")));
				UTEST_NOT_NULL("Prefab Derived created", Derived);
				verse::component* Added = AddLikeEditor(*PrefabRootOf(Derived), ClassA);
				UTEST_NOT_NULL("Prefab Derived adds an A", Added);
				UTEST_TRUE("Prefab Derived sets Value 5 on its A", SetValue(*Added, 5));
				GNames.Add(TEXT("Prefab_Derived A"), Added->GetFName());
				Report(*this, FString::Printf(TEXT("1. Author: CCP_Prefab_Derived [%s]"), *Describe(*PrefabRootOf(Derived))));
				UTEST_TRUE("Prefab Derived saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*Derived));
			}

			UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
			UTEST_TRUE("Map saved (first)", UEditorLoadingAndSavingUtils::SaveMap(World, MapPackage()));
			World = GEditor->GetEditorWorldContext().World();
			verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
			for (const TPair<const TCHAR*, const TCHAR*>& Spec : { TPair<const TCHAR*, const TCHAR*>(TEXT("CCP_Add"), TEXT("Add")), TPair<const TCHAR*, const TCHAR*>(TEXT("CCP_Replace"), TEXT("Replace")), TPair<const TCHAR*, const TCHAR*>(TEXT("CCP_Reclass"), TEXT("Reclass")), TPair<const TCHAR*, const TCHAR*>(TEXT("CCP_SubAdd"), TEXT("SubAdd")), TPair<const TCHAR*, const TCHAR*>(TEXT("CCP_SubReclass"), TEXT("SubReclass")) })
			{
				verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Prefabs[Spec.Value]->GeneratedClass)).SetEntityName(Spec.Key));
				UTEST_NOT_NULL(*FString::Printf(TEXT("%s placed"), Spec.Key), Instance);
			}
			UTEST_TRUE("Map saved (instances)", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ GContentFolder }, /*bSaveMapPackages*/ true));
			World = GEditor->GetEditorWorldContext().World();

			verse::entity* Add = FindLevelChild(*World, TEXT("CCP_Add"));
			UTEST_NOT_NULL("CCP_Add found", Add);
			verse::component* AddedA = AddLikeEditor(*Add, ClassA);
			UTEST_NOT_NULL("CCP_Add adds an A", AddedA);
			GNames.Add(TEXT("CCP_Add A"), AddedA->GetFName());
			Report(*this, FString::Printf(TEXT("1. Author: CCP_Add [%s]"), *Describe(*Add)));

			verse::entity* Replace = FindLevelChild(*World, TEXT("CCP_Replace"));
			UTEST_NOT_NULL("CCP_Replace found", Replace);
			verse::component* InheritedA = FindProbeComponent(*Replace, ClassA);
			UTEST_NOT_NULL("CCP_Replace inherits an A", InheritedA);
			UTEST_TRUE("CCP_Replace deletes the A it inherits", DeleteLikeEditor(*Replace, *InheritedA));
			verse::component* AddedB = AddLikeEditor(*Replace, ClassB);
			UTEST_NOT_NULL("CCP_Replace adds a B", AddedB);
			GNames.Add(TEXT("CCP_Replace B"), AddedB->GetFName());
			Report(*this, FString::Printf(TEXT("1. Author: CCP_Replace [%s]"), *Describe(*Replace)));
			CheckCollision(TEXT("ReplaceInPlace"), TEXT("Prefab_Replace A"), TEXT("CCP_Replace B"));

			verse::entity* Reclass = FindLevelChild(*World, TEXT("CCP_Reclass"));
			UTEST_NOT_NULL("CCP_Reclass found", Reclass);
			verse::component* ReclassA = FindProbeComponent(*Reclass, ClassA);
			UTEST_NOT_NULL("CCP_Reclass inherits an A", ReclassA);
			UTEST_TRUE("CCP_Reclass sets Value 7 on the A it inherits", SetValue(*ReclassA, 7));
			Report(*this, FString::Printf(TEXT("1. Author: CCP_Reclass [%s]"), *Describe(*Reclass)));

			verse::entity* SubAdd = FindLevelChild(*World, TEXT("CCP_SubAdd"));
			UTEST_NOT_NULL("CCP_SubAdd found", SubAdd);
			verse::component* AddedSA = AddLikeEditor(*SubAdd, SubClassA);
			UTEST_NOT_NULL("CCP_SubAdd adds an SA", AddedSA);
			UTEST_TRUE("CCP_SubAdd sets Value 9 on its SA", SetValue(*AddedSA, 9));
			GNames.Add(TEXT("CCP_SubAdd SA"), AddedSA->GetFName());
			Report(*this, FString::Printf(TEXT("1. Author: CCP_SubAdd [%s]"), *Describe(*SubAdd)));

			verse::entity* SubReclass = FindLevelChild(*World, TEXT("CCP_SubReclass"));
			UTEST_NOT_NULL("CCP_SubReclass found", SubReclass);
			verse::component* InheritedSA = FindProbeComponent(*SubReclass, SubClassA);
			UTEST_NOT_NULL("CCP_SubReclass inherits an SA", InheritedSA);
			UTEST_TRUE("CCP_SubReclass sets Value 7 on the SA it inherits", SetValue(*InheritedSA, 7));
			Report(*this, FString::Printf(TEXT("1. Author: CCP_SubReclass [%s]"), *Describe(*SubReclass)));

			UTEST_TRUE("Map saved (instance edits)", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ GContentFolder }, /*bSaveMapPackages*/ true));
			return true;
		}

		if (Step == TEXT("Mutate"))
		{
			{
				UEntityPrefab* Prefab = LoadPrefab(TEXT("Add"));
				UTEST_NOT_NULL("Prefab Add loaded", Prefab);
				verse::component* AddedB = AddLikeEditor(*PrefabRootOf(Prefab), ClassB);
				UTEST_NOT_NULL("Prefab Add adds a B", AddedB);
				GNames.Add(TEXT("Prefab_Add B"), AddedB->GetFName());
				Report(*this, FString::Printf(TEXT("2. Mutate: CCP_Prefab_Add [%s]"), *Describe(*PrefabRootOf(Prefab))));
				CheckCollision(TEXT("Rename"), TEXT("CCP_Add A"), TEXT("Prefab_Add B"));
				UTEST_TRUE("Prefab Add saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*Prefab));
			}
			{
				UEntityPrefab* Prefab = LoadPrefab(TEXT("Reclass"));
				UTEST_NOT_NULL("Prefab Reclass loaded", Prefab);
				verse::entity* Root = PrefabRootOf(Prefab);
				verse::component* OldA = FindProbeComponent(*Root, ClassA);
				UTEST_NOT_NULL("Prefab Reclass has its A", OldA);
				UTEST_TRUE("Prefab Reclass deletes its A", DeleteLikeEditor(*Root, *OldA));
				verse::component* AddedB = AddLikeEditor(*Root, ClassB);
				UTEST_NOT_NULL("Prefab Reclass adds a B", AddedB);
				GNames.Add(TEXT("Prefab_Reclass B"), AddedB->GetFName());
				Report(*this, FString::Printf(TEXT("2. Mutate: CCP_Prefab_Reclass [%s]"), *Describe(*Root)));
				CheckCollision(TEXT("LeaveOut"), TEXT("Prefab_Reclass A"), TEXT("Prefab_Reclass B"));
				UTEST_TRUE("Prefab Reclass saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*Prefab));
			}
			{
				UEntityPrefab* Prefab = LoadPrefab(TEXT("Base"));
				UTEST_NOT_NULL("Prefab Base loaded", Prefab);
				verse::component* AddedB = AddLikeEditor(*PrefabRootOf(Prefab), ClassB);
				UTEST_NOT_NULL("Prefab Base adds a B", AddedB);
				UTEST_TRUE("Prefab Base sets Value 3 on its B", SetValue(*AddedB, 3));
				GNames.Add(TEXT("Prefab_Base B"), AddedB->GetFName());
				Report(*this, FString::Printf(TEXT("2. Mutate: CCP_Prefab_Base [%s]"), *Describe(*PrefabRootOf(Prefab))));
				CheckCollision(TEXT("ReadAsInheritedClass"), TEXT("Prefab_Derived A"), TEXT("Prefab_Base B"));
				UTEST_TRUE("Prefab Base saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*Prefab));
			}
			{
				UEntityPrefab* Prefab = LoadPrefab(TEXT("SubAdd"));
				UTEST_NOT_NULL("Prefab SubAdd loaded", Prefab);
				verse::component* AddedSB = AddLikeEditor(*PrefabRootOf(Prefab), SubClassB);
				UTEST_NOT_NULL("Prefab SubAdd adds an SB", AddedSB);
				UTEST_TRUE("Prefab SubAdd sets Value 2, Other 4 and Extra 6 on its SB", SetField(*AddedSB, TEXT("Value"), 2) && SetField(*AddedSB, TEXT("Other"), 4) && SetField(*AddedSB, TEXT("Extra"), 6));
				GNames.Add(TEXT("Prefab_SubAdd SB"), AddedSB->GetFName());
				Report(*this, FString::Printf(TEXT("2. Mutate: CCP_Prefab_SubAdd [%s]"), *Describe(*PrefabRootOf(Prefab))));
				CheckCollision(TEXT("ReadOverSubclass (added)"), TEXT("CCP_SubAdd SA"), TEXT("Prefab_SubAdd SB"));
				UTEST_TRUE("Prefab SubAdd saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*Prefab));
			}
			{
				UEntityPrefab* Prefab = LoadPrefab(TEXT("SubReclass"));
				UTEST_NOT_NULL("Prefab SubReclass loaded", Prefab);
				verse::entity* Root = PrefabRootOf(Prefab);
				verse::component* OldSA = FindProbeComponent(*Root, SubClassA);
				UTEST_NOT_NULL("Prefab SubReclass has its SA", OldSA);
				UTEST_TRUE("Prefab SubReclass deletes its SA", DeleteLikeEditor(*Root, *OldSA));
				verse::component* AddedSB = AddLikeEditor(*Root, SubClassB);
				UTEST_NOT_NULL("Prefab SubReclass adds an SB", AddedSB);
				UTEST_TRUE("Prefab SubReclass sets Other 4 and Extra 6 on its SB", SetField(*AddedSB, TEXT("Other"), 4) && SetField(*AddedSB, TEXT("Extra"), 6));
				GNames.Add(TEXT("Prefab_SubReclass SB"), AddedSB->GetFName());
				Report(*this, FString::Printf(TEXT("2. Mutate: CCP_Prefab_SubReclass [%s]"), *Describe(*Root)));
				CheckCollision(TEXT("ReadOverSubclass (modified)"), TEXT("Prefab_SubReclass SA"), TEXT("Prefab_SubReclass SB"));
				UTEST_TRUE("Prefab SubReclass saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*Prefab));
			}
			return true;
		}

		if (Step != TEXT("Check"))
		{
			AddError(FString::Printf(TEXT("Unknown step '%s' (Author, Mutate or Check)."), *Step));
			return false;
		}

		TMap<FString, FString> FromMetaData;
		{
			UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
			UTEST_NOT_NULL("Class metadata", ClassMetaData);
			ClassMetaData->Reset();
			FScanOptions Options;
			Options.ClassProvider = ClassMetaData;
			FEntityMetaDataStore Store;
			FScanResult ScanResult;
			UTEST_TRUE("The map's metadata was read", ScanPackageMetaData(MapFilename, FName(*MapPackage()), Options, Store, &ScanResult));
			Compose::ComposeDirtyEntities(ClassMetaData, Store);
			const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
			Tree->ForEachDepthFirst([&](Read::FResolvedEntityId Entity, int32 Depth)
			{
				const FString Name = UE::EntityMetaData::Tests::GymLookup::BaseNameOf(Tree->GetName(Entity)).ToString();
				if (Name.StartsWith(TEXT("CCP_")))
				{
					const FEntityMetaDataId StoreEntityId = Tree->GetStoreEntityId(Entity);
					const FString Issues = StoreEntityId.IsSet() ? LexToString(Store.GetEntityIssues(StoreEntityId)) : FString(TEXT("(no record)"));
					FromMetaData.Add(Name, DescribeMetaData(*Tree, Entity));
					Report(*this, FString::Printf(TEXT("3. Check, metadata: %s [%s], issues %s"), *Name, *FromMetaData[Name], *Issues));
				}
			});
		}

		// Loaded as the editor opens a map, so that its entities are initialized
		UWorld* World = UEditorLoadingAndSavingUtils::LoadMap(MapFilename);
		UTEST_NOT_NULL("The map loads", World);
		for (const TCHAR* Name : { TEXT("CCP_Add"), TEXT("CCP_Replace"), TEXT("CCP_Reclass"), TEXT("CCP_SubAdd"), TEXT("CCP_SubReclass") })
		{
			const verse::entity* Loaded = FindLevelChild(*World, Name);
			if (!TestNotNull(*FString::Printf(TEXT("%s loads"), Name), Loaded))
			{
				continue;
			}
			Report(*this, FString::Printf(TEXT("3. Check, loading: %s [%s]"), Name, *Describe(*Loaded)));
			const FString* Observed = FromMetaData.Find(Name);
			if (TestNotNull(*FString::Printf(TEXT("%s: the metadata lists the instance"), Name), Observed))
			{
				TestEqual(*FString::Printf(TEXT("%s: the metadata lists the components loading gives (names, classes, and the subclass pair's values)"), Name), *Observed, DescribeForComparison(*Loaded));
			}
		}
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		const UEntityPrefab* Derived = LoadPrefab(TEXT("Derived"));
		UTEST_NOT_NULL("Prefab Derived loads", PrefabRootOf(Derived));
		Report(*this, FString::Printf(TEXT("3. Check, loading: CCP_Prefab_Derived [%s]"), *Describe(*PrefabRootOf(Derived))));
		return true;
	};

	const UE::EntityMetaData::Tests::Utils::FSessionResetSpec Reset
	{
		.PackageRoots = { GContentFolder },
		.ClassNameTokens = { TEXT("CCP_Prefab_") },
		.RescanPaths = { GContentFolder },
	};
	for (const TCHAR* Step : { TEXT("Author"), TEXT("Mutate"), TEXT("Check") })
	{
		const bool bStepPassed = RunStep(Step);
		UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, Reset, *FString::Printf(TEXT("ComponentClassConflictProbe after %s"), Step));
		if (!bStepPassed)
		{
			return false;
		}
	}
	return true;
}

DEFINE_LOG_CATEGORY_STATIC(LogComponentDedupProbe, Log, All);

/**
 * A probe of what happens to an entity's Components array when a placed prefab instance and its template disagree
 * about which component of a given key type (component::GetComponentKeyType) the entity has.
 *
 * Split into three steps that must each start as a new editor process would, in order, so that every "after reload"
 * observation comes from a fresh load from disk rather than from objects still in memory (one session, reset between steps):
 *   Step1_Author:              builds a prefab and a map of its instances, saves both, then edits the instances.
 *   Step2_Reload:              reloads and reports the instance edits, then adds a mesh to a template entity.
 *   Step3_ReloadAfterPrefabEdit: reloads and reports the entity that now has a mesh from both instance and template.
 *
 * Every step writes files in the run's own folder (FScopedTestContentFolder), deleted at the end.
 *
 * The content, with a prefab DedupProbe_Prefab whose template is a root DedupProbeRoot (truck mesh), its child CubeChild (cube mesh) and
 * CubeChild's child Leaf (no mesh), and three instances of the prefab placed in the probe's map:
 *   B1_SameClass:  the instance replaces the root's truck mesh by another truck mesh (same class).
 *   B2_OtherClass: the instance replaces the root's truck mesh by a cube mesh (another mesh class).
 *   B3_PlainAdd:   the instance adds a cone mesh to its Leaf, which has no mesh in the template.
 *   B4 (Step2):    the prefab's template adds a cylinder mesh to its own Leaf, so B3_PlainAdd's Leaf now gets a mesh from both the
 *                  instance (the cone) and the template (the cylinder).
 *
 * Steps 2 and 3 are the canary of KEB_OneComponentPerKeyTypeAfterLoad (see EntityMetaDataKnownEngineBehaviors.h): B3_PlainAdd's
 * Leaf must keep exactly one mesh, the cone (the instance's own addition wins over the template's cylinder), both after the prefab compile
 * reinstances the instance (Step2) and after a fresh load (Step3).
 *
 * Component edits go through UE::SceneGraphAPI::DestroyComponent and UE::SceneGraphAPI::CreateComponent inside a
 * transaction, which is the path the entity details panel uses to remove and replace a component. That path brackets
 * the array change with PreEditChange and PostEditChangeChainProperty on the entity's Components property, which is
 * how the override system hears about it.
 */
namespace UE::EntityMetaData::Tests::ComponentDedupProbe
{

namespace GymLookup = UE::EntityMetaData::Tests::GymLookup;

/** The run's content folder (UE::EntityMetaData::Tests::FScopedTestContentFolder), set by the test for its duration. */
static FString GProbePath;

static FString MapPackageName()
{
	return GProbePath / TEXT("DedupProbe_Map");
}

static FString PrefabPackageName()
{
	return GProbePath / TEXT("DedupProbe_Prefab");
}

static FString PrefabObjectPath()
{
	return PrefabPackageName() + TEXT(".DedupProbe_Prefab");
}

static const TCHAR* TruckClassPath = UE::EntityMetaData::Tests::Content::Assets::TruckMeshClassPath;

/** Base names of the entities the probe authors. Entity creation appends a universally unique suffix to each. */
static const FName RootName(TEXT("DedupProbeRoot"));
static const FName CubeChildName(TEXT("CubeChild"));
static const FName LeafName(TEXT("Leaf"));
static const FName InstanceSameClassName(TEXT("B1_SameClass"));
static const FName InstanceOtherClassName(TEXT("B2_OtherClass"));
static const FName InstancePlainAddName(TEXT("B3_PlainAdd"));

/** Reports one line both as a test message and in the log, so the log alone is a complete record of the run. */
static void Report(FAutomationTestBase& InTest, const FString& InLine)
{
	UE_LOGF(LogComponentDedupProbe, Display, "%ls", *InLine);
	InTest.AddInfo(InLine);
}

static UClass* LoadMeshClass(const TCHAR* InPath)
{
	return LoadClass<verse::mesh_component>(nullptr, InPath);
}

static UClass* LoadShapeClass(const TCHAR* InShapeName)
{
	return LoadMeshClass(*FString::Printf(TEXT("/VerseEngineAssets/_Verse/VNI/VerseEngineAssets.%s"), InShapeName));
}

static verse::component* FindMesh(TNotNull<const verse::entity*> InEntity)
{
	for (TNonNullPtr<verse::component> Component : InEntity->GetComponents())
	{
		if (Component->GetClass()->IsChildOf(verse::mesh_component::StaticClass()))
		{
			return Component;
		}
	}

	return nullptr;
}

static verse::entity* GetLevelRoot(TNotNull<UWorld*> InWorld)
{
	return ALevelEntity::GetOrCreateLevelEntityActor(InWorld->PersistentLevel)->GetLevelEntity();
}

static UWorld* GetEditorWorld()
{
	return GEditor != nullptr ? GEditor->GetEditorWorldContext().World() : nullptr;
}

static verse::entity* GetPrefabTemplate(UEntityPrefab& InPrefab)
{
	UClass* GeneratedClass = InPrefab.GeneratedClass.Get();
	return GeneratedClass != nullptr ? GeneratedClass->GetDefaultObject<verse::entity>() : nullptr;
}

using UE::EntityMetaData::Tests::Utils::SavePrefab;

/** The override set of one object as report lines, one per node, indented by depth. */
static void ReportOverrides(FAutomationTestBase& InTest, const FString& InIndent, const UObject* InObject)
{
	if (!FOverridableManager::Get().IsEnabled(InObject))
	{
		Report(InTest, FString::Printf(TEXT("%soverrides: <overridable serialization not enabled>"), *InIndent));
		return;
	}

	const FOverriddenPropertySet* Set = FOverridableManager::Get().GetOverriddenProperties(InObject);
	if (Set == nullptr)
	{
		Report(InTest, FString::Printf(TEXT("%soverrides: <no set>"), *InIndent));
		return;
	}

	TArray<FString> Lines;
	Set->ToDebugString().ParseIntoArrayLines(Lines, /*InCullEmpty*/ true);
	Report(InTest, FString::Printf(TEXT("%soverrides (WasAdded=%d):"), *InIndent, Set->WasAdded() ? 1 : 0));
	for (const FString& Line : Lines)
	{
		Report(InTest, FString::Printf(TEXT("%s  | %s"), *InIndent, *Line));
	}
}

/**
 * An entity, its raw Components array in order (nulls and placeholders included), each component's archetype, and the
 * override sets of the entity and its components; then the same for every child.
 */
static void ReportEntity(FAutomationTestBase& InTest, const FString& InLabel, TNotNull<const verse::entity*> InEntity, int32 InDepth = 0)
{
	const FString Indent = FString::ChrN(InDepth * 2, TEXT(' '));
	const UObject* EntityArchetype = InEntity->GetArchetype();
	Report(InTest, FString::Printf(TEXT("%s[%s] entity '%s' class '%s' archetype '%s'"), *Indent, *InLabel, *InEntity->GetName(), *InEntity->GetClass()->GetName(), *GetPathNameSafe(EntityArchetype)));

	FArrayProperty* ComponentsProperty = CastFieldChecked<FArrayProperty>(verse::entity::StaticClass()->FindPropertyByName(verse::entity::GetComponentsPropertyFName()));
	const FObjectPropertyBase* InnerProperty = CastFieldChecked<FObjectPropertyBase>(ComponentsProperty->Inner);
	FScriptArrayHelper ArrayHelper(ComponentsProperty, ComponentsProperty->ContainerPtrToValuePtr<uint8>(const_cast<verse::entity*>(static_cast<const verse::entity*>(InEntity))));
	Report(InTest, FString::Printf(TEXT("%s  Components (%d):"), *Indent, ArrayHelper.Num()));
	for (int32 Index = 0; Index < ArrayHelper.Num(); ++Index)
	{
		const UObject* Object = InnerProperty->GetObjectPropertyValue(ArrayHelper.GetElementPtr(Index));
		if (Object == nullptr)
		{
			Report(InTest, FString::Printf(TEXT("%s  [%d] <null>"), *Indent, Index));
			continue;
		}

		FString KeyType = TEXT("<not a component>");
		if (const verse::component* Component = Cast<verse::component>(Object))
		{
			KeyType = GetNameSafe(Component->GetComponentKeyType().Get());
		}

		Report(InTest, FString::Printf(TEXT("%s  [%d] '%s' (0x%p) class '%s' key '%s' archetype '%s' garbage=%d"), *Indent, Index, *Object->GetName(), Object, *Object->GetClass()->GetName(), *KeyType, *GetPathNameSafe(Object->GetArchetype()), !IsValid(Object) ? 1 : 0));
		ReportOverrides(InTest, Indent + TEXT("      "), Object);
	}

	ReportOverrides(InTest, Indent + TEXT("  entity "), InEntity);

	for (TNonNullPtr<verse::entity> Child : InEntity->GetEntities())
	{
		ReportEntity(InTest, InLabel, Child, InDepth + 1);
	}
}

/** The prefab's template, then every instance the probe placed. */
static void ReportAll(FAutomationTestBase& InTest, const FString& InLabel, TNotNull<UWorld*> InWorld, UEntityPrefab* InPrefab)
{
	if (InPrefab != nullptr)
	{
		if (verse::entity* Template = GetPrefabTemplate(*InPrefab))
		{
			ReportEntity(InTest, InLabel + TEXT(" template"), Template);
		}
	}

	verse::entity* LevelRoot = GetLevelRoot(InWorld);
	for (const FName Name : { RootName, InstanceSameClassName, InstanceOtherClassName, InstancePlainAddName })
	{
		if (verse::entity* Instance = GymLookup::FindChildEntity(LevelRoot, Name))
		{
			ReportEntity(InTest, InLabel + TEXT(" ") + Name.ToString(), Instance);
		}
		else
		{
			Report(InTest, FString::Printf(TEXT("[%s] no instance '%s' under the level root"), *InLabel, *Name.ToString()));
		}
	}
}

static verse::entity* FindLeaf(TNotNull<const verse::entity*> InRoot)
{
	verse::entity* CubeChild = GymLookup::FindChildEntity(InRoot, CubeChildName);
	return CubeChild != nullptr ? GymLookup::FindChildEntity(CubeChild, LeafName) : nullptr;
}

/** Removes the entity's mesh and adds one of InNewClass, the way the details panel replaces a component. */
static bool ReplaceMesh(FAutomationTestBase& InTest, UClass* InNewClass, TNotNull<verse::entity*> InOutEntity)
{
	verse::component* OldMesh = FindMesh(InOutEntity);
	if (OldMesh == nullptr || InNewClass == nullptr)
	{
		return false;
	}

	const FString OldName = OldMesh->GetName();
	const FScopedTransaction Transaction(NSLOCTEXT("ComponentDedupProbe", "ReplaceComponent", "Replace component"));
	const bool bRemoved = UE::SceneGraphAPI::DestroyComponent(InOutEntity, OldMesh);
	verse::component* NewMesh = UE::SceneGraphAPI::CreateComponent(InOutEntity, InNewClass);
	Report(InTest, FString::Printf(TEXT("On '%s': destroyed '%s' (removed=%d, now named '%s'), created '%s' of class '%s' with archetype '%s'"), *InOutEntity->GetName(), *OldName, bRemoved ? 1 : 0, *OldMesh->GetName(), *GetNameSafe(NewMesh), *InNewClass->GetName(), NewMesh != nullptr ? *GetPathNameSafe(NewMesh->GetArchetype()) : TEXT("<none>")));
	return bRemoved && NewMesh != nullptr;
}

static bool AddMesh(FAutomationTestBase& InTest, UClass* InNewClass, TNotNull<verse::entity*> InOutEntity)
{
	if (InNewClass == nullptr)
	{
		return false;
	}

	const FScopedTransaction Transaction(NSLOCTEXT("ComponentDedupProbe", "AddComponent", "Add component"));
	verse::component* NewMesh = UE::SceneGraphAPI::CreateComponent(InOutEntity, InNewClass);
	Report(InTest, FString::Printf(TEXT("On '%s': created '%s' of class '%s' with archetype '%s'"), *InOutEntity->GetName(), *GetNameSafe(NewMesh), *InNewClass->GetName(), NewMesh != nullptr ? *GetPathNameSafe(NewMesh->GetArchetype()) : TEXT("<none>")));
	return NewMesh != nullptr;
}

/**
 * KEB_OneComponentPerKeyTypeAfterLoad: the Leaf of the instance B3_PlainAdd, whose Leaf in the prefab's template now has a cylinder mesh,
 * keeps exactly one mesh, and that mesh is the cone the instance added. Fails with "Known engine behavior
 * KEB_OneComponentPerKeyTypeAfterLoad changed" when the dedup keeps the template's cylinder or keeps both meshes.
 */
static void CheckInstanceAddWins(FAutomationTestBase& InTest, const FString& InLabel, TNotNull<UWorld*> InWorld)
{
	verse::entity* PlainAdd = GymLookup::FindChildEntity(GetLevelRoot(InWorld), InstancePlainAddName);
	verse::entity* PlainAddLeaf = PlainAdd != nullptr ? FindLeaf(PlainAdd) : nullptr;
	UClass* ConeClass = LoadShapeClass(TEXT("BasicShapes_cone"));
	if (PlainAddLeaf == nullptr || ConeClass == nullptr)
	{
		InTest.AddError(FString::Printf(TEXT("[%s] the B3 instance's leaf or the cone class is missing, so KEB_OneComponentPerKeyTypeAfterLoad cannot be checked."), *InLabel));
		return;
	}

	TArray<FString> MeshClasses;
	for (TNonNullPtr<verse::component> Component : PlainAddLeaf->GetComponents())
	{
		if (Component->GetClass()->IsChildOf(verse::mesh_component::StaticClass()))
		{
			MeshClasses.Add(Component->GetClass()->GetName());
		}
	}
	const verse::component* Mesh = FindMesh(PlainAddLeaf);
	const bool bInstanceKept = MeshClasses.Num() == 1 && Mesh != nullptr && Mesh->GetClass() == ConeClass;
	InTest.TestTrue(FString::Printf(TEXT("Known engine behavior KEB_OneComponentPerKeyTypeAfterLoad changed: see EntityMetaDataKnownEngineBehaviors.h ([%s] the B3 leaf has meshes [%s], expected only the instance's cone)"), *InLabel, *FString::Join(MeshClasses, TEXT(", "))), bInstanceKept);
}

/** Loads the probe map fresh from disk; null when it was never authored. */
static UWorld* LoadProbeMap()
{
	FString MapFilename;
	if (!FPackageName::DoesPackageExist(MapPackageName(), &MapFilename))
	{
		return nullptr;
	}

	FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	return GetEditorWorld();
}

} // namespace UE::EntityMetaData::Tests::ComponentDedupProbe

/**
 * The probe's three steps run in one session, the session reset between two steps as a new editor process would start
 * (UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep), so every "after reload" observation comes from a load from disk.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityComponentDedupProbeTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Probe.ComponentDedup", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityComponentDedupProbeTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	// The truck mesh class (VerseContent) and the basic shapes (VerseEngineAssets)
	if (!UE::EntityMetaData::Tests::Content::HasTruckContentPlugins(*this))
	{
		return true;
	}
	using namespace UE::EntityMetaData::Tests::ComponentDedupProbe;

	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS_WITH(/*bOneFilePerEntity*/ true, /*bVerseMaterialsWithoutRendering*/ false);
	// Step1_Author saves the baseline map before the prefab: the metadata composed when the map's save ends finds DedupProbe_Prefab not on
	// disk yet and reports its four instances (DedupProbeRoot, which CreatePrefabFromEntity replaced with an instance, B1, B2 and B3), each
	// with its CubeChild and Leaf, not usable (BaseUnavailable): 12 entities
	AddExpectedMessagePlain(TEXT("is not usable: BaseUnavailable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 12);

	const auto RunStep = [&](const FString& Step) -> bool
	{
		if (Step == TEXT("Step1_Author"))
		{
			UClass* TruckClass = LoadMeshClass(TruckClassPath);
			UClass* CubeClass = LoadShapeClass(TEXT("BasicShapes_cube"));
			UClass* ConeClass = LoadShapeClass(TEXT("BasicShapes_cone"));
			UTEST_NOT_NULL("The truck mesh class loaded", TruckClass);
			UTEST_NOT_NULL("The cube mesh class loaded", CubeClass);
			UTEST_NOT_NULL("The cone mesh class loaded", ConeClass);
			Report(*this, FString::Printf(TEXT("Key types: truck '%s' -> '%s', cube '%s' -> '%s', cone '%s' -> '%s'"), *TruckClass->GetName(), *GetNameSafe(verse::component::GetComponentKeyType(TruckClass).Get()), *CubeClass->GetName(), *GetNameSafe(verse::component::GetComponentKeyType(CubeClass).Get()), *ConeClass->GetName(), *GetNameSafe(verse::component::GetComponentKeyType(ConeClass).Get())));

			UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
			UTEST_NOT_NULL("A blank map was created", World);
			verse::entity* LevelRoot = GetLevelRoot(World);

			// The template: a root with a transform and a truck mesh, a child with a transform and a cube mesh, and a
			// grandchild with only a transform.
			verse::entity* Root = UE::SceneGraphAPI::CreateEntity(LevelRoot, verse::entity::StaticClass(), RootName);
			UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Root);
			UTEST_NOT_NULL("The root got a truck mesh", UE::SceneGraphAPI::CreateComponent(Root, TruckClass));
			verse::entity* CubeChild = UE::SceneGraphAPI::CreateEntity(Root, verse::entity::StaticClass(), CubeChildName);
			UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(CubeChild);
			UTEST_NOT_NULL("The child got a cube mesh", UE::SceneGraphAPI::CreateComponent(CubeChild, CubeClass));
			verse::entity* Leaf = UE::SceneGraphAPI::CreateEntity(CubeChild, verse::entity::StaticClass(), LeafName);
			UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Leaf);

			UEntityPrefab* Prefab = UE::SceneGraphUtil::CreateEmptyPrefab(TEXT("DedupProbe_Prefab"), PrefabPackageName());
			UTEST_NOT_NULL("The prefab asset was created", Prefab);
			UTEST_NOT_NULL("The hierarchy was converted into the prefab", UE::SceneGraphUtil::CreatePrefabFromEntity(Root, Prefab));
			UClass* PrefabClass = Prefab->GeneratedClass.Get();
			UTEST_NOT_NULL("The prefab has a generated class", PrefabClass);

			for (const FName Name : { InstanceSameClassName, InstanceOtherClassName, InstancePlainAddName })
			{
				UTEST_NOT_NULL(*FString::Printf(TEXT("Instance '%s' was placed"), *Name.ToString()), static_cast<verse::entity*>(UE::SceneGraphAPI::CreateEntity(LevelRoot, PrefabClass, Name)));
			}

			// A saved, unedited baseline first, so every edit below is made to an instance that already exists on disk.
			UTEST_TRUE("The map was saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPackageName()));
			UTEST_TRUE("The prefab was saved", SavePrefab(*Prefab));

			// Saving the prefab reinstances its default object and every instance, so nothing held above is valid any more.
			World = GetEditorWorld();
			UTEST_NOT_NULL("The editor world is still there", World);
			LevelRoot = GetLevelRoot(World);
			ReportAll(*this, TEXT("Step1 baseline"), World, Prefab);

			verse::entity* SameClass = GymLookup::FindChildEntity(LevelRoot, InstanceSameClassName);
			verse::entity* OtherClass = GymLookup::FindChildEntity(LevelRoot, InstanceOtherClassName);
			verse::entity* PlainAdd = GymLookup::FindChildEntity(LevelRoot, InstancePlainAddName);
			UTEST_NOT_NULL("B1 instance found", SameClass);
			UTEST_NOT_NULL("B2 instance found", OtherClass);
			UTEST_NOT_NULL("B3 instance found", PlainAdd);
			verse::entity* PlainAddLeaf = FindLeaf(PlainAdd);
			UTEST_NOT_NULL("B3 instance has its leaf", PlainAddLeaf);

			UTEST_TRUE("B1: the root's truck was replaced by a truck", ReplaceMesh(*this, TruckClass, SameClass));
			UTEST_TRUE("B2: the root's truck was replaced by a cube", ReplaceMesh(*this, CubeClass, OtherClass));
			UTEST_TRUE("B3: the leaf got a cone", AddMesh(*this, ConeClass, PlainAddLeaf));

			ReportAll(*this, TEXT("Step1 after edits, before save"), World, Prefab);

			UTEST_TRUE("The edited map was saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPackageName()));
			ReportAll(*this, TEXT("Step1 after save"), World, Prefab);

			return true;
		}

		if (Step == TEXT("Step2_Reload"))
		{
			UWorld* World = LoadProbeMap();
			UTEST_NOT_NULL("The probe map loaded; run Step1_Author first", World);
			UEntityPrefab* Prefab = LoadObject<UEntityPrefab>(nullptr, *PrefabObjectPath());
			UTEST_NOT_NULL("The probe prefab loaded", Prefab);

			ReportAll(*this, TEXT("Step2 after reload"), World, Prefab);

			// B4: the template's Leaf gets a cylinder, a mesh of the same key type as the cone the instance B3_PlainAdd added to its own
			// Leaf in Step1.
			UClass* CylinderClass = LoadShapeClass(TEXT("BasicShapes_cylinder"));
			UTEST_NOT_NULL("The cylinder mesh class loaded", CylinderClass);
			verse::entity* Template = GetPrefabTemplate(*Prefab);
			UTEST_NOT_NULL("The prefab has a template", Template);
			verse::entity* TemplateLeaf = FindLeaf(Template);
			UTEST_NOT_NULL("The template has its leaf", TemplateLeaf);
			UTEST_TRUE("B4: the template's leaf got a cylinder", AddMesh(*this, CylinderClass, TemplateLeaf));

			FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
			UTEST_TRUE("The prefab was saved", SavePrefab(*Prefab));

			// In memory only: the map is deliberately not saved, so Step3 reads the instance exactly as Step1 wrote it.
			World = GetEditorWorld();
			UTEST_NOT_NULL("The editor world is still there", World);
			ReportAll(*this, TEXT("Step2 in memory after prefab edit"), World, Prefab);
			CheckInstanceAddWins(*this, TEXT("Step2 in memory after prefab edit"), World);

			return true;
		}

		if (Step == TEXT("Step3_ReloadAfterPrefabEdit"))
		{
			UWorld* World = LoadProbeMap();
			UTEST_NOT_NULL("The probe map loaded; run Step1_Author and Step2_Reload first", World);
			UEntityPrefab* Prefab = LoadObject<UEntityPrefab>(nullptr, *PrefabObjectPath());
			UTEST_NOT_NULL("The probe prefab loaded", Prefab);

			ReportAll(*this, TEXT("Step3 after reload"), World, Prefab);
			CheckInstanceAddWins(*this, TEXT("Step3 after reload"), World);

			return true;
		}

		AddError(FString::Printf(TEXT("Unknown step '%s'."), *Step));
		return false;
	};

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ComponentDedup"));
	TGuardValue<FString> ProbePathGuard(GProbePath, TestContent.GetPackagePath());
	const UE::EntityMetaData::Tests::Utils::FSessionResetSpec Reset
	{
		.PackageRoots = { GProbePath },
		.ClassNameTokens = { TEXT("DedupProbe_") },
		.RescanPaths = { GProbePath },
	};
	for (const TCHAR* Step : { TEXT("Step1_Author"), TEXT("Step2_Reload"), TEXT("Step3_ReloadAfterPrefabEdit") })
	{
		const bool bStepPassed = RunStep(Step);
		UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, Reset, *FString::Printf(TEXT("ComponentDedup after %s"), Step));
		if (!bStepPassed)
		{
			return false;
		}
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
