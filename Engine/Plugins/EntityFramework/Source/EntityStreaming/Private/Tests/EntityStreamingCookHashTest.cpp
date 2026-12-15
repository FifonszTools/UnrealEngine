// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS

#include "Streaming/Entity/AssetUserDataEntity.h"
#include "Streaming/Entity/EntityStreamingCellEntity.h"

#include "Algo/Reverse.h"
#include "AssetRegistry/ARFilter.h"
#include "Cooker/CookDependency.h"
#include "Cooker/CookEvents.h"
#include "Entity.h"
#include "EntityPrefab.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/Package.h"

#define TEST_NAME_ROOT "System.Engine.EntityStreaming"

namespace EntityStreamingCookTests
{

using FIGT = FGraphCompiler::FCompiledGraphTree;
using FCellNode = FGraphCompiler::FCompiledCellNode;

static const TCHAR* CookTestMapPackage = TEXT("/Game/CookTest/Map");

// Cell indices of MakeCookTestGraph()
static constexpr int32 ContainerCell = 0;
static constexpr int32 ParentCell = 1;
static constexpr int32 TestedCell = 2;
static constexpr int32 ReferencedCell = 3;
static constexpr int32 UnrelatedCell = 4;

static FCellNode::FEntity MakeCookTestEntity(
	const TCHAR* InEntityPath,
	const TCHAR* InPackageName = nullptr,
	FTopLevelAssetPath InClass = FTopLevelAssetPath(TEXT("/Script/Entity"), TEXT("entity")))
{
	const FString MapPackage(CookTestMapPackage);
	return
	{
		// OFPE entity packages live directly under a folder named after the map package.
		.Package = InPackageName ? FName(*(MapPackage / InPackageName)) : FName(CookTestMapPackage),
		.Path = FSoftObjectPath(MapPackage + TEXT(".Map:PersistentLevel.") + InEntityPath),
		.StreamingDistance = 1000.0,
		.Class = InClass
	};
}

/**
 * Container (in the map) <- Parent <- Tested, and Container <- Referenced <- Tested. Unrelated only depends on the container.
 * The tested cell holds three external root entities, two external inner entities, one of them in the package of a root entity,
 * and one inner entity saved in the map.
 */
static FIGT MakeCookTestGraph()
{
	FIGT IGT;
	IGT.SetNum(5);

	IGT[ContainerCell].Guid = FGuid(1, 0, 0, 0);
	IGT[ContainerCell].Entities = { MakeCookTestEntity(TEXT("Container")) };
	IGT[ContainerCell].Dependents = { ParentCell, ReferencedCell, UnrelatedCell };

	IGT[ParentCell].Guid = FGuid(2, 0, 0, 0);
	IGT[ParentCell].Entities = { MakeCookTestEntity(TEXT("Container.Parent"), TEXT("Parent")) };
	IGT[ParentCell].Prerequisites = { ContainerCell };
	IGT[ParentCell].Dependents = { TestedCell };

	IGT[TestedCell].Guid = FGuid(3, 0, 0, 0);
	IGT[TestedCell].Bounds = FBox(FVector::ZeroVector, FVector(100.0));
	IGT[TestedCell].bIsSpatial = true;
	IGT[TestedCell].StreamingDistance = 1000.0;
	IGT[TestedCell].Entities =
	{
		MakeCookTestEntity(TEXT("Container.Parent.A"), TEXT("A")),
		MakeCookTestEntity(TEXT("Container.Parent.B"), TEXT("B")),
		MakeCookTestEntity(TEXT("Container.Parent.C"), TEXT("C")),
	};
	IGT[TestedCell].InnerEntities =
	{
		MakeCookTestEntity(TEXT("Container.Parent.A.D"), TEXT("D")),
		MakeCookTestEntity(TEXT("Container.Parent.A.InPackageOfA"), TEXT("A")),
		MakeCookTestEntity(TEXT("Container.Parent.B.InMap")),
	};
	IGT[TestedCell].Assets = { FTopLevelAssetPath(TEXT("/Game/Meshes/Rock"), TEXT("Rock")) };
	IGT[TestedCell].Prerequisites = { ParentCell, ReferencedCell };

	IGT[ReferencedCell].Guid = FGuid(4, 0, 0, 0);
	IGT[ReferencedCell].Entities = { MakeCookTestEntity(TEXT("Container.Referenced"), TEXT("Referenced")) };
	IGT[ReferencedCell].Prerequisites = { ContainerCell };
	IGT[ReferencedCell].Dependents = { TestedCell };

	IGT[UnrelatedCell].Guid = FGuid(5, 0, 0, 0);
	IGT[UnrelatedCell].Entities = { MakeCookTestEntity(TEXT("Container.Unrelated"), TEXT("Unrelated")) };
	IGT[UnrelatedCell].Prerequisites = { ContainerCell };

	for (FCellNode& CellNode : IGT)
	{
		if (&CellNode != &IGT[TestedCell])
		{
			CellNode.Bounds = FBox(ForceInit);
			CellNode.bIsSpatial = false;
			CellNode.StreamingDistance = 0.0;
		}
	}

	return IGT;
}

static FBlake3Hash HashTestedCell(const FIGT& InIGT)
{
	return FEntityStreamingCellEntity::ComputeCellPackageGenerationHash(InIGT, TestedCell);
}

/**
 * The generation hash of a cell package does not depend on the order the compiler emitted things in, nor on what is saved in the map,
 * and changes when the entities of the cell, their packages or the cells it imports from change.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCookCellGenerationHashTest, TEST_NAME_ROOT ".Cook.CellGenerationHash", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCookCellGenerationHashTest::RunTest(const FString& Parameters)
{
	const FIGT BaseIGT = MakeCookTestGraph();
	const FBlake3Hash BaseHash = HashTestedCell(BaseIGT);

	TestFalse(TEXT("Hash is not zero"), BaseHash.IsZero());
	TestTrue(TEXT("Same graph hashes the same twice"), HashTestedCell(BaseIGT) == BaseHash);
	TestTrue(TEXT("Same graph built twice hashes the same"), HashTestedCell(MakeCookTestGraph()) == BaseHash);

	// Stable under reordering
	{
		FIGT IGT = BaseIGT;
		Algo::Reverse(IGT[TestedCell].Entities);
		Algo::Reverse(IGT[TestedCell].InnerEntities);
		TestTrue(TEXT("Reordering entities and inner entities keeps the hash"), HashTestedCell(IGT) == BaseHash);
	}
	{
		FIGT IGT = BaseIGT;
		Algo::Reverse(IGT[TestedCell].Prerequisites);
		TestTrue(TEXT("Reordering prerequisites keeps the hash"), HashTestedCell(IGT) == BaseHash);
	}
	{
		// Same graph with the parent and referenced cells stored the other way around: prerequisites are hashed by guid, not by index.
		FIGT IGT = BaseIGT;
		IGT.Swap(ParentCell, ReferencedCell);
		TestTrue(TEXT("Reordering cells in the graph keeps the hash"), HashTestedCell(IGT) == BaseHash);
	}

	// Stable under the case of the names: an FName prints with the spelling it was first created with
	{
		FIGT IGT = BaseIGT;
		auto ChangeCase = [](TArray<FCellNode::FEntity>& InOutEntities, bool bUpper)
		{
			for (FCellNode::FEntity& Entity : InOutEntities)
			{
				const FString Package = Entity.Package.ToString();
				const FString Path = Entity.Path.ToString();
				Entity.Package = FName(*(bUpper ? Package.ToUpper() : Package.ToLower()));
				Entity.Path = FSoftObjectPath(bUpper ? Path.ToUpper() : Path.ToLower());
			}
		};
		ChangeCase(IGT[TestedCell].Entities, true);
		ChangeCase(IGT[TestedCell].InnerEntities, false);

		// FName and FSoftObjectPath may give back the first spelling, so hash a graph that is spelled differently for sure.
		bool bSpelledDifferently = false;
		for (int32 EntityIndex = 0; EntityIndex < IGT[TestedCell].InnerEntities.Num(); EntityIndex++)
		{
			bSpelledDifferently |= !IGT[TestedCell].InnerEntities[EntityIndex].Path.ToString().Equals(BaseIGT[TestedCell].InnerEntities[EntityIndex].Path.ToString(), ESearchCase::CaseSensitive);
		}
		TestTrue(TEXT("The case test graph is spelled differently"), bSpelledDifferently);
		TestTrue(TEXT("Changing the case of paths and packages keeps the hash"), HashTestedCell(IGT) == BaseHash);
	}

	// What is saved in the map, not in the cell package, does not change the hash
	{
		FIGT IGT = BaseIGT;
		IGT[TestedCell].Bounds = FBox(FVector(-50.0), FVector(200.0));
		IGT[TestedCell].StreamingDistance = 5000.0;
		IGT[TestedCell].bIsSpatial = false;
		IGT[TestedCell].Assets.Add(FTopLevelAssetPath(TEXT("/Game/Meshes/Tree"), TEXT("Tree")));
		IGT[TestedCell].Dependents = { UnrelatedCell };
		IGT[TestedCell].Entities[0].StreamingDistance = 5000.0;
		TestTrue(TEXT("Bounds, distances, assets and dependents do not change the hash"), HashTestedCell(IGT) == BaseHash);
	}

	// Other cells only matter by the guid of the ones the cell imports from
	{
		FIGT IGT = BaseIGT;
		IGT[UnrelatedCell].Guid = FGuid(50, 0, 0, 0);
		IGT[UnrelatedCell].Entities.Add(MakeCookTestEntity(TEXT("Container.Unrelated2"), TEXT("Unrelated2")));
		TestTrue(TEXT("Changing a cell that is not a prerequisite keeps the hash"), HashTestedCell(IGT) == BaseHash);
	}
	{
		FIGT IGT = BaseIGT;
		IGT[ParentCell].InnerEntities.Add(MakeCookTestEntity(TEXT("Container.Parent.Inner"), TEXT("Inner")));
		TestTrue(TEXT("Changing the entities of a prerequisite cell without changing its guid keeps the hash"), HashTestedCell(IGT) == BaseHash);
	}

	// Root entities
	{
		FIGT IGT = BaseIGT;
		IGT[TestedCell].Entities[1] = MakeCookTestEntity(TEXT("Container.Parent.B2"), TEXT("B"));
		TestTrue(TEXT("Changing the path of a root entity changes the hash"), HashTestedCell(IGT) != BaseHash);
	}
	{
		FIGT IGT = BaseIGT;
		IGT[TestedCell].Entities[1] = MakeCookTestEntity(TEXT("Container.Parent.B"), TEXT("B2"));
		TestTrue(TEXT("Changing the package of a root entity changes the hash"), HashTestedCell(IGT) != BaseHash);
	}
	{
		FIGT IGT = BaseIGT;
		IGT[TestedCell].Entities[1] = MakeCookTestEntity(TEXT("Container.Parent.B"));
		TestTrue(TEXT("Moving a root entity from its external package to the map changes the hash"), HashTestedCell(IGT) != BaseHash);
	}
	{
		FIGT IGT = BaseIGT;
		IGT[TestedCell].Entities.Pop();
		TestTrue(TEXT("Removing a root entity changes the hash"), HashTestedCell(IGT) != BaseHash);
	}
	{
		FIGT IGT = BaseIGT;
		IGT[TestedCell].Entities.Add(MakeCookTestEntity(TEXT("Container.Parent.E"), TEXT("E")));
		TestTrue(TEXT("Adding a root entity changes the hash"), HashTestedCell(IGT) != BaseHash);
	}
	{
		FIGT IGT = BaseIGT;
		IGT[TestedCell].Entities[1].Class = FTopLevelAssetPath(TEXT("/Game/Prefabs/House"), TEXT("House_C"));
		TestTrue(TEXT("Changing the class of a root entity changes the hash"), HashTestedCell(IGT) != BaseHash);
	}

	// Inner entities
	{
		FIGT IGT = BaseIGT;
		IGT[TestedCell].InnerEntities[0] = MakeCookTestEntity(TEXT("Container.Parent.A.D2"), TEXT("D"));
		TestTrue(TEXT("Changing the path of an inner entity changes the hash"), HashTestedCell(IGT) != BaseHash);
	}
	{
		FIGT IGT = BaseIGT;
		IGT[TestedCell].InnerEntities[0] = MakeCookTestEntity(TEXT("Container.Parent.A.D"), TEXT("D2"));
		TestTrue(TEXT("Changing the package of an inner entity changes the hash"), HashTestedCell(IGT) != BaseHash);
	}
	{
		FIGT IGT = BaseIGT;
		IGT[TestedCell].InnerEntities[0].Class = FTopLevelAssetPath(TEXT("/Game/Prefabs/Door"), TEXT("Door_C"));
		TestTrue(TEXT("Changing the class of an inner entity changes the hash"), HashTestedCell(IGT) != BaseHash);
	}
	{
		FIGT IGT = BaseIGT;
		IGT[TestedCell].InnerEntities.Pop();
		TestTrue(TEXT("Removing an inner entity saved in the map changes the hash"), HashTestedCell(IGT) != BaseHash);
	}
	{
		FIGT IGT = BaseIGT;
		IGT[TestedCell].InnerEntities.Add(MakeCookTestEntity(TEXT("Container.Parent.C.E"), TEXT("E")));
		TestTrue(TEXT("Adding an inner entity changes the hash"), HashTestedCell(IGT) != BaseHash);
	}
	{
		// Same set of entities, but only root entities are moved into the cell package.
		FIGT IGT = BaseIGT;
		IGT[TestedCell].InnerEntities.Add(IGT[TestedCell].Entities.Pop());
		TestTrue(TEXT("Moving a root entity to the inner entities changes the hash"), HashTestedCell(IGT) != BaseHash);
	}

	// Prerequisite cells
	{
		FIGT IGT = BaseIGT;
		IGT[ParentCell].Guid = FGuid(20, 0, 0, 0);
		TestTrue(TEXT("Changing the guid of a prerequisite cell changes the hash"), HashTestedCell(IGT) != BaseHash);
	}
	{
		FIGT IGT = BaseIGT;
		IGT[ContainerCell].Guid = FGuid(10, 0, 0, 0);
		TestTrue(TEXT("Changing the guid of an indirect prerequisite cell changes the hash"), HashTestedCell(IGT) != BaseHash);
	}
	{
		FIGT IGT = BaseIGT;
		IGT[TestedCell].Prerequisites = { ParentCell };
		TestTrue(TEXT("Removing a prerequisite cell changes the hash"), HashTestedCell(IGT) != BaseHash);
	}
	{
		FIGT IGT = BaseIGT;
		IGT[TestedCell].Prerequisites = { ParentCell, UnrelatedCell };
		TestTrue(TEXT("Replacing a prerequisite cell changes the hash"), HashTestedCell(IGT) != BaseHash);
	}
	{
		FIGT IGT = BaseIGT;
		IGT[ParentCell].Prerequisites = { UnrelatedCell };
		TestTrue(TEXT("Adding an indirect prerequisite cell changes the hash"), HashTestedCell(IGT) != BaseHash);
	}

	// Cells of the same graph hash differently, and a graph where prerequisites form a loop still hashes
	{
		TestTrue(TEXT("Two cells of the same graph hash differently"), FEntityStreamingCellEntity::ComputeCellPackageGenerationHash(BaseIGT, UnrelatedCell) != BaseHash);

		FIGT IGT = BaseIGT;
		IGT[ContainerCell].Prerequisites = { TestedCell };
		TestTrue(TEXT("A prerequisite loop hashes, and differently"), HashTestedCell(IGT) != BaseHash);
	}

	return true;
}

/** The package dependencies of a cell package are its external entity packages, each one once, with the properties World Partition uses for actor packages. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCookCellPackageDependenciesTest, TEST_NAME_ROOT ".Cook.CellPackageDependencies", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCookCellPackageDependenciesTest::RunTest(const FString& Parameters)
{
	using namespace UE::AssetRegistry;

	const FName MapPackageName(CookTestMapPackage);
	const FIGT BaseIGT = MakeCookTestGraph();
	const FCellNode& BaseNode = BaseIGT[TestedCell];

	const TArray<FName> EntityPackages = FEntityStreamingCellEntity::GetCellEntityPackages(BaseNode, MapPackageName);
	const TArray<FAssetDependency> Dependencies = FEntityStreamingCellEntity::GetCellPackageDependencies(BaseNode, MapPackageName);

	// Six entities: A is used twice and one entity is saved in the map.
	const TArray<FName> ExpectedPackages =
	{
		TEXT("/Game/CookTest/Map/A"),
		TEXT("/Game/CookTest/Map/B"),
		TEXT("/Game/CookTest/Map/C"),
		TEXT("/Game/CookTest/Map/D"),
	};

	TestTrue(TEXT("Entity packages are distinct, sorted and without the map package"), EntityPackages == ExpectedPackages);

	if (!TestEqual(TEXT("One dependency per entity package"), Dependencies.Num(), ExpectedPackages.Num()))
	{
		return false;
	}

	for (int32 Index = 0; Index < ExpectedPackages.Num(); Index++)
	{
		const FAssetDependency& Dependency = Dependencies[Index];
		TestEqual(FString::Printf(TEXT("Dependency %d package"), Index), Dependency.AssetId.PackageName, ExpectedPackages[Index]);
		TestTrue(FString::Printf(TEXT("Dependency %d names a package, not an object in it"), Index), Dependency.AssetId.IsPackage());
		TestTrue(FString::Printf(TEXT("Dependency %d is a package dependency"), Index), Dependency.Category == EDependencyCategory::Package);
		TestTrue(FString::Printf(TEXT("Dependency %d is Hard|Build and not Game"), Index), Dependency.Properties == (EDependencyProperty::Hard | EDependencyProperty::Build));
	}

	// Complete: every entity of the cell is either saved in the map or in one of the dependencies.
	auto TestEntitiesAreCovered = [this, &EntityPackages, MapPackageName](const TArray<FCellNode::FEntity>& InEntities)
	{
		for (const FCellNode::FEntity& Entity : InEntities)
		{
			TestTrue(FString::Printf(TEXT("Package of %s is the map or a dependency"), *Entity.Path.ToString()), Entity.Package == MapPackageName || EntityPackages.Contains(Entity.Package));
		}
	};
	TestEntitiesAreCovered(BaseNode.Entities);
	TestEntitiesAreCovered(BaseNode.InnerEntities);

	{
		FCellNode Node = BaseNode;
		Algo::Reverse(Node.Entities);
		Algo::Reverse(Node.InnerEntities);
		TestTrue(TEXT("Dependencies do not depend on the entity order"), FEntityStreamingCellEntity::GetCellPackageDependencies(Node, MapPackageName) == Dependencies);
	}
	{
		FCellNode Node = BaseNode;
		Node.InnerEntities.Add(MakeCookTestEntity(TEXT("Container.Parent.C.E"), TEXT("E")));
		const TArray<FName> Packages = FEntityStreamingCellEntity::GetCellEntityPackages(Node, MapPackageName);
		TestEqual(TEXT("An inner entity in a new package adds a dependency"), Packages.Num(), ExpectedPackages.Num() + 1);
		TestTrue(TEXT("The new package is a dependency"), Packages.Contains(FName(TEXT("/Game/CookTest/Map/E"))));
	}
	{
		// A package created while loading has no loaded path: the compiler records no name for it.
		FCellNode Node = BaseNode;
		Node.InnerEntities.Add({ .Package = NAME_None, .Path = FSoftObjectPath(TEXT("/Game/CookTest/Map.Map:PersistentLevel.Container.Parent.C.Unsaved")) });
		TestTrue(TEXT("An entity with no package name adds no dependency"), FEntityStreamingCellEntity::GetCellEntityPackages(Node, MapPackageName) == ExpectedPackages);
	}
	{
		// The map is reported as a save dependency in PopulateGeneratedPackage(): as a Build dependency its runtime dependencies would become those of the cell.
		TestTrue(TEXT("A cell whose entities are all saved in the map has no dependencies"),
			FEntityStreamingCellEntity::GetCellPackageDependencies(BaseIGT[ContainerCell], MapPackageName).IsEmpty());
		TestTrue(TEXT("An empty cell has no dependencies"), FEntityStreamingCellEntity::GetCellPackageDependencies(FCellNode(), MapPackageName).IsEmpty());
	}

	return true;
}

/**
 * Moving a prerequisite inner entity (whose child is a root of TestedCell) from one existing prerequisite cell to another
 * changes the import package of that outer in TestedCell without changing either prerequisite cell's Guid or TestedCell's
 * Prerequisite list. ComputeCellPackageGenerationHash must detect this so TestedCell recooks instead of keeping a stale ImportMap.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCookPrerequisiteInnerEntityMoveTest, TEST_NAME_ROOT ".Cook.PrerequisiteInnerEntityMove", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCookPrerequisiteInnerEntityMoveTest::RunTest(const FString& Parameters)
{
	// TestedCell has root entity Container.Parent.Sub.Child whose outer is Container.Parent.Sub.
	// Container.Parent.Sub is an inner entity of ParentCell (so neither ParentCell.Guid nor ReferencedCell.Guid includes it).
	FIGT BeforeIGT = MakeCookTestGraph();
	const FCellNode::FEntity SubEntity = MakeCookTestEntity(TEXT("Container.Parent.Sub"), TEXT("Sub"));
	BeforeIGT[ParentCell].InnerEntities.Add(SubEntity);
	BeforeIGT[TestedCell].Entities.Add(MakeCookTestEntity(TEXT("Container.Parent.Sub.Child"), TEXT("Child")));

	const FBlake3Hash BeforeHash = HashTestedCell(BeforeIGT);

	// Move Container.Parent.Sub from ParentCell.InnerEntities to ReferencedCell.InnerEntities.
	// TestedCell still has Prerequisites = { ParentCell, ReferencedCell }, and both Guids are unchanged,
	// yet TestedCell's cooked ImportMap for Container.Parent.Sub now points to ReferencedCell instead of ParentCell.
	FIGT AfterIGT = BeforeIGT;
	AfterIGT[ParentCell].InnerEntities.Pop();
	AfterIGT[ReferencedCell].InnerEntities.Add(SubEntity);

	TestTrue(TEXT("Moving an imported inner entity between two prerequisite cells changes TestedCell's generation hash"),
		HashTestedCell(AfterIGT) != BeforeHash);

	// Moving an unrelated inner entity (not an ancestor of any root in TestedCell) does not invalidate TestedCell.
	{
		FIGT UnrelatedBeforeIGT = BeforeIGT;
		const FCellNode::FEntity UnrelatedInner = MakeCookTestEntity(TEXT("Container.Parent.UnrelatedInner"), TEXT("UnrelatedInner"));
		UnrelatedBeforeIGT[ParentCell].InnerEntities.Add(UnrelatedInner);
		const FBlake3Hash UnrelatedBeforeHash = HashTestedCell(UnrelatedBeforeIGT);
		TestTrue(TEXT("Adding an unrelated inner entity to a prerequisite cell keeps TestedCell's generation hash"),
			UnrelatedBeforeHash == BeforeHash);

		FIGT UnrelatedAfterIGT = UnrelatedBeforeIGT;
		UnrelatedAfterIGT[ParentCell].InnerEntities.Pop();
		UnrelatedAfterIGT[ReferencedCell].InnerEntities.Add(UnrelatedInner);
		TestTrue(TEXT("Moving an unrelated inner entity between prerequisite cells keeps TestedCell's generation hash"),
			HashTestedCell(UnrelatedAfterIGT) == UnrelatedBeforeHash);
	}

	// Changing the case of the ancestor path in a prerequisite cell keeps the hash.
	{
		FIGT CaseIGT = BeforeIGT;
		FCellNode::FEntity& InnerEntity = CaseIGT[ParentCell].InnerEntities.Last();
		InnerEntity.Path = FSoftObjectPath(InnerEntity.Path.ToString().ToUpper());
		TestTrue(TEXT("Changing the case of an imported prerequisite inner entity path keeps the hash"),
			HashTestedCell(CaseIGT) == BeforeHash);
	}

	return true;
}

/**
 * An OFPE entity prefab stores its child entities in external packages under the prefab's package path (e.g. /PrefabPath/Child).
 * During an incremental cook, adding or modifying an OFPE child entity on a prefab must invalidate the prefab package (and/or any
 * map whose compiled entity streaming cells depend on it), which requires an AssetRegistryQuery covering the prefab's path.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCookPrefabExternalEntityDependenciesTest, TEST_NAME_ROOT ".Cook.PrefabExternalEntityDependencies", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCookPrefabExternalEntityDependenciesTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cook;

	const ITargetPlatform* TargetPlatform = GetTargetPlatformManagerRef().GetRunningTargetPlatform();
	if (!TestNotNull(TEXT("Running target platform"), TargetPlatform))
	{
		return false;
	}

	const FString UniqueSuffix = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FName PrefabPackageName(*(TEXT("/Temp/EntityStreamingCookTest_Prefab_") + UniqueSuffix));
	const FName MapPackageName(*(TEXT("/Temp/EntityStreamingCookTest_Map_") + UniqueSuffix));

	UPackage* PrefabPackage = CreatePackage(*PrefabPackageName.ToString());
	PrefabPackage->SetLoadedPath(FPackagePath::FromPackageNameChecked(PrefabPackageName));
	UEntityPrefab* Prefab = NewObject<UEntityPrefab>(PrefabPackage, TEXT("TestHousePrefab"), RF_Public);
	if (!TestNotNull(TEXT("Created UEntityPrefab"), Prefab))
	{
		return false;
	}

	UPackage* MapPackage = CreatePackage(*MapPackageName.ToString());
	MapPackage->SetLoadedPath(FPackagePath::FromPackageNameChecked(MapPackageName));
	UEntityStreamingAssetUserDataEntity* AssetUserData = NewObject<UEntityStreamingAssetUserDataEntity>(MapPackage);

	auto HasRecursiveAssetRegistryQueryCoveringPath = [](const FBuildResultDependenciesMap& DepsMap, FName ExpectedPath) -> bool
	{
		for (const TPair<FName, TArray<FCookDependency>>& Pair : DepsMap)
		{
			for (const FCookDependency& Dep : Pair.Value)
			{
				if (Dep.GetType() == ECookDependency::AssetRegistryQuery)
				{
					if (const FARFilter* Filter = Dep.GetARFilter())
					{
						if (Filter->bRecursivePaths && Filter->PackagePaths.Contains(ExpectedPath))
						{
							return true;
						}
					}
				}
			}
		}
		return false;
	};

	auto HasLoadPackageDependency = [](const FBuildResultDependenciesMap& DepsMap, FName ExpectedPackage) -> bool
	{
		if (const TArray<FCookDependency>* LoadDeps = DepsMap.Find(BuildResult::NAME_Load))
		{
			for (const FCookDependency& Dep : *LoadDeps)
			{
				if (Dep.GetType() == ECookDependency::Package && Dep.GetPackageName() == ExpectedPackage)
				{
					return true;
				}
			}
		}
		return false;
	};

	// 1. Check cook dependencies declared by the map's UEntityStreamingAssetUserDataEntity:
	//    It only watches the map package path, not referenced prefab package paths.
	FObjectSaveContextData MapSaveContext(MapPackage, TargetPlatform, TEXT(""), SAVE_None);
	FCookEventContext MapCookContext(MapSaveContext);
	AssetUserData->OnCookEvent(ECookEvent::PlatformCookDependencies, MapCookContext);
	TestTrue(TEXT("Map asset user data reports recursive AssetRegistryQuery for the map's own OFPE folder"),
		HasRecursiveAssetRegistryQueryCoveringPath(MapSaveContext.BuildResultDependencies, MapPackageName));

	// 2. Check cook dependencies declared by UEntityPrefab itself:
	//    Because a map does not watch the prefab's OFPE folder, UEntityPrefab must declare a Load AssetRegistryQuery
	//    covering its own package path and Load Package dependencies for its OFPE external child entities, even after
	//    GeneratedClassPreSaveRoot() detaches their external packages during a cook save.
	UBlueprintGeneratedClass* PrefabClass = NewObject<UBlueprintGeneratedClass>(PrefabPackage, TEXT("TestHousePrefab_C"), RF_Public);
	PrefabClass->ClassGeneratedBy = Prefab;
	PrefabClass->SetSuperStruct(verse::entity::StaticClass());
	PrefabClass->Bind();
	PrefabClass->StaticLink(true);
	Prefab->GeneratedClass = PrefabClass;

	verse::entity* CDOEntity = CastChecked<verse::entity>(PrefabClass->GetDefaultObject());
	PrefabClass->UpdateCustomPropertyListForPostConstruction();
	verse::entity* ChildEntity = NewObject<verse::entity>(CDOEntity, TEXT("Door"), RF_Public | RF_ArchetypeObject);
	TestTrue(TEXT("Added Door child entity to prefab CDO"), CDOEntity->AddEntitiesNative({ ChildEntity }));
	const FName ChildPackageName(*(PrefabPackageName.ToString() / TEXT("Door")));
	UPackage* ChildPackage = CreatePackage(*ChildPackageName.ToString());
	ChildPackage->SetLoadedPath(FPackagePath::FromPackageNameChecked(ChildPackageName));
	ChildEntity->SetExternalPackage(ChildPackage);

	FObjectSaveContextData PrefabSaveContext(PrefabPackage, TargetPlatform, TEXT(""), SAVE_None);
	FObjectPreSaveRootContext PreSaveRootContext(PrefabSaveContext);
	Prefab->GeneratedClassPreSaveRoot(PreSaveRootContext);
	TestNull(TEXT("GeneratedClassPreSaveRoot detached child entity external package for cook"), ChildEntity->GetExternalPackage());

	FCookEventContext PrefabCookContext(PrefabSaveContext);
	Prefab->OnCookEvent(ECookEvent::PlatformCookDependencies, PrefabCookContext);

	FObjectPostSaveRootContext PostSaveRootContext(PrefabSaveContext);
	Prefab->GeneratedClassPostSaveRoot(PostSaveRootContext);
	TestEqual(TEXT("GeneratedClassPostSaveRoot reattached child entity external package"), ChildEntity->GetExternalPackage(), ChildPackage);

	TestTrue(TEXT("UEntityPrefab reports recursive AssetRegistryQuery covering its OFPE external entity folder"),
		HasRecursiveAssetRegistryQueryCoveringPath(PrefabSaveContext.BuildResultDependencies, PrefabPackageName));
	TestTrue(TEXT("UEntityPrefab reports Load Package dependency on its OFPE external child entity even after PreSaveRoot detaches it"),
		HasLoadPackageDependency(PrefabSaveContext.BuildResultDependencies, ChildPackageName));

	// 3. Discrete prefab child entity in its own cell:
	//    HouseInstance (class TestHousePrefab_C) lives in MapPackage/Cell1, while its inherited child DoorInstance
	//    (native class verse::entity, archetype Default__TestHousePrefab_C:Door) is externalized into Cell2Package.
	//    Because DoorInstance has native class verse::entity, GetSavedExportClassChainPackages will NOT add a
	//    TransitiveBuild dependency on PrefabPackage; verse::entity::OnCookEvent must report it so editing an OFPE
	//    child entity or nested prefab invalidates Cell2Package as well.
	const FName Cell2PackageName(*(MapPackageName.ToString() / TEXT("_Generated_/Cell2")));
	UPackage* Cell2Package = CreatePackage(*Cell2PackageName.ToString());
	Cell2Package->SetLoadedPath(FPackagePath::FromPackageNameChecked(Cell2PackageName));

	verse::entity* HouseInstance = NewObject<verse::entity>(MapPackage, PrefabClass, TEXT("HouseInstance"), RF_NoFlags);
	verse::entity* DoorInstance = NewObject<verse::entity>(HouseInstance, verse::entity::StaticClass(), TEXT("Door"), RF_NoFlags);
	DoorInstance->SetExternalPackage(Cell2Package);

	if (!TestEqual(TEXT("DoorInstance archetype resolves to prefab child entity"), DoorInstance->GetArchetype(), static_cast<UObject*>(ChildEntity)))
	{
		return false;
	}

	auto HasLoadTransitiveBuildDependency = [](const FBuildResultDependenciesMap& DepsMap, FName ExpectedPackage) -> bool
	{
		if (const TArray<FCookDependency>* LoadDeps = DepsMap.Find(BuildResult::NAME_Load))
		{
			for (const FCookDependency& Dep : *LoadDeps)
			{
				if (Dep.GetType() == ECookDependency::TransitiveBuild && Dep.GetPackageName() == ExpectedPackage)
				{
					return true;
				}
			}
		}
		return false;
	};

	FObjectSaveContextData Cell2SaveContext(Cell2Package, TargetPlatform, TEXT(""), SAVE_None);
	FCookEventContext Cell2CookContext(Cell2SaveContext);
	DoorInstance->OnCookEvent(ECookEvent::PlatformCookDependencies, Cell2CookContext);
	TestTrue(TEXT("Inherited prefab child entity reports Load TransitiveBuild dependency on its archetype's prefab package"),
		HasLoadTransitiveBuildDependency(Cell2SaveContext.BuildResultDependencies, PrefabPackageName));

	// Plain native entity (archetype is Default__entity in /Script/Entity) reports no TransitiveBuild dependency.
	verse::entity* PlainEntity = NewObject<verse::entity>(Cell2Package, TEXT("PlainEntity"), RF_NoFlags);
	FObjectSaveContextData PlainSaveContext(Cell2Package, TargetPlatform, TEXT(""), SAVE_None);
	FCookEventContext PlainCookContext(PlainSaveContext);
	PlainEntity->OnCookEvent(ECookEvent::PlatformCookDependencies, PlainCookContext);
	TestFalse(TEXT("Plain native entity does not report a TransitiveBuild dependency on /Script/Entity"),
		HasLoadTransitiveBuildDependency(PlainSaveContext.BuildResultDependencies, verse::entity::StaticClass()->GetPackage()->GetFName()));

	// Non-cooking OnCookEvent on DoorInstance reports no dependencies.
	{
		FObjectSaveContextData NonCookSaveContext(Cell2Package, /*TargetPlatform*/ nullptr, TEXT(""), SAVE_None);
		FCookEventContext NonCookContext(NonCookSaveContext);
		DoorInstance->OnCookEvent(ECookEvent::PlatformCookDependencies, NonCookContext);
		TestTrue(TEXT("verse::entity::OnCookEvent reports no dependencies when not cooking"),
			NonCookSaveContext.BuildResultDependencies.IsEmpty());
	}

	return true;
}

/**
 * A cell's cooked ImportMap records each imported outer's ClassName and ClassPackage. When a prerequisite entity
 * (root or inner) that is an ancestor of a root entity in TestedCell changes class in place, neither prerequisite cell's
 * Guid changes, yet TestedCell's generation hash must change so it recooks with the updated import class.
 * An unrelated inner entity in a prerequisite cell changing class must not invalidate TestedCell.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCookPrerequisiteAncestorClassChangeTest, TEST_NAME_ROOT ".Cook.PrerequisiteAncestorClassChange", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCookPrerequisiteAncestorClassChangeTest::RunTest(const FString& Parameters)
{
	const FTopLevelAssetPath BasePrefabClass(TEXT("/Game/CookTest/Prefabs/WallA"), TEXT("WallA_C"));
	const FTopLevelAssetPath NewPrefabClass(TEXT("/Game/CookTest/Prefabs/WallB"), TEXT("WallB_C"));

	FIGT BaseIGT = MakeCookTestGraph();
	BaseIGT[ParentCell].InnerEntities.Add(MakeCookTestEntity(TEXT("Container.Parent.Sub"), TEXT("Sub"), BasePrefabClass));
	BaseIGT[ParentCell].InnerEntities.Add(MakeCookTestEntity(TEXT("Container.Parent.UnrelatedInner"), TEXT("UnrelatedInner"), BasePrefabClass));
	BaseIGT[TestedCell].Entities.Add(MakeCookTestEntity(TEXT("Container.Parent.Sub.Child"), TEXT("Child")));

	const FBlake3Hash BaseHash = HashTestedCell(BaseIGT);

	// Changing the class of an imported prerequisite inner entity invalidates TestedCell.
	{
		FIGT IGT = BaseIGT;
		IGT[ParentCell].InnerEntities[0].Class = NewPrefabClass;
		TestTrue(TEXT("Changing the class of an imported prerequisite inner entity changes TestedCell's generation hash"),
			HashTestedCell(IGT) != BaseHash);
	}

	// Changing the class of an imported prerequisite root entity invalidates TestedCell.
	{
		FIGT IGT = BaseIGT;
		IGT[ParentCell].Entities[0].Class = NewPrefabClass;
		TestTrue(TEXT("Changing the class of an imported prerequisite root entity changes TestedCell's generation hash"),
			HashTestedCell(IGT) != BaseHash);
	}

	// Changing the class of an indirect prerequisite ancestor (Container) invalidates TestedCell.
	{
		FIGT IGT = BaseIGT;
		IGT[ContainerCell].Entities[0].Class = NewPrefabClass;
		TestTrue(TEXT("Changing the class of an indirect prerequisite ancestor changes TestedCell's generation hash"),
			HashTestedCell(IGT) != BaseHash);
	}

	// Changing the class of an unrelated inner entity in a prerequisite cell does NOT invalidate TestedCell.
	{
		FIGT IGT = BaseIGT;
		IGT[ParentCell].InnerEntities[1].Class = NewPrefabClass;
		TestTrue(TEXT("Changing the class of an unrelated prerequisite inner entity keeps TestedCell's generation hash"),
			HashTestedCell(IGT) == BaseHash);
	}

	return true;
}

/**
 * Verifies UEntityStreamingAssetUserDataEntity::OnCookEvent, AppendToClassSchema, and FEntityStreamingCellEntity::GetPackageOnDiskName.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityStreamingCookAssetUserDataDependenciesTest, TEST_NAME_ROOT ".Cook.AssetUserDataDependencies", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEntityStreamingCookAssetUserDataDependenciesTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cook;

	const ITargetPlatform* TargetPlatform = GetTargetPlatformManagerRef().GetRunningTargetPlatform();
	if (!TestNotNull(TEXT("Running target platform"), TargetPlatform))
	{
		return false;
	}

	const FString UniqueSuffix = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FName InMemoryPackageName(*(TEXT("/Temp/EntityStreamingCookTest_MemMap_") + UniqueSuffix));
	const FName OnDiskPackageName(*(TEXT("/Game/CookTest/OnDiskMap_") + UniqueSuffix));

	// GetPackageOnDiskName: null, in-memory without LoadedPath, and package with distinct LoadedPath.
	TestEqual(TEXT("GetPackageOnDiskName(nullptr) is NAME_None"),
		FEntityStreamingCellEntity::GetPackageOnDiskName(nullptr), FName(NAME_None));

	UPackage* MapPackage = CreatePackage(*InMemoryPackageName.ToString());
	TestEqual(TEXT("GetPackageOnDiskName falls back to GetFName when LoadedPath is empty"),
		FEntityStreamingCellEntity::GetPackageOnDiskName(MapPackage), InMemoryPackageName);

	MapPackage->SetLoadedPath(FPackagePath::FromPackageNameChecked(OnDiskPackageName));
	TestEqual(TEXT("GetPackageOnDiskName returns LoadedPath package name when set"),
		FEntityStreamingCellEntity::GetPackageOnDiskName(MapPackage), OnDiskPackageName);

	UEntityStreamingAssetUserDataEntity* AssetUserData = NewObject<UEntityStreamingAssetUserDataEntity>(MapPackage);
	const FName EntityPkgA(*(OnDiskPackageName.ToString() / TEXT("EntityA")));
	const FName EntityPkgB(*(OnDiskPackageName.ToString() / TEXT("EntityB")));
	AssetUserData->CookEntityPackages = { EntityPkgA, EntityPkgB };

	// When not cooking (TargetPlatform == nullptr), OnCookEvent adds no dependencies.
	{
		FObjectSaveContextData NonCookSaveContext(MapPackage, /*TargetPlatform*/ nullptr, TEXT(""), SAVE_None);
		FCookEventContext NonCookContext(NonCookSaveContext);
		AssetUserData->OnCookEvent(ECookEvent::PlatformCookDependencies, NonCookContext);
		TestTrue(TEXT("OnCookEvent reports no dependencies when not cooking"),
			NonCookSaveContext.BuildResultDependencies.IsEmpty());
	}

	// When cooking, OnCookEvent reports CookEntityPackages on Save and recursive on-disk AssetRegistryQuery on Load using OnDiskPackageName.
	{
		FObjectSaveContextData CookSaveContext(MapPackage, TargetPlatform, TEXT(""), SAVE_None);
		FCookEventContext CookContext(CookSaveContext);
		AssetUserData->OnCookEvent(ECookEvent::PlatformCookDependencies, CookContext);

		const TArray<FCookDependency>* SaveDeps = CookSaveContext.BuildResultDependencies.Find(BuildResult::NAME_Save);
		if (TestNotNull(TEXT("Save build dependencies reported"), SaveDeps))
		{
			TArray<FName> ReportedSavePackages;
			for (const FCookDependency& Dep : *SaveDeps)
			{
				if (Dep.GetType() == ECookDependency::Package)
				{
					ReportedSavePackages.Add(Dep.GetPackageName());
				}
			}
			TestTrue(TEXT("CookEntityPackages A reported as Save Package dependency"), ReportedSavePackages.Contains(EntityPkgA));
			TestTrue(TEXT("CookEntityPackages B reported as Save Package dependency"), ReportedSavePackages.Contains(EntityPkgB));
		}

		const TArray<FCookDependency>* LoadDeps = CookSaveContext.BuildResultDependencies.Find(BuildResult::NAME_Load);
		bool bFoundExpectedARQuery = false;
		if (TestNotNull(TEXT("Load build dependencies reported"), LoadDeps))
		{
			for (const FCookDependency& Dep : *LoadDeps)
			{
				if (Dep.GetType() == ECookDependency::AssetRegistryQuery)
				{
					if (const FARFilter* Filter = Dep.GetARFilter())
					{
						if (Filter->bRecursivePaths && Filter->bIncludeOnlyOnDiskAssets && Filter->PackagePaths.Contains(OnDiskPackageName))
						{
							bFoundExpectedARQuery = true;
							break;
						}
					}
				}
			}
		}
		TestTrue(TEXT("Load AssetRegistryQuery uses LoadedPath on-disk package name with bRecursivePaths and bIncludeOnlyOnDiskAssets"),
			bFoundExpectedARQuery);
	}

	// AppendToClassSchema: wired via UClass static function table and hashes CellPackageGenerationVersion.
	{
		FBlake3 DerivedHasher;
		FAppendToClassSchemaContext DerivedContext(&DerivedHasher);
		UEntityStreamingAssetUserDataEntity::StaticClass()->CallAppendToClassSchema(DerivedContext);
		const FBlake3Hash DerivedAppendHash = DerivedHasher.Finalize();

		FBlake3 BaseHasher;
		FAppendToClassSchemaContext BaseContext(&BaseHasher);
		UEntityStreamingAssetUserData::StaticClass()->CallAppendToClassSchema(BaseContext);
		const FBlake3Hash BaseAppendHash = BaseHasher.Finalize();

		FBlake3 ExpectedHasher;
		FAppendToClassSchemaContext ExpectedContext(&ExpectedHasher);
		UEntityStreamingAssetUserData::StaticClass()->CallAppendToClassSchema(ExpectedContext);
		const uint32 Version = FEntityStreamingCellEntity::CellPackageGenerationVersion;
		ExpectedHasher.Update(&Version, sizeof(Version));
		const FBlake3Hash ExpectedAppendHash = ExpectedHasher.Finalize();

		TestTrue(TEXT("AppendToClassSchema output differs from base UEntityStreamingAssetUserData"), DerivedAppendHash != BaseAppendHash);
		TestTrue(TEXT("AppendToClassSchema hashes CellPackageGenerationVersion"), DerivedAppendHash == ExpectedAppendHash);
		TestTrue(TEXT("UClass::GetSchemaHash differs from base class"),
			UEntityStreamingAssetUserDataEntity::StaticClass()->GetSchemaHash(/*bSkipEditorOnly*/ false) !=
			UEntityStreamingAssetUserData::StaticClass()->GetSchemaHash(/*bSkipEditorOnly*/ false));
	}

	return true;
}

} // namespace EntityStreamingCookTests

#undef TEST_NAME_ROOT

#endif // WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS
