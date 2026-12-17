// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "AssetRegistry/AssetData.h"
#include "ISolarisRuntime.h"
#include "VerseVM/VVMPackage.h"
#include "VerseVM/VVMPackageTypes.h"
#include "VerseProjectTypes.generated.h"

// Settings of a package
// This mirrors CSourcePackage::SSettings in the compiler
USTRUCT()
struct FVersePackageContainerSettings
{
	GENERATED_BODY()

	UPROPERTY()
	FString VersePath;            // Verse path of the root module of this package
	
	UPROPERTY()
	EVersePackageScope VerseScope = EVersePackageScope::PublicUser; // Origin/visibility of Verse code in this package

	UPROPERTY()
	EVersePackageRole VerseRole = EVersePackageRole::Source; // What state the package is currently in.

	UPROPERTY()
	TOptional<uint32> VerseVersion; // The language version the package targets.

	UPROPERTY()
	TArray<FString> DependencyPackages;   // Names of packages this package is dependent on

	UPROPERTY()
	FString VniDestDir;           // Destination directory for VNI generated C++ code (fully qualified)

	UPROPERTY()
	bool bAllowExperimental = false; // If true, this package can use experimental definitions (but cannot publish in UEFN).

	UPROPERTY()
	bool bEnableSceneGraph = false; // If true, this package can use scene graph (which impacts the generated asset digest)

	UPROPERTY()
	bool bEnableSceneGraphAnimation = false; // If true, this package can use scene graph animation (which impacts the generated asset digest)

	UPROPERTY()
	bool bEnableSkeletalMeshAsComponent = false; // If true, skeletal meshes reflect as a plain mesh_component when scene graph animation is off (impacts the generated asset digest)

	UPROPERTY()
	bool bEnableAssetRedirectorReflection = false;

	UPROPERTY()
	EVersePackageAssetAccessSpecifier DefaultAssetAccessSpecifier = EVersePackageAssetAccessSpecifier::Private;

	UPROPERTY()
	TArray<FString> AdditionalScopedAccessPaths; // Extra Verse paths granted access by the default scoped{} of asset-reflected modules

	UPROPERTY()
	bool bEnableVNI = true; // If true, non-imported native types will require VNI generated code.  Otherwise UHT generated code will be used

	UPROPERTY()
	TArray<FString> VerseRootModuleScopes; // If non-empty, specifies the Verse paths that the root module is scoped to.
};

USTRUCT()
struct FVerseSourceCode
{
	GENERATED_BODY()

	UPROPERTY()
	TArray<uint8> Code;
};

USTRUCT()
struct FVerseSourceFile
{
	GENERATED_BODY()

	UPROPERTY()
	FString Filename;

	UPROPERTY()
	TArray<FVerseSourceCode> CodeChunks;

	/**
	 * Helper function for calculating total source code size
	 */
	inline int32 GetSourceCodeSize() const
	{
		int32 TotalSize = 0;
		for (const FVerseSourceCode& Chunk : CodeChunks)
		{
			TotalSize += Chunk.Code.Num();
		}
		return TotalSize;
	}

	/**
	 * Helper function for setting source code and splitting it into chunks that will comply with replication array size limits
	 */
	inline void SetSourceCode(TConstArrayView<uint8> SourceCode)
	{
		CodeChunks.Empty();
		constexpr int32 MaxChunkSize = int32(TNumericLimits<uint16>::Max()) - 1;
		const uint8* Code = SourceCode.GetData();
		int32 Size = SourceCode.Num();		
		int32 NumChunks = (Size + MaxChunkSize - 1) / MaxChunkSize;
		CodeChunks.AddDefaulted(NumChunks);
		for (FVerseSourceCode& CodeChunk : CodeChunks)
		{
			int32 ChunkSize = FMath::Min(Size, MaxChunkSize);
			if (ChunkSize > 0)
			{
				CodeChunk.Code.AddZeroed(ChunkSize);
				FMemory::Memcpy(CodeChunk.Code.GetData(), Code, ChunkSize);
				Code += ChunkSize;
				Size -= ChunkSize;
			}
		}
	}

	/**
	 * Helper function for getting source code (merging chunks into continuous memory area allocated by client code)
	 */
	inline void GetSourceCode(TArrayView<uint8> OutSourceCode) const
	{
		checkf(OutSourceCode.Num() >= GetSourceCodeSize(), TEXT("Insufficient size of the destination array (%d) to fit source code data (%d)"), OutSourceCode.Num(), GetSourceCodeSize());
		uint8* OutCode = OutSourceCode.GetData();
		for (const FVerseSourceCode& Chunk : CodeChunks)
		{
			FMemory::Memcpy(OutCode, Chunk.Code.GetData(), Chunk.Code.Num());
			OutCode += Chunk.Code.Num();
		}
	}
};

// Specification of a package embedded in a project file
// This mirrors SPackageDesc in the compiler
USTRUCT()
struct FVersePackageContainer
{
	GENERATED_BODY()

	UPROPERTY()
	FString Name;

	UPROPERTY()
	FString DirPath;

	UPROPERTY()
	EVersePackageType PackageType = EVersePackageType::VNI;

	UPROPERTY()
	bool bEnableVerseAssetReflection = false;

	UPROPERTY()
	FVersePackageContainerSettings Settings;

	UPROPERTY()
	TArray<FVerseSourceFile> SourceFiles;

	TArray<FAssetData> Assets;

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	TOptional<Verse::FAssetManifest> AssetManifest;
	TOptional<Verse::FImportAsDependencies> AssetImportAsDependencies;
#endif
};

USTRUCT()
struct FVerseProjectContainer
{
	GENERATED_BODY()

	UPROPERTY()
	TArray<FVersePackageContainer> Packages;
};