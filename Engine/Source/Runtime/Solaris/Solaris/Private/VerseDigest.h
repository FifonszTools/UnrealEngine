// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "UObject/PrimaryAssetId.h"
#include "UObject/SoftObjectPath.h"
#include "VerseDigest.generated.h"

class UVerseDigestEditorOptionalData;

UENUM()
enum class EVerseDigestVariant : uint8
{
	PublicAndEpicInternal = 0,
	PublicOnly = 1,
};

struct FManifestDependency
{
	TArray<uint8> Dependency;
};

/// One `@preload` class's preloads as a digest's payload carries them. The payload maps them to and from the compiled
/// package registry's usage nodes; the digest object holds them only to save them (UVerseDigest::PreloadableAssets).
struct FPreloadAssetSet
{
	FString VersePath;
	TSet<FPrimaryAssetId> PreloadAssets;
};

/*
 * Container object for a Verse digest source snippet
 */
UCLASS(MinimalAPI, notplaceable, hidedropdown, noteditinlinenew)
class UVerseDigest : public UObject
{
	GENERATED_BODY()

public:

	// The project this digest belongs to
	// (for determining the local file path of the digest)
	UPROPERTY()
	FString ProjectName;

	/// With unfiltered digests this field is only kept around for cooking compatibility purposes. Will be removed in a future release.
	UPROPERTY()
	EVerseDigestVariant Variant_DEPRECATED;

	UPROPERTY()
	uint32 VerseVersion;

	/// The actual part of the digest considered as the payload.
	TArray<uint8> DigestCode;
	TArray<uint8> ManifestCode;
	TArray<FManifestDependency> DependencyPackages;
	TSet<FSoftObjectPath> ClassImports;
	TArray<FName> DigestDependencyPackageNames;

	/**
	 * The `@preload` class' asset dependencies; this member is a temporary staging ground for them between game-thread
	 * when it's safe to resolve preloads and async-loading when they're actually needed.
	 */
	TArray<FPreloadAssetSet> PreloadableAssets;

	virtual void Serialize(FArchive& Ar) override;
	virtual void PreSave(FObjectPreSaveContext ObjectSaveContext) override;
	virtual void PostLoad() override;

private:
	SOLARIS_API virtual void GetAssetRegistryTags(FAssetRegistryTagsContext Context) const override;

#if WITH_EDITORONLY_DATA
	UPROPERTY()
	TObjectPtr<UVerseDigestEditorOptionalData> EditorOnlyPayload;
#endif
};

/*
 * Carries a UVerseDigest's payload in the editor-optional segment for the purposes of reducing memory usage.
 * This is not loaded on clients, and servers do not get this created for their respective cooked `UVerseDigest` objects.
 */
UCLASS(Optional, Within=VerseDigest, MinimalAPI, notplaceable, hidedropdown, noteditinlinenew)
class UVerseDigestEditorOptionalData : public UObject
{
	GENERATED_BODY()
public:
	virtual void Serialize(FArchive& Ar) override;
};
