// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Delegates/DelegateCombinations.h"
#include "Engine/EngineBaseTypes.h"
#include "ISMPartition/ISMComponentDescriptor.h"
#include "Math/Box.h"
#include "Math/Transform.h"
#include "Misc/Guid.h"
#include "Misc/Optional.h"
#include "Templates/Tuple.h"
#include "UObject/NameTypes.h"
#include "UObject/Object.h"
#include "UObject/ObjectMacros.h"
#include "UObject/ObjectPtr.h"
#include "UObject/SoftObjectPath.h"
#include "PackedMesh.generated.h"

#define UE_API PACKEDMESH_API

class FArchive;
class FDataValidationContext;
class FFeedbackContext;
class FOutputDevice;
class UMaterialInterface;
class URuntimeVirtualTexture;
class UStaticMesh;
class FAssetRegistryTagsContext;

UENUM()
enum class EPackedMeshTransformPrecision : uint8
{
	/** FTransform3f, chosen when every instance of the batch round-trips within the build epsilons. */
	Compressed,
	/** FTransform. */
	Full
};

USTRUCT()
struct FPackedMeshBuildSettings
{
	GENERATED_BODY()

	/** Largest position error, in centimeters, accepted when a batch is stored with compressed transforms. */
	UPROPERTY(EditAnywhere, Category = BuildSettings)
	float PositionEpsilon = 0.05f;

	UPROPERTY(EditAnywhere, Category = BuildSettings)
	float RotationEpsilon = 1e-4f;

	UPROPERTY(EditAnywhere, Category = BuildSettings)
	float ScaleEpsilon = 1e-4f;

	/** Reorders instances into spatial locality order so render and physics touch neighbours together. */
	UPROPERTY(EditAnywhere, Category = BuildSettings)
	bool bSortForLocality = true;

	/** Base seed; each batch derives its own by hashing this together with the batch's own content, so its seed survives the batches around it being reordered. */
	UPROPERTY(EditAnywhere, Category = BuildSettings)
	int32 RandomSeed = 0;

	/** Warn when the packed mesh local bounds exceed this size on any axis. 0 disables the check. */
	UPROPERTY(EditAnywhere, Category = BuildSettings)
	double MaxRecommendedExtent = 0.0;
};

/**
 * What a batch's part mesh looked like when the packed mesh was baked, so the editor can tell a mesh that changed since
 * from one that did not. Editor-only: a cooked game has no mesh identity to compare against and reads the mesh live.
 */
USTRUCT()
struct FPackedMeshSourceDigest
{
	GENERATED_BODY()

	UPROPERTY()
	TArray<FName> SlotNames;

	UPROPERTY()
	TArray<FSoftObjectPath> DefaultMaterials;

	UPROPERTY()
	FBox MeshBounds = FBox(ForceInit);

	/** False for a batch baked before digests were recorded, or from a mesh that was still compiling. */
	bool IsSet() const { return !SlotNames.IsEmpty() || MeshBounds.IsValid != 0; }

	UE_API bool operator==(const FPackedMeshSourceDigest& Other) const;
	bool operator!=(const FPackedMeshSourceDigest& Other) const { return !(*this == Other); }

	/** Names of the parts that differ from Other (slot names, default materials, bounds), for a message naming the cause; empty when equal. */
	UE_API FString DescribeDifference(const FPackedMeshSourceDigest& Other) const;
};

/**
 * One static mesh with N baked instances that share materials and render flags. The instance arrays are
 * index-parallel and are already in spatial locality order; producers must not rely on instance indices.
 */
USTRUCT()
struct FPackedMeshBatch
{
	GENERATED_BODY()

	UPROPERTY()
	TObjectPtr<UStaticMesh> Mesh;

	/**
	 * Index into UPackedMesh::UniqueMaterials for each material slot of Mesh as it was at bake time, INDEX_NONE for a
	 * slot that keeps following the live mesh default. Only explicit producer overrides are recorded; resolve through
	 * ResolveUniqueMaterial so an override stays on its slot when the mesh's slots are reordered.
	 */
	UPROPERTY()
	TArray<int32> MaterialSlotToUniqueMaterial;

	/** Mesh slot name each MaterialSlotToUniqueMaterial entry was recorded against, index-parallel with it. */
	UPROPERTY()
	TArray<FName> MaterialSlotNames;

	/**
	 * Full ISM component descriptor, the batching key next to Mesh and the materials, so a batch carries what a
	 * Packed Level Actor cluster carries. Its StaticMesh, OverrideMaterials, OverlayMaterial and RuntimeVirtualTextures
	 * are reset by the builder; Mesh, MaterialSlotToUniqueMaterial and the two hard references below carry them.
	 * ComponentClass, Mobility, bSelectable, bHasPerInstanceHitProxies, LightmapType and the light map resolution
	 * override have no meaning for a component-less static batch, so the builder resets them to their defaults and they
	 * never split instances onto separate batches. An instance whose descriptor is bIsEditorOnly is left out of the bake.
	 * Its navigation settings (bCanEverAffectNavigation, the obstacle and nav area overrides, fill collision underneath,
	 * rasterize as filled convex volume) are honored as an ISM component built from it would honor them. A default
	 * descriptor copies bCanEverAffectNavigation from the project's static mesh component default, so producers set it.
	 */
	UPROPERTY()
	FSoftISMComponentDescriptor Descriptor;

	UPROPERTY()
	TObjectPtr<UMaterialInterface> OverlayMaterial;

	UPROPERTY()
	TArray<TObjectPtr<URuntimeVirtualTexture>> RuntimeVirtualTextures;

	UPROPERTY()
	EPackedMeshTransformPrecision TransformPrecision = EPackedMeshTransformPrecision::Full;

	UPROPERTY()
	int32 NumCustomDataFloats = 0;

	UPROPERTY()
	int32 RandomSeed = 0;

	/** Packed-mesh-space union of the instance bounds. */
	UPROPERTY()
	FBox LocalBounds = FBox(ForceInit);

#if WITH_EDITORONLY_DATA
	/** Identity of Mesh at bake time; compared to the live mesh in the editor to report a stale bake. */
	UPROPERTY()
	FPackedMeshSourceDigest SourceDigest;
#endif // WITH_EDITORONLY_DATA

	/**
	 * Only the array selected by TransformPrecision is populated. Neither FTransform3f nor FTransform can be
	 * bulk-serialized, so SerializeBulkData writes and reads them one element at a time.
	 */
	TArray<FTransform3f> CompressedTransforms;
	TArray<FTransform> FullTransforms;

	/** GetNumInstances() * NumCustomDataFloats values, bulk-serialized. Stripped for server-only targets. */
	TArray<float> PerInstanceCustomData;

	/** One baked random id per instance, bulk-serialized. Stripped for server-only targets. */
	TArray<float> PerInstanceRandomIDs;

	UE_API int32 GetNumInstances() const;
	UE_API FTransform GetInstanceTransform(int32 InstanceIndex) const;

	/**
	 * True when NumCustomDataFloats is not negative and PerInstanceCustomData holds exactly GetNumInstances() *
	 * NumCustomDataFloats values. The product is computed in int64 so a crafted stride cannot wrap around to match
	 * PerInstanceCustomData's real count.
	 */
	UE_API bool HasConsistentCustomData() const;

	/**
	 * Unique material index for slot LiveSlotIndex of LiveMesh. A live slot name is trusted, and resolves to the
	 * baked entry of that name, only when the name is not NAME_None and identifies exactly one baked slot and
	 * exactly one live slot. Otherwise resolution falls back to position: by index when the slot count is unchanged
	 * (a rename, or a name that cannot disambiguate); INDEX_NONE when the slot count changed, so a structural change
	 * drops the override instead of painting the wrong surface. Position never hands out a baked entry whose own name
	 * another live slot is trusted with, so no two live slots resolve to the same baked slot that way.
	 */
	UE_API int32 ResolveUniqueMaterial(const UStaticMesh& LiveMesh, int32 LiveSlotIndex) const;

	/**
	 * Called by UPackedMesh::Serialize, and by its T3D export and import. CompressedTransforms and FullTransforms are
	 * serialized element by element because their types cannot be bulk-serialized; PerInstanceCustomData and
	 * PerInstanceRandomIDs are bulk-serialized.
	 */
	UE_API void SerializeBulkData(FArchive& Ar, bool bStripRenderOnlyData);
};

/**
 * A baked set of static mesh instances rendered and collided as a unit by a mesh_component.
 * Produced, refreshed and rebuilt only through FPackedMeshBuilder, which tells the components drawing it; never edit
 * the arrays by hand.
 *
 * A packed mesh is static scenery. Its entity can be relocated (placed, streamed, dragged in the editor), but every move
 * rebuilds each batch's proxy and teleports each of its bodies, a scale change recreates every body, and the bodies
 * report a static owner with no velocity, so a character standing on a moving packed mesh is not carried along.
 *
 * Collision and overlap events are raised by the other entity only: a Verse body touching a packed mesh, or an entity
 * overlapping one, reports it through its own events, while the packed mesh's mesh_component raises none of its own.
 * A listener of its EntityEnteredEvent or EntityExitedEvent gets a warning, once.
 */
UCLASS(MinimalAPI, BlueprintType)
class UPackedMesh : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY(VisibleAnywhere, Category = "Packed Mesh")
	TArray<FPackedMeshBatch> Batches;

	/** Every material any batch resolves to, mesh defaults included, ordered by asset path. Its index is the component-level material override slot. */
	UPROPERTY(VisibleAnywhere, Category = "Packed Mesh")
	TArray<TObjectPtr<UMaterialInterface>> UniqueMaterials;

	/** Verse property name of each unique material slot, index-parallel with UniqueMaterials. */
	UPROPERTY(VisibleAnywhere, Category = "Packed Mesh")
	TArray<FName> UniqueMaterialSlotNames;

	UPROPERTY(VisibleAnywhere, Category = "Packed Mesh")
	FBox LocalBounds = FBox(ForceInit);

	UPROPERTY()
	FPackedMeshBuildSettings BuildSettings;

	/** Regenerated on every build. */
	UPROPERTY()
	FGuid BuildId;

	/**
	 * Hash of the builder inputs (instances, part mesh paths, settings), so producers can skip a rebuild when their input did not
	 * change. A part mesh edited in place leaves it unchanged; FindStaleBatches reports those batches.
	 */
	UPROPERTY()
	uint64 SourceHash = 0;

#if WITH_EDITORONLY_DATA
	/**
	 * Owning entity for entity-owned standalone packed meshes (produced by SceneGraphMapConverter or PCG).
	 * Empty for standalone reusable packed meshes; when set, Verse asset reflection skips this asset.
	 */
	UPROPERTY(VisibleAnywhere, DuplicateTransient, Category = "Packed Mesh")
	FSoftObjectPath OwnerEntity;

	bool IsEntityOwned() const { return OwnerEntity.IsValid(); }
#endif // WITH_EDITORONLY_DATA

	UE_API int32 GetNumInstances() const;
	UE_API int32 GetUniqueMaterialSlotIndex(FName SlotName) const;

#if WITH_EDITOR
	/**
	 * Batches with a live, compiled mesh whose digest no longer matches the one recorded at bake time. Resets
	 * OutBatchIndices before appending. A batch whose mesh is missing, still compiling, or baked before digests existed
	 * is not reported here; call PrepareBatchesForValidation first to finish compiling and to learn about missing meshes.
	 */
	UE_API void FindStaleBatches(TArray<int32>& OutBatchIndices) const;

	/** Digest of Mesh as it is now. Returns false while the mesh is compiling, when its render data is not final. */
	static UE_API bool ComputeSourceDigest(const UStaticMesh& Mesh, FPackedMeshSourceDigest& OutDigest);

	/**
	 * Finishes compiling every batch's part mesh at once, so a validation pass and the digest comparison that follows it
	 * read the finished build instead of racing it. Resets OutMissingMeshBatchIndices then fills it with the indices of
	 * batches whose part mesh is null. IsDataValid calls it so its report covers the finished build.
	 */
	UE_API void PrepareBatchesForValidation(TArray<int32>& OutMissingMeshBatchIndices) const;

	/**
	 * Broadcast whenever the content of this packed mesh changes in place, keeping its identity: by
	 * FPackedMeshBuilder::RefreshFromParts once it has repaired the batches and unique materials from a successful
	 * re-bake, by FPackedMeshBuilder::RebuildInPlace once it has replaced every batch with a new bake, and by PostEditUndo
	 * whenever an undo or redo restores the packed mesh, since a transaction swaps the data back without going through the
	 * builder, and by PostEditChangeProperty when a redirect (a force delete or a consolidation) repointed batches at other
	 * part meshes, or at none, without touching the rest of the bake. A refresh or a redirect keeps BuildId; a rebuild,
	 * or an undo or redo across one, changes it, so a subscriber holding state per batch or per instance can tell a
	 * refresh it can patch from new batches it has to recreate that state for. The second parameter is the unique
	 * material slot names as they were just before the change, index-parallel with the UniqueMaterials of that moment,
	 * so a subscriber can remap a position-indexed cache from the old unique index to the new one by the material's
	 * stable slot name instead of by position.
	 */
	DECLARE_MULTICAST_DELEGATE_TwoParams(FOnRefreshed, UPackedMesh&, TConstArrayView<FName>);
	FOnRefreshed& GetOnRefreshedDelegate() { return OnRefreshedDelegate; }

private:
	FOnRefreshed OnRefreshedDelegate;

	/** UniqueMaterialSlotNames as they stood before the undo or redo being applied; set by PreEditUndo, consumed by PostEditUndo. */
	TOptional<TArray<FName>> UniqueMaterialSlotNamesBeforeUndo;

public:
#endif // WITH_EDITOR

	//~ Begin UObject interface
	UE_API virtual void PostInitProperties() override;
	UE_API virtual void Serialize(FArchive& Ar) override;
	UE_API virtual void PostLoad() override;
	UE_API virtual void PostDuplicate(bool bDuplicateForPIE) override;
	UE_API virtual void ExportCustomProperties(FOutputDevice& Out, uint32 Indent) override;
	UE_API virtual void ImportCustomProperties(const TCHAR* SourceText, FFeedbackContext* Warn) override;
	UE_API virtual void GetAssetRegistryTags(FAssetRegistryTagsContext Context) const override;
	UE_API virtual void GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize) override;
#if WITH_EDITOR
	UE_API virtual EDataValidationResult IsDataValid(FDataValidationContext& Context) const override;
	UE_API virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
	UE_API virtual void PreEditUndo() override;
	UE_API virtual void PostEditUndo() override;

	/**
	 * Cleans up an entity-owned standalone asset (such as a UPackedMesh) when its owning entity or PCG resource
	 * is destroyed in the editor. Saved on-disk assets have RF_Public | RF_Standalone cleared inside a transactional
	 * FSwapChange and their package marked dirty so FileHelpers deletes the .uasset on Save while Ctrl+Z / Ctrl+Y
	 * remain intact. Unsaved or transient assets are discarded immediately in memory.
	 */
	static UE_API void DeferDeleteEntityOwnedAsset(UObject& Asset, TConstArrayView<const UObject*> IgnoredReferencers = {});
#endif // WITH_EDITOR
	//~ End UObject interface

	static UE_API const FName NumBatchesTagName;
	static UE_API const FName NumInstancesTagName;
	static UE_API const FName UniqueMaterialsTagName;
	static UE_API const FName OwnerEntityTagName;

	/**
	 * Writes the UniqueMaterials tag value from (slot name, material path) pairs: "Slot=/Path.Asset;Slot_1=/Path.Asset".
	 * ';', '=' and '\' inside a name or path are escaped with a backslash so any text round-trips through DecodeUniqueMaterialsTag.
	 */
	static UE_API FString EncodeUniqueMaterialsTag(TConstArrayView<TPair<FName, FString>> Slots);

	/**
	 * Reads a UniqueMaterials tag value back into (slot name, material path) pairs, in order. Entries without a name or
	 * a path are skipped. Tags written before escaping existed contain no backslashes and decode as they always did.
	 */
	static UE_API void DecodeUniqueMaterialsTag(const FString& TagValue, TArray<TPair<FName, FString>>& OutSlots);

	/**
	 * True when a slot name would collide with a member that every mesh_component subclass already has in Verse
	 * (Mesh, Visible, Collidable, Enable...), so a material field of that name cannot be generated. Case sensitive, like Verse.
	 */
	static UE_API bool IsReservedSlotName(FName SlotName);

	/**
	 * Turns arbitrary text into a Verse identifier usable as a material slot name: characters outside [A-Za-z0-9_]
	 * become '_', a leading digit or an empty result gets a "Material_" prefix, and a reserved name gets a "_Material" suffix.
	 */
	static UE_API FString SanitizeSlotName(const FString& Name);

private:
	/** Rebuilds each batch descriptor's transient collision response container from its serialized array. */
	UE_API void FixupBatchDescriptors();
};

namespace UE::SceneGraph::PackedMesh
{
	/** Render proxies are never created on a dedicated server; physics bodies are created on every net mode. */
	UE_API bool ShouldCreateRenderStates(ENetMode NetMode);
}

#undef UE_API
