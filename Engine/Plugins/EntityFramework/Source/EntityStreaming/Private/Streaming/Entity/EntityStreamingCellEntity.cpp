// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Streaming/Entity/EntityStreamingCellEntity.h"
#include "Streaming/Entity/AssetUserDataEntity.h"
#include "Streaming/EntityStreamingCellAsset.h"
#include "Streaming/EntityStreamingCellInstance.h"
#include "EntityStreamingFwd.h"
#include "EntityStreamingLog.h"
#include "Entity.h"
#if WITH_EDITOR
#include "Algo/ForEach.h"
#include "Cooker/CookDependency.h"
#endif // WITH_EDITOR
#include "Engine/Level.h"
#include "UObject/LinkerInstancingContext.h"
#include "UObject/UObjectGlobals.h"

FEntityStreamingCellEntity::FEntityStreamingCellEntity(ULevel* InLevel)
	:Level(InLevel)
{}

#if WITH_EDITOR
FBlake3Hash FEntityStreamingCellEntity::ComputeCellPackageGenerationHash(const FGraphCompiler::FCompiledGraphTree& InCompiledGraphTree, int32 InCellIndex)
{
	FBlake3 Hasher;
	const uint32 Version = CellPackageGenerationVersion;
	Hasher.Update(&Version, sizeof(Version));

	auto HashEntities = [&Hasher](const TArray<FGraphCompiler::FCellNode::FEntity>& Entities)
	{
		TArray<FString> Keys;
		Keys.Reserve(Entities.Num());
		for (const FGraphCompiler::FCellNode::FEntity& Entity : Entities)
		{
			// Names are case insensitive and print with the spelling they were first created with in the process, which can differ between
			// cooks (a map name typed on the command line). Hash them lower case so that such a difference does not recook the cell.
			Keys.Add((Entity.Path.ToString() + TEXT("|") + Entity.Package.ToString() + TEXT("|") + Entity.Class.ToString()).ToLower());
		}
		Keys.Sort();

		const int32 NumKeys = Keys.Num();
		Hasher.Update(&NumKeys, sizeof(NumKeys));
		for (const FString& Key : Keys)
		{
			Hasher.Update(*Key, (Key.Len() + 1) * sizeof(TCHAR));
		}
	};
	HashEntities(InCompiledGraphTree[InCellIndex].Entities);
	HashEntities(InCompiledGraphTree[InCellIndex].InnerEntities);

	struct FPrerequisiteEntityInfo
	{
		FGuid CellGuid;
		FTopLevelAssetPath Class;
	};

	TArray<FGuid> PrerequisiteGuids;
	TMap<FString, FPrerequisiteEntityInfo> PrerequisiteEntities;
	TSet<int32> Visited;
	TArray<int32> Stack = InCompiledGraphTree[InCellIndex].Prerequisites;
	while (!Stack.IsEmpty())
	{
		const int32 PrerequisiteIndex = Stack.Pop(EAllowShrinking::No);
		bool bAlreadyVisited = false;
		Visited.Add(PrerequisiteIndex, &bAlreadyVisited);
		if (!bAlreadyVisited)
		{
			const FGraphCompiler::FCompiledCellNode& PrerequisiteCell = InCompiledGraphTree[PrerequisiteIndex];
			PrerequisiteGuids.Add(PrerequisiteCell.Guid);

			for (const FGraphCompiler::FCellNode::FEntity& Entity : PrerequisiteCell.Entities)
			{
				PrerequisiteEntities.Add(Entity.Path.ToString().ToLower(), { PrerequisiteCell.Guid, Entity.Class });
			}
			for (const FGraphCompiler::FCellNode::FEntity& InnerEntity : PrerequisiteCell.InnerEntities)
			{
				PrerequisiteEntities.Add(InnerEntity.Path.ToString().ToLower(), { PrerequisiteCell.Guid, InnerEntity.Class });
			}

			Stack.Append(PrerequisiteCell.Prerequisites);
		}
	}
	PrerequisiteGuids.Sort();
	const int32 NumPrerequisiteGuids = PrerequisiteGuids.Num();
	Hasher.Update(&NumPrerequisiteGuids, sizeof(NumPrerequisiteGuids));
	for (const FGuid& PrerequisiteGuid : PrerequisiteGuids)
	{
		Hasher.Update(&PrerequisiteGuid, sizeof(PrerequisiteGuid));
	}

	// Each root entity's outer chain is imported from the prerequisite cell that owns each ancestor entity.
	// An import stores the outer's owning cell package and class, neither of which is covered by PrerequisiteCell.Guid
	// for inner entities (or class changes on existing entities). Hash the owning cell Guid and class of each imported
	// ancestor; unrelated entities in a prerequisite cell do not affect the hash.
	TArray<FString> ImportedOuterKeys;
	TSet<FString> VisitedAncestorPaths;
	for (const FGraphCompiler::FCellNode::FEntity& Entity : InCompiledGraphTree[InCellIndex].Entities)
	{
		FString AncestorPath = Entity.Path.ToString().ToLower();
		int32 LastDotIndex = INDEX_NONE;
		while (AncestorPath.FindLastChar(TEXT('.'), LastDotIndex))
		{
			AncestorPath.LeftInline(LastDotIndex, EAllowShrinking::No);
			bool bAlreadyVisitedAncestor = false;
			VisitedAncestorPaths.Add(AncestorPath, &bAlreadyVisitedAncestor);
			if (bAlreadyVisitedAncestor)
			{
				break;
			}
			if (const FPrerequisiteEntityInfo* OwnerInfo = PrerequisiteEntities.Find(AncestorPath))
			{
				ImportedOuterKeys.Add(
					AncestorPath + TEXT("|")
					+ OwnerInfo->CellGuid.ToString(EGuidFormats::Digits).ToLower() + TEXT("|")
					+ OwnerInfo->Class.ToString().ToLower());
			}
		}
	}
	ImportedOuterKeys.Sort();
	const int32 NumImportedOuterKeys = ImportedOuterKeys.Num();
	Hasher.Update(&NumImportedOuterKeys, sizeof(NumImportedOuterKeys));
	for (const FString& Key : ImportedOuterKeys)
	{
		Hasher.Update(*Key, (Key.Len() + 1) * sizeof(TCHAR));
	}

	return Hasher.Finalize();
}

TArray<FName> FEntityStreamingCellEntity::GetCellEntityPackages(const FGraphCompiler::FCellNode& InCellNode, FName InMapPackageName)
{
	TSet<FName> EntityPackages;
	auto AddEntity = [&EntityPackages, InMapPackageName](const FGraphCompiler::FCellNode::FEntity& Entity)
	{
		// An entity package created while loading (an inherited entity not saved yet) has no loaded path, hence no name and nothing on disk to depend on.
		if (Entity.Package != InMapPackageName && !Entity.Package.IsNone())
		{
			EntityPackages.Add(Entity.Package);
		}
	};
	Algo::ForEach(InCellNode.Entities, AddEntity);
	Algo::ForEach(InCellNode.InnerEntities, AddEntity);

	TArray<FName> SortedEntityPackages = EntityPackages.Array();
	SortedEntityPackages.Sort(FNameLexicalLess());
	return SortedEntityPackages;
}

TArray<FAssetDependency> FEntityStreamingCellEntity::GetCellPackageDependencies(const FGraphCompiler::FCellNode& InCellNode, FName InMapPackageName)
{
	return GetCellPackageDependencies(GetCellEntityPackages(InCellNode, InMapPackageName));
}

TArray<FAssetDependency> FEntityStreamingCellEntity::GetCellPackageDependencies(TConstArrayView<FName> InEntityPackages)
{
	// Same properties as World Partition cells: not a runtime dependency, but its own runtime dependencies are.
	// The map is not listed for that reason: its runtime dependencies are not those of the cell. See PopulateGeneratedPackage().
	TArray<FAssetDependency> PackageDependencies;
	PackageDependencies.Reserve(InEntityPackages.Num());
	for (FName EntityPackage : InEntityPackages)
	{
		PackageDependencies.Add(FAssetDependency::PackageDependency(EntityPackage,
			UE::AssetRegistry::EDependencyProperty::Hard | UE::AssetRegistry::EDependencyProperty::Build));
	}
	return PackageDependencies;
}

FName FEntityStreamingCellEntity::GetPackageOnDiskName(const UPackage* InPackage)
{
	if (!InPackage)
	{
		return NAME_None;
	}
	return !InPackage->GetLoadedPath().IsEmpty()
		? InPackage->GetLoadedPath().GetPackageFName()
		: InPackage->GetFName();
}

UEntityStreamingAssetUserData* FEntityStreamingCellEntity::Link(const FGraphCompiler::FCompiledGraphTree& InCompiledGraphTree, EStreamingGenerationType InType)
{
	UEntityStreamingAssetUserDataEntity* EntityStreamingAssetUserData = nullptr;

	CompiledGraphTree = InCompiledGraphTree;

	if (InType == EStreamingGenerationType::PlayInEditor || InType == EStreamingGenerationType::EditorGame || InType == EStreamingGenerationType::Cooking)
	{
		EntityStreamingAssetUserData = NewObject<UEntityStreamingAssetUserDataEntity>(Level);

		// during cooking, remaining work will be done through the FWorldCookPackageSplitter::ISubSplitter interface.
		if (InType != EStreamingGenerationType::Cooking)
		{
			EntityStreamingAssetUserData->UncookedContext = MakeUnique<UEntityStreamingAssetUserData::FUncookedContext>();
			EntityStreamingAssetUserData->UncookedContext->CellEntityMap.Reserve(CompiledGraphTree.Num());
			EntityStreamingAssetUserData->InstancingContext = MakeUnique<FLinkerInstancingContext>();

			// Reserve space for entity cells
			EntityStreamingAssetUserData->StreamingCells.Reserve(CompiledGraphTree.Num());

			// Add entity cells
			for (const FGraphCompiler::FCompiledCellNode& CellNode : CompiledGraphTree)
			{
				FEntityStreamingCell& EntityStreamingCell = EntityStreamingAssetUserData->StreamingCells.Add_GetRef(
				{
					.Guid = CellNode.Guid,
					.Bounds = CellNode.Bounds,
					.bIsSpatial = CellNode.bIsSpatial,
					.StreamingDistance = CellNode.StreamingDistance,
					.Assets = CellNode.Assets,
					.Dependents = CellNode.Dependents,
					.Prerequisites = CellNode.Prerequisites,
					.Filters = CellNode.Filters
				});

				UEntityStreamingAssetUserData::FUncookedContext::FCell& UncookedCell = EntityStreamingAssetUserData->UncookedContext->CellEntityMap.FindOrAdd(EntityStreamingCell.Guid);

				TSet<FName> CellPackages;
				CellPackages.Reserve(CellNode.Entities.Num());
				for (const FGraphCompiler::FCellNode::FEntity& Entity : CellNode.Entities)
				{
					UncookedCell.Entities.Add(
					{
						.Package = Entity.Package,
						.Path = Entity.Path,
					});

					CellPackages.Add(Entity.Package);
				}

				for (const FGraphCompiler::FCellNode::FEntity& InnerEntity : CellNode.InnerEntities)
				{
					UncookedCell.InnerEntities.Add(
					{
						.Package = InnerEntity.Package,
						.Path = InnerEntity.Path,
					});

					CellPackages.Add(InnerEntity.Package);
				}

				UncookedCell.Packages = CellPackages.Array();
			}

			if (InType == EStreamingGenerationType::PlayInEditor)
			{
				for (const FEntityStreamingCell& EntityStreamingCell : EntityStreamingAssetUserData->StreamingCells)
				{
					UEntityStreamingAssetUserData::FUncookedContext::FCell& UncookedCell = EntityStreamingAssetUserData->UncookedContext->CellEntityMap.FindChecked(EntityStreamingCell.Guid);
					UncookedCell.InstancingContext = EntityStreamingAssetUserData->InstancingContext.Get();

					const UPackage* LevelPackage = Level->GetPackage();
					const FName LoadedLevelPackage = LevelPackage->GetLoadedPath().GetPackageFName();

					for (FName UncookedPackage : UncookedCell.Packages)
					{
						if (UncookedPackage != LoadedLevelPackage)
						{
							FString InstancedUncookedPackage = UncookedPackage.ToString();
							verify(InstancedUncookedPackage.RemoveFromStart(LoadedLevelPackage.ToString()));
							InstancedUncookedPackage.InsertAt(0, LevelPackage->GetName());
							UncookedCell.InstancingContext->AddPackageMapping(UncookedPackage, *UWorld::ConvertToPIEPackageName(InstancedUncookedPackage, LevelPackage->GetPIEInstanceID()));
						}
					}
				}
			}
		}
		else
		{
			// Reported on the map package by the asset user data, see UEntityStreamingAssetUserDataEntity::OnCookEvent().
			const FName LevelPackageName = GetPackageOnDiskName(Level->GetPackage());
			TSet<FName> EntityPackages;
			auto AddEntity = [&EntityPackages, LevelPackageName](const FGraphCompiler::FCellNode::FEntity& Entity)
			{
				if (Entity.Package != LevelPackageName && !Entity.Package.IsNone())
				{
					EntityPackages.Add(Entity.Package);
				}
			};
			for (const FGraphCompiler::FCompiledCellNode& CellNode : CompiledGraphTree)
			{
				Algo::ForEach(CellNode.Entities, AddEntity);
				Algo::ForEach(CellNode.InnerEntities, AddEntity);
			}
			EntityStreamingAssetUserData->CookEntityPackages = EntityPackages.Array();
			EntityStreamingAssetUserData->CookEntityPackages.Sort(FNameLexicalLess());
		}

		Level->AddAssetUserData(EntityStreamingAssetUserData);
	}

	return EntityStreamingAssetUserData;
}

FWorldCookPackageSplitter::ISubSplitter* FEntityStreamingCellEntity::MakeCookPackageSplitter()
{
	return this;
}

void FEntityStreamingCellEntity::ReleaseCookPackageSplitter(TNotNull<FWorldCookPackageSplitter::ISubSplitter*> CookPackageSplitter)
{
	check(CookPackageSplitter == this);
}

TArray<ICookPackageSplitter::FGeneratedPackage> FEntityStreamingCellEntity::GetGenerateList(const UPackage* OwnerPackage)
{
	TArray<ICookPackageSplitter::FGeneratedPackage> GeneratedPackages;

	// Reserve space for entity cells
	GeneratedPackages.Reserve(CompiledGraphTree.Num());

	auto CreatedGeneratedCellPackage = [this, &GeneratedPackages, &OwnerPackage](int32 CellIndex) -> UPackage*
	{
		const FGraphCompiler::FCompiledCellNode& CellNode = CompiledGraphTree[CellIndex];

		ICookPackageSplitter::FGeneratedPackage GeneratedPackage;
		GeneratedPackage.GeneratedRootPath = OwnerPackage->GetName();
		GeneratedPackage.RelativePath = CellNode.Guid.ToString(EGuidFormats::Base36Encoded);
		GeneratedPackage.SetCreateAsMap(false);

		// The cooker hashes GenerationHash and the saved hash of each PackageDependencies entry, in this order, into the cell package hash.
		// Incremental cooks recook the cell when that hash changes. Legacy iterative cooks are deprecated and do not skip OFPE cells
		// (external entity packages are not in NeverCookPackageList).
		TArray<FName> EntityPackages = GetCellEntityPackages(CellNode, GetPackageOnDiskName(OwnerPackage));
		GeneratedPackage.PackageDependencies = GetCellPackageDependencies(EntityPackages);
		GeneratedPackage.GenerationHash = ComputeCellPackageGenerationHash(CompiledGraphTree, CellIndex);

		GeneratedPackages.Add(GeneratedPackage);

		const FString GeneratedPackageName = ICookPackageSplitter::ConstructGeneratedPackageName(*GeneratedPackage.GeneratedRootPath, *GeneratedPackage.RelativePath);
		UPackage* CookGeneratedPackage = CreatePackage(*GeneratedPackageName);
		CookGeneratedPackage->SetLoadedPath(FPackagePath::FromPackageNameChecked(GeneratedPackageName));
		CookCellEntityPackages.Add(CookGeneratedPackage->GetFName(), MoveTemp(EntityPackages));

		return CookGeneratedPackage;
	};

	// Process entity cells from CompiledGraphTree - declare packages for cells with prerequisites
	for (int32 CellIndex = 0; CellIndex < CompiledGraphTree.Num(); CellIndex++)
	{
		const FGraphCompiler::FCompiledCellNode& CellNode = CompiledGraphTree[CellIndex];
		if (CellNode.Prerequisites.Num())
		{
			UPackage* CookGeneratedPackage = CreatedGeneratedCellPackage(CellIndex);

			// Track this as an entity cell package
			CookEntitiesCellsPackages.Add(CookGeneratedPackage);

			// Create a top-level asset for this package
			UEntityStreamingCellAsset* EntityStreamingCellAsset = NewObject<UEntityStreamingCellAsset>(CookGeneratedPackage, NAME_None, RF_Public);
			EntityStreamingCellAsset->Entities.Reserve(CellNode.Entities.Num());
			CookCellAssets.Add(EntityStreamingCellAsset);

			// Set node top-level entities external package
			for (const FGraphCompiler::FCellNode::FEntity& Entity : CellNode.Entities)
			{
				verse::entity* CellEntity = CastChecked<verse::entity>(Entity.Path.ResolveObject());
				CellEntity->SetExternalPackage(CookGeneratedPackage);
				CellEntity->GetOuter()->SetFlags(RF_GeneratePublicHash);
				CellEntity->RemoveFromParent();

				EntityStreamingCellAsset->Entities.Add(CellEntity);
			}
		}
	}

	return GeneratedPackages;
}

TOptional<bool> FEntityStreamingCellEntity::RequiresEmptyPackageBeforePopulate(const UPackage* Package)
{
	// Entities cells were populated in GetGenerateList()
	if (CookEntitiesCellsPackages.Contains(Package))
	{
		return false;
	}
	return TOptional<bool>();
}

bool FEntityStreamingCellEntity::PopulateGeneratedPackage(ICookPackageSplitter::FPopulateContext& PopulateContext)
{
	const ICookPackageSplitter::FGeneratedPackageForPopulate* GeneratedPackageForPopulate = PopulateContext.GetTargetGeneratedPackage();
	const FString& GeneratedPackagePath = GeneratedPackageForPopulate->RelativePath;
	UPackage* GeneratedPackage = PopulateContext.GetTargetPackage();
	check(GeneratedPackage);

	// Entities cells were populated in GetGenerateList()
	if (CookEntitiesCellsPackages.Contains(GeneratedPackage))
	{
		// These dependencies are added on the cell package: an edit to one of its external entity packages recooks it in an incremental cook.
		if (const TArray<FName>* EntityPackages = CookCellEntityPackages.Find(GeneratedPackage->GetFName()))
		{
			for (FName EntityPackage : *EntityPackages)
			{
				PopulateContext.ReportSaveDependency(UE::Cook::FCookDependency::Package(EntityPackage));
			}
		}

		// Entities that are not external are saved in the map, and the cell imports their outers from it. Same as World Partition cells.
		PopulateContext.ReportSaveDependency(UE::Cook::FCookDependency::Package(GetPackageOnDiskName(PopulateContext.GetOwnerPackage())));
		return true;
	}

	// Every cell package is filled in GetGenerateList(). An unknown one was re-created after a garbage collection and would be saved empty.
	UE_LOGF(LogEntityStreaming, Error, "PopulateGeneratedPackage: cell package %ls (%ls) was not filled by this splitter, its entities would be missing from the build", *GeneratedPackage->GetName(), *GeneratedPackagePath);
	return false;
}

bool FEntityStreamingCellEntity::PopulateGeneratorPackage(ICookPackageSplitter::FPopulateContext& PopulateContext)
{
	UEntityStreamingAssetUserDataEntity* EntityStreamingAssetUserData = Level->GetAssetUserDataChecked<UEntityStreamingAssetUserDataEntity>();

	// Dependencies of the map are reported by the asset user data: ReportSaveDependency() is ignored for the generator package.

	// Cell packages are populated in GetGenerateList() and kept alive by AddReferencedObjects() until Teardown().
	// Tell the cooker we are keeping them referenced so PostGarbageCollect() does not warn about them staying in memory.
	for (UPackage* CellPackage : CookEntitiesCellsPackages)
	{
		PopulateContext.ReportKeepReferencedPackage(CellPackage);
	}

	// Reserve space for entity cells
	EntityStreamingAssetUserData->StreamingCells.Reserve(CompiledGraphTree.Num());

	// Add entity cells
	for (const FGraphCompiler::FCompiledCellNode& CellNode : CompiledGraphTree)
	{
		FEntityStreamingCell& EntityStreamingCell = EntityStreamingAssetUserData->StreamingCells.Add_GetRef(
		{
			.Guid = CellNode.Guid,
			.Bounds = CellNode.Bounds,
			.bIsSpatial = CellNode.bIsSpatial,
			.StreamingDistance = CellNode.StreamingDistance,
			.Assets = CellNode.Assets,
			.Dependents = CellNode.Dependents,
			.Prerequisites = CellNode.Prerequisites,
			.Filters = CellNode.Filters
		});
	}

	return true;
}

void FEntityStreamingCellEntity::Teardown(ICookPackageSplitter::ETeardown Status)
{
	CookEntitiesCellsPackages.Empty();
	CookCellAssets.Empty();
	CookCellEntityPackages.Empty();
}
#endif // WITH_EDITOR

void FEntityStreamingCellEntity::AddReferencedObjects(FReferenceCollector& Collector)
{
#if WITH_EDITOR
	// Nothing else references the cell packages and assets between GetGenerateList() and their save.
	Collector.AddReferencedObjects(CookEntitiesCellsPackages);
	Collector.AddReferencedObjects(CookCellAssets);
#endif // WITH_EDITOR
}