// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "EntityStreamingFwd.h"
#include "Streaming/EntityStreamingCellInterface.h"

#if WITH_EDITOR
#include "Hash/Blake3.h"
#include "Misc/AssetRegistryInterface.h"
#endif // WITH_EDITOR

class ULevel;
class UEntityStreamingCellAsset;

class FEntityStreamingCellEntity : public IEntityStreamingCellInterface
{
public:
	FEntityStreamingCellEntity(ULevel* InLevel);

#if WITH_EDITORONLY_DATA
	/**
	 * Bump when the compiler or GetGenerateList() changes what the map or a cell package holds for the same entities, so that they are recooked.
	 * It is part of the generation hash of every cell and of the class schema of UEntityStreamingAssetUserDataEntity. The second is the one
	 * that recooks the map in an incremental cook: the cooker only asks for the cell hashes when it recooks the map.
	 */
	static constexpr uint32 CellPackageGenerationVersion = 2;
#endif // WITH_EDITORONLY_DATA

#if WITH_EDITOR
	// Incremental cook data of a cell package. These only read the compiled graph, so that tests can call them without a world or a cook.

	/**
	 * Hash of what decides the content of a cell package besides the bytes of its entity packages: the entities it holds, as roots or inner
	 * entities, with their packages, and the cells holding their outers, direct or not, which the cell package imports from.
	 * It does not depend on the order of the entities, of the prerequisites or of the cells in the graph, nor on the case of the names.
	 * Bounds, distances, assets and dependents are saved in the map and are not hashed.
	 */
	static FBlake3Hash ComputeCellPackageGenerationHash(const FGraphCompiler::FCompiledGraphTree& InCompiledGraphTree, int32 InCellIndex);

	/** External packages of the root and inner entities of a cell, sorted and distinct. Entities saved in the map package are skipped. */
	static TArray<FName> GetCellEntityPackages(const FGraphCompiler::FCellNode& InCellNode, FName InMapPackageName);

	/** One dependency per package of GetCellEntityPackages(), in the same order, with the properties World Partition uses for actor packages. */
	static TArray<FAssetDependency> GetCellPackageDependencies(const FGraphCompiler::FCellNode& InCellNode, FName InMapPackageName);
	static TArray<FAssetDependency> GetCellPackageDependencies(TConstArrayView<FName> InEntityPackages);

	/** On-disk package name for a package (its LoadedPath if set, otherwise its in-memory FName). */
	static FName GetPackageOnDiskName(const UPackage* InPackage);
#endif // WITH_EDITOR

private:
#if WITH_EDITOR
	//~Begin IEntityStreamingCellInterface interface
	virtual FWorldCookPackageSplitter::ISubSplitter* MakeCookPackageSplitter() override;
	virtual void ReleaseCookPackageSplitter(TNotNull<FWorldCookPackageSplitter::ISubSplitter*> CookPackageSplitter) override;
	//~End IEntityStreamingCellInterface interface

	//~Begin FGraphCompiler::ILinker interface
	virtual UEntityStreamingAssetUserData* Link(const FGraphCompiler::FCompiledGraphTree& InCompiledGraphTree, EStreamingGenerationType InType) override;
	//~End FGraphCompiler::ILinker interface

	//~Begin FWorldCookPackageSplitter::ISubSplitter interface
	virtual TArray<ICookPackageSplitter::FGeneratedPackage> GetGenerateList(const UPackage* OwnerPackage) override;
	virtual TOptional<bool> RequiresEmptyPackageBeforePopulate(const UPackage* Package) override;
	virtual bool PopulateGeneratedPackage(ICookPackageSplitter::FPopulateContext& PopulateContext) override;
	virtual bool PopulateGeneratorPackage(ICookPackageSplitter::FPopulateContext& PopulateContext) override;
	virtual TOptional<bool> SkipSaveGeneratorPackage(const UPackage* OwnerPackage) override { return TOptional<bool>(); }
	virtual void Teardown(ICookPackageSplitter::ETeardown Status) override;
	//~End FWorldCookPackageSplitter::ISubSplitter interface
#endif // WITH_EDITOR

	virtual void AddReferencedObjects(FReferenceCollector& Collector) override;

	ULevel* Level = nullptr;

#if WITH_EDITOR
	FGraphCompiler::FCompiledGraphTree CompiledGraphTree;

	TSet<TObjectPtr<UPackage>> CookEntitiesCellsPackages;
	TArray<TObjectPtr<UEntityStreamingCellAsset>> CookCellAssets;

	/** External entity packages each cell package is built from, by cell package name. */
	TMap<FName, TArray<FName>> CookCellEntityPackages;
#endif // WITH_EDITOR
};