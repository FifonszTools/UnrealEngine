// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Engine/AssetUserData.h"
#include "Templates/SharedPointer.h"
#include "UObject/ObjectMacros.h"

#include "DNA3AssetUserData.generated.h"

class FObjectPreSaveContext;
class ITargetPlatform;
class UDNA3Asset;

// Attaches a DNA3 asset to a skeletal mesh, beside the legacy DNA user data a mesh may also carry.
UCLASS(MinimalAPI, BlueprintType, meta = (DisplayName = "DNA3 Data"))
class UDNA3AssetUserData : public UAssetUserData
{
	GENERATED_BODY()

public:
	// The DNA3 asset a RigLogic5 node evaluates for the mesh.
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Asset", meta = (DisplayName = "DNA3"))
	TObjectPtr<UDNA3Asset> DNA3Asset;

	// The image extension's CookMeshData the cooked package this was loaded from carries; null for one no cook wrote, a
	// package cooked with none, or bytes its archive does not hold. Immutable once loaded. Game thread. By reference: a
	// bind compares it, copying no pointer.
	DNA3MODULE_API const TSharedPtr<const TArray<uint8>>& GetCookedMeshData() const;

	// The tagged properties; then, in a cook's save and a cooked load alone, u8 the layout of the cooked form and the
	// cooked mesh data as TArray<uint8> saves it, or u8 0 for none. A cooked load that finds no such byte, another layout
	// or a length its archive does not hold keeps none; under the cooked loader or the package's own linker it reads on
	// from its export's end, no error of the mesh's load. An editor package's bytes are the tagged properties alone, with
	// no custom version.
	virtual void Serialize(FArchive& Ar) override;
	// A cook's PreSave of the mesh's package for a target, where this is a skeletal mesh's: the image extension's cooked
	// mesh data of DNA3Asset for the mesh, through the derived data cache under GetMeshDataCookKey, behind
	// ValidateCookedMeshData, all three of the one ReadMeshDataInputs: what the target's cook Serialize writes. A built one that check refuses is not written:
	// one Warning.
	virtual void PreSave(FObjectPreSaveContext SaveContext) override;
#if WITH_EDITOR
	// The image extension's MeshData cook dependencies, and DNA3Asset's package: its source bytes are what the cooked
	// mesh data is made from.
	virtual void OnCookEvent(UE::Cook::ECookEvent CookEvent, UE::Cook::FCookEventContext& CookContext) override;
	// Releases every target's prepared mesh data: the cooker calls it on every object of a package it has done saving,
	// every target and every pass.
	virtual void ClearAllCachedCookedPlatformData() override;
#endif
#if WITH_EDITORONLY_DATA
	// The layout of the cooked form Serialize adds: no package cooked by a build before a step of it is kept. Compile-time
	// facts alone, as UDNA3Asset::AppendToClassSchema.
	static void AppendToClassSchema(FAppendToClassSchemaContext& Context);
#endif

private:
	TSharedPtr<const TArray<uint8>> CookedMeshData;
#if WITH_EDITOR
	struct FPreparedMeshData
	{
		// The derived data cache's key the bytes were taken or built under.
		FString CacheKey;
		// Never empty.
		TArray<uint8> Bytes;
	};
	// What a cook's PreSave for this mesh prepares; null where none. A standing entry of the same key is shared, with no
	// cache asked. Game thread.
	TSharedPtr<FPreparedMeshData> PrepareCook() const;
	// By target: a save writes what its own target's PreSave prepared, none with no PreSave for it, and an entry stands
	// until the next PreSave for its target or ClearAllCachedCookedPlatformData, so a later save pass of the same target,
	// which the cooker runs with no PreSave, writes what the first wrote. Entries of one key share one buffer: a second
	// target's PreSave, which the cooker runs back to back with the first's, ahead of the first's put landing, asks no
	// cache. Written on the game thread by PreSave, never during a cook's Serialize, which reads it on a save worker.
	TMap<const ITargetPlatform*, TSharedRef<FPreparedMeshData>> CookedMeshDataByTarget;
#endif
};
