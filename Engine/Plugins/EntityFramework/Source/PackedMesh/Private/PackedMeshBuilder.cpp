// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PackedMeshBuilder.h"

#include "Algo/Sort.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Hash/xxhash.h"
#include "InstanceData/InstanceDataHelpers.h"
#include "Materials/MaterialInterface.h"
#include "MeshEntityComponent.h"
#include "Misc/Char.h"
#include "Misc/PackageName.h"
#include "PackedMeshEffectiveDescriptor.h"
#include "PackedMeshLog.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Rendering/RenderingSpatialHash.h"
#include "StaticMeshCompiler.h"
#include "Templates/Function.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "VT/RuntimeVirtualTexture.h"

namespace UE::PackedMeshBuilder::Private
{
	/**
	 * The descriptor as stored on a batch: soft asset references reset so equality and hashing depend only on the properties,
	 * and the fields a component-less static batch ignores reset to their defaults, so they neither split instances onto
	 * separate batches nor leave a component class behind as a dependency of the saved asset.
	 */
	static void MakeBatchDescriptor(const FSoftISMComponentDescriptor& Source, FSoftISMComponentDescriptor& OutBatchDescriptor)
	{
		static const FSoftISMComponentDescriptor Defaults;

		OutBatchDescriptor = Source;
		OutBatchDescriptor.StaticMesh = nullptr;
		OutBatchDescriptor.OverrideMaterials.Empty();
		OutBatchDescriptor.OverlayMaterial = nullptr;
		OutBatchDescriptor.RuntimeVirtualTextures.Empty();
		OutBatchDescriptor.ComponentClass = Defaults.ComponentClass;
		OutBatchDescriptor.Mobility = Defaults.Mobility;
		OutBatchDescriptor.bSelectable = Defaults.bSelectable;
		OutBatchDescriptor.bHasPerInstanceHitProxies = Defaults.bHasPerInstanceHitProxies;
		OutBatchDescriptor.LightmapType = Defaults.LightmapType;
		OutBatchDescriptor.bOverrideLightMapRes = Defaults.bOverrideLightMapRes;
		OutBatchDescriptor.OverriddenLightMapRes = Defaults.OverriddenLightMapRes;
		OutBatchDescriptor.ComputeHash();
	}

	/**
	 * Every FPackedMeshBuildInput must keep at least DescriptorTable's default entry at index 0: an empty table
	 * makes ResolveDescriptorIndex's own fallback invalid, so every public entry point that reads DescriptorTable
	 * validates through here first, rather than each checking it separately and risking one falling out of sync.
	 */
	static void ValidateDescriptorTable(const FPackedMeshBuildInput& Input)
	{
		check(!Input.DescriptorTable.IsEmpty());
	}

	/**
	 * Instance.DescriptorIndex, bounds-checked: an out-of-range index would be a producer bug, and falls back to
	 * DescriptorTable's index 0 rather than crashing the bake.
	 */
	static int32 ResolveDescriptorIndex(const FPackedMeshBuildInput& Input, const FPackedMeshBuildInput::FInstance& Instance)
	{
		return Input.DescriptorTable.IsValidIndex(Instance.DescriptorIndex) ? Instance.DescriptorIndex : 0;
	}

	/**
	 * Logs once per build rather than once per offending instance: a producer bug that mis-indexes typically hits
	 * many instances at once (e.g. it reused an index from a different FPackedMeshBuildInput), so a single
	 * summary is more useful than a flood of identical warnings.
	 */
	static void WarnOnInvalidDescriptorIndices(const FPackedMeshBuildInput& Input)
	{
		int32 NumInvalid = 0;
		for (const FPackedMeshBuildInput::FInstance& Instance : Input.Instances)
		{
			if (!Input.DescriptorTable.IsValidIndex(Instance.DescriptorIndex))
			{
				++NumInvalid;
			}
		}
		if (NumInvalid > 0)
		{
			UE_LOGF(LogPackedMesh, Warning, "FPackedMeshBuilder: %d instance(s) reference an out-of-range DescriptorIndex; falling back to DescriptorTable[0] for each", NumInvalid);
		}
	}

	/** Everything that must match for two instances to share a batch, the Packed Level Actor clustering rule plus mesh and materials. */
	struct FBatchKey
	{
		UStaticMesh* Mesh = nullptr;
		TArray<UMaterialInterface*> ExplicitMaterials;
		FSoftISMComponentDescriptor Descriptor;
		UMaterialInterface* OverlayMaterial = nullptr;
		TArray<URuntimeVirtualTexture*> RuntimeVirtualTextures;
		int32 NumCustomDataFloats = 0;

		bool operator==(const FBatchKey& Other) const
		{
			return Mesh == Other.Mesh
				&& ExplicitMaterials == Other.ExplicitMaterials
				&& Descriptor == Other.Descriptor
				&& OverlayMaterial == Other.OverlayMaterial
				&& RuntimeVirtualTextures == Other.RuntimeVirtualTextures
				&& NumCustomDataFloats == Other.NumCustomDataFloats;
		}

		friend uint32 GetTypeHash(const FBatchKey& Key)
		{
			uint32 Hash = GetTypeHash(Key.Mesh);
			for (UMaterialInterface* Material : Key.ExplicitMaterials)
			{
				Hash = HashCombineFast(Hash, GetTypeHash(Material));
			}
			Hash = HashCombineFast(Hash, GetTypeHash(Key.Descriptor));
			Hash = HashCombineFast(Hash, GetTypeHash(Key.OverlayMaterial));
			for (URuntimeVirtualTexture* RuntimeVirtualTexture : Key.RuntimeVirtualTextures)
			{
				Hash = HashCombineFast(Hash, GetTypeHash(RuntimeVirtualTexture));
			}
			Hash = HashCombineFast(Hash, GetTypeHash(Key.NumCustomDataFloats));
			return Hash;
		}
	};

	struct FBucket
	{
		FBatchKey Key;
		TArray<FTransform> Transforms;
		TArray<float> CustomData;
	};

	/**
	 * One entry per material slot of the instance's mesh: the explicit override, or null for a slot that keeps the
	 * mesh default. An override equal to the mesh's own default for that slot resolves to the same material either
	 * way, so it is treated as no override: the instance merges with the default instances and keeps following the
	 * live default afterwards.
	 */
	static void CollectExplicitMaterials(const FPackedMeshBuildInput::FInstance& Instance, TArray<UMaterialInterface*>& OutMaterials)
	{
		const int32 NumSlots = Instance.Mesh->GetStaticMaterials().Num();
		OutMaterials.Reset(NumSlots);
		for (int32 SlotIndex = 0; SlotIndex < NumSlots; ++SlotIndex)
		{
			UMaterialInterface* Override = Instance.MaterialOverrides.IsValidIndex(SlotIndex) ? Instance.MaterialOverrides[SlotIndex].Get() : nullptr;
			OutMaterials.Add(Override != Instance.Mesh->GetMaterial(SlotIndex) ? Override : nullptr);
		}
	}

	/** True when a save would not write Object: it, or something it lives in, is transient. */
	static bool IsTransientInOuterChain(const UObject& Object)
	{
		for (const UObject* Current = &Object; Current != nullptr; Current = Current->GetOuter())
		{
			if (Current->HasAnyFlags(RF_Transient))
			{
				return true;
			}
		}
		return false;
	}

	/** True when nothing will save a packed mesh built under Outer. */
	static bool IsNeverSaved(const UObject& Outer)
	{
#if WITH_EDITOR
		if (IsTransientInOuterChain(Outer))
		{
			return true;
		}
		const UWorld* World = Outer.GetWorld();
		if (World == nullptr)
		{
			if (const UPackage* Package = Cast<UPackage>(&Outer))
			{
				World = UWorld::FindWorldInPackage(const_cast<UPackage*>(Package));
			}
		}
		return World != nullptr && World->IsGameWorld();
#else
		return true;
#endif // WITH_EDITOR
	}

	/**
	 * GetPathNameSafe(Object) for every mesh, material, overlay and runtime virtual texture any of Buckets' keys
	 * references, computed once per distinct object. KeyLess is called O(B log B) times sorting B batches, and
	 * without this it would rebuild the same handful of paths on every one of those comparisons.
	 */
	static void BuildBatchKeyPathNameCache(TConstArrayView<FBucket*> Buckets, TMap<const UObject*, FString>& OutPathNameCache)
	{
		auto CacheObject = [&OutPathNameCache](const UObject* Object)
		{
			if (!OutPathNameCache.Contains(Object))
			{
				OutPathNameCache.Add(Object, GetPathNameSafe(Object));
			}
		};
		for (const FBucket* Bucket : Buckets)
		{
			CacheObject(Bucket->Key.Mesh);
			for (const UMaterialInterface* Material : Bucket->Key.ExplicitMaterials)
			{
				CacheObject(Material);
			}
			CacheObject(Bucket->Key.OverlayMaterial);
			for (const URuntimeVirtualTexture* RuntimeVirtualTexture : Bucket->Key.RuntimeVirtualTextures)
			{
				CacheObject(RuntimeVirtualTexture);
			}
		}
	}

	/**
	 * Mesh path, then material paths, then flags, then stride. Stable across processes because only asset paths
	 * participate. PathNameCache must already hold every object A and B can reference, filled by
	 * BuildBatchKeyPathNameCache before the sort that calls this runs.
	 */
	static bool KeyLess(const FBatchKey& A, const FBatchKey& B, const TMap<const UObject*, FString>& PathNameCache)
	{
		const FString& MeshA = PathNameCache.FindChecked(A.Mesh);
		const FString& MeshB = PathNameCache.FindChecked(B.Mesh);
		if (MeshA != MeshB)
		{
			return MeshA < MeshB;
		}
		const int32 NumMaterials = FMath::Min(A.ExplicitMaterials.Num(), B.ExplicitMaterials.Num());
		for (int32 Index = 0; Index < NumMaterials; ++Index)
		{
			const FString& PathA = PathNameCache.FindChecked(A.ExplicitMaterials[Index]);
			const FString& PathB = PathNameCache.FindChecked(B.ExplicitMaterials[Index]);
			if (PathA != PathB)
			{
				return PathA < PathB;
			}
		}
		if (A.ExplicitMaterials.Num() != B.ExplicitMaterials.Num())
		{
			return A.ExplicitMaterials.Num() < B.ExplicitMaterials.Num();
		}
		const FString& OverlayA = PathNameCache.FindChecked(A.OverlayMaterial);
		const FString& OverlayB = PathNameCache.FindChecked(B.OverlayMaterial);
		if (OverlayA != OverlayB)
		{
			return OverlayA < OverlayB;
		}
		const int32 NumRuntimeVirtualTextures = FMath::Min(A.RuntimeVirtualTextures.Num(), B.RuntimeVirtualTextures.Num());
		for (int32 Index = 0; Index < NumRuntimeVirtualTextures; ++Index)
		{
			const FString& PathA = PathNameCache.FindChecked(A.RuntimeVirtualTextures[Index]);
			const FString& PathB = PathNameCache.FindChecked(B.RuntimeVirtualTextures[Index]);
			if (PathA != PathB)
			{
				return PathA < PathB;
			}
		}
		if (A.RuntimeVirtualTextures.Num() != B.RuntimeVirtualTextures.Num())
		{
			return A.RuntimeVirtualTextures.Num() < B.RuntimeVirtualTextures.Num();
		}
		// The descriptor hash is a deterministic CRC of its fields, so it orders batches identically across runs.
		if (A.Descriptor.Hash != B.Descriptor.Hash)
		{
			return A.Descriptor.Hash < B.Descriptor.Hash;
		}
		return A.NumCustomDataFloats < B.NumCustomDataFloats;
	}

	/** Sorts Materials by asset path, computing each material's GetPathName() once instead of on every comparison Algo::Sort makes. */
	static void SortUniqueMaterialsByPath(TArray<UMaterialInterface*>& Materials)
	{
		TMap<const UObject*, FString> PathNameCache;
		PathNameCache.Reserve(Materials.Num());
		for (const UMaterialInterface* Material : Materials)
		{
			PathNameCache.Add(Material, Material->GetPathName());
		}
		Algo::Sort(Materials, [&PathNameCache](const UMaterialInterface* A, const UMaterialInterface* B)
		{
			return PathNameCache.FindChecked(A) < PathNameCache.FindChecked(B);
		});
	}

	static bool RoundTripsWithinEpsilons(const FTransform& Original, const FPackedMeshBuildSettings& Settings)
	{
		const FTransform3f Compressed(Original);
		const bool bPositionOk = Original.GetLocation().Equals(FVector(Compressed.GetTranslation()), Settings.PositionEpsilon);
		const bool bRotationOk = Original.GetRotation().Equals(FQuat(Compressed.GetRotation()), Settings.RotationEpsilon);
		const bool bScaleOk = Original.GetScale3D().Equals(FVector(Compressed.GetScale3D()), Settings.ScaleEpsilon);
		return bPositionOk && bRotationOk && bScaleOk;
	}

	static FName MakeUniqueSlotName(const UMaterialInterface* Material, TSet<FName>& UsedNames)
	{
		// The slot name becomes a Verse material field, so asset names that are not identifiers or that collide with a
		// mesh_component member are rewritten rather than silently dropped from the reflected class.
		const FString BaseName = UPackedMesh::SanitizeSlotName(Material != nullptr ? Material->GetName() : FString(TEXT("Material")));
		FName Candidate(*BaseName);
		int32 Suffix = 1;
		while (UsedNames.Contains(Candidate))
		{
			Candidate = FName(*FString::Printf(TEXT("%s_%d"), *BaseName, Suffix));
			++Suffix;
		}
		UsedNames.Add(Candidate);
		return Candidate;
	}

	/**
	 * Assigns each material in UniqueMaterials its Verse slot name: a material already present in the old unique
	 * table keeps the name it had, so a same-named material added or removed elsewhere in the list cannot shift the
	 * `_N` suffixes and move a name-based override onto a different material. Only materials new to the table get a
	 * freshly generated name, and every name from before the refresh is reserved first, not just the ones that
	 * survived: the delegate broadcast that follows this call still carries the pre-refresh names, so a name freed by
	 * a removed material could otherwise be handed to an unrelated new material in the same refresh and inherit the
	 * removed material's override through the downstream name-based remap. A freed name becomes available again on a
	 * later refresh, once it no longer appears in that refresh's own old name list.
	 * One consequence: because a surviving material keeps whichever name it most recently held rather than the name a
	 * canonical fresh pass would assign, the same final material set can end up with different slot names depending
	 * on refresh history, unlike Build(). This trade-off is intentional: these names are also the Verse-visible
	 * material fields on the packed mesh, so keeping a live override attached to the right material across a refresh
	 * matters more than canonical ordering.
	 */
	static void AssignSlotNames(const TArray<UMaterialInterface*>& UniqueMaterials, const TArray<TObjectPtr<UMaterialInterface>>& OldUniqueMaterials, const TArray<FName>& OldUniqueMaterialSlotNames, TArray<FName>& OutSlotNames)
	{
		TMap<const UMaterialInterface*, FName> OldSlotNameByMaterial;
		OldSlotNameByMaterial.Reserve(OldUniqueMaterials.Num());
		const int32 NumOldEntries = FMath::Min(OldUniqueMaterials.Num(), OldUniqueMaterialSlotNames.Num());
		for (int32 Index = 0; Index < NumOldEntries; ++Index)
		{
			if (OldUniqueMaterials[Index] != nullptr)
			{
				OldSlotNameByMaterial.Add(OldUniqueMaterials[Index].Get(), OldUniqueMaterialSlotNames[Index]);
			}
		}

		OutSlotNames.Init(NAME_None, UniqueMaterials.Num());
		for (int32 Index = 0; Index < UniqueMaterials.Num(); ++Index)
		{
			if (const FName* OldSlotName = OldSlotNameByMaterial.Find(UniqueMaterials[Index]))
			{
				OutSlotNames[Index] = *OldSlotName;
			}
		}
		// Every pre-refresh name is reserved, including ones freed by a removed material: the broadcast below still
		// carries OldUniqueMaterialSlotNames, so a freed name is still resolvable to the removed material's slot for
		// this one refresh and must not be handed to an unrelated new material.
		TSet<FName> UsedSlotNames(OldUniqueMaterialSlotNames);
		for (int32 Index = 0; Index < UniqueMaterials.Num(); ++Index)
		{
			if (OutSlotNames[Index].IsNone())
			{
				OutSlotNames[Index] = MakeUniqueSlotName(UniqueMaterials[Index], UsedSlotNames);
			}
		}
	}

	/**
	 * Blocks until every distinct mesh in Meshes has finished its async build. Bounds and digests are derived from
	 * the parts, so every part has to be fully built before anything reads it; a mesh still compiling would hand out
	 * render data and bounds that its own build is about to replace.
	 */
	static void FinishCompilingMeshes(const TArray<UStaticMesh*>& Meshes)
	{
		// Meshes only build asynchronously in the editor; a cooked mesh is ready once loaded.
#if WITH_EDITOR
		TArray<UStaticMesh*> CompilingMeshes;
		for (UStaticMesh* Mesh : Meshes)
		{
			if (Mesh != nullptr && Mesh->IsCompiling())
			{
				CompilingMeshes.AddUnique(Mesh);
			}
		}
		if (!CompilingMeshes.IsEmpty())
		{
			FStaticMeshCompilingManager::Get().FinishCompilation(CompilingMeshes);
		}
#endif // WITH_EDITOR
	}

	template<typename T>
	static void HashPod(FXxHash64Builder& Builder, const T& Value)
	{
		Builder.Update(&Value, sizeof(T));
	}

	static void HashString(FXxHash64Builder& Builder, const FString& Value)
	{
		Builder.Update(*Value, Value.Len() * sizeof(TCHAR));
	}

	/**
	 * Derived from the batch's own content rather than its position in the sorted batch list, so adding or removing
	 * an unrelated mesh elsewhere in the input cannot change the seed a batch already baked with.
	 */
	static int32 DeriveBatchSeed(int32 BaseSeed, const FBatchKey& Key)
	{
		FXxHash64Builder Builder;
		HashString(Builder, Key.Mesh->GetPathName());
		for (const UMaterialInterface* Material : Key.ExplicitMaterials)
		{
			HashString(Builder, GetPathNameSafe(Material));
		}
		HashPod(Builder, Key.Descriptor.Hash);
		HashString(Builder, GetPathNameSafe(Key.OverlayMaterial));
		for (const URuntimeVirtualTexture* RuntimeVirtualTexture : Key.RuntimeVirtualTextures)
		{
			HashString(Builder, GetPathNameSafe(RuntimeVirtualTexture));
		}
		HashPod(Builder, Key.NumCustomDataFloats);
		const uint64 ContentHash = Builder.Finalize().Hash;
		return static_cast<int32>(HashCombineFast(GetTypeHash(BaseSeed), GetTypeHash(ContentHash)));
	}

	/**
	 * The runtime never reads the spatial hash baked here, only the resulting instance order, and that order only
	 * needs to be deterministic and spatially coherent for render cache locality: it does not need to track whatever
	 * r.SceneCulling.MinCellSize happens to be live at build time. Pinning it to a fixed cell size keeps identical
	 * input baking to identical output regardless of that cvar. Matches the cvar's own shipped default so the cell
	 * size used here is the same one most projects already build with.
	 */
	static constexpr float PinnedSpatialHashMinCellSize = 4096.0f;

	/**
	 * Reproduces the ordering FInstanceDataHelpers::BuildSpatialHashData/FSpatialHashSortBuilder compute for the live
	 * renderer spatial hash, but entirely locally: that builder reads r.SceneCulling.MinCellSize and FSpatialHashSortBuilder
	 * itself lives in an Engine-private header the plugin cannot include, so neither is usable here without either
	 * depending on the live cvar or reaching into engine-private code. Sorting locally with the same public
	 * RenderingSpatialHash primitives at PinnedSpatialHashMinCellSize keeps this independent of both, and only builds
	 * the reorder table: the compressed per-cell bounds BuildSpatialHashData also computes are never read by a batch.
	 */
	static TArray<int32> BuildLocalSpatialSortReorderTable(int32 NumInstances, TFunctionRef<FSphere(int32)> GetWorldSpaceInstanceSphere)
	{
		struct FSortedInstance
		{
			RenderingSpatialHash::FLocation64 Location;
			int32 InstanceIndex = 0;
		};

		const int32 FirstLevel = RenderingSpatialHash::CalcLevel(PinnedSpatialHashMinCellSize - 1.0);

		TArray<FSortedInstance> SortedInstances;
		SortedInstances.SetNumUninitialized(NumInstances);
		for (int32 InstanceIndex = 0; InstanceIndex < NumInstances; ++InstanceIndex)
		{
			const FSphere InstanceSphere = GetWorldSpaceInstanceSphere(InstanceIndex);
			SortedInstances[InstanceIndex].Location = RenderingSpatialHash::CalcLevelAndLocationClamped(InstanceSphere.Center, InstanceSphere.W, FirstLevel);
			SortedInstances[InstanceIndex].InstanceIndex = InstanceIndex;
		}

		// Same ordering keys as FSpatialHashSortBuilder: level, then coordinate, then original index as the final
		// tiebreaker, so instances already at the same cell keep a stable, deterministic relative order.
		Algo::Sort(SortedInstances, [](const FSortedInstance& A, const FSortedInstance& B)
		{
			if (A.Location.Level != B.Location.Level)
			{
				return A.Location.Level < B.Location.Level;
			}
			if (A.Location.Coord.X != B.Location.Coord.X)
			{
				return A.Location.Coord.X < B.Location.Coord.X;
			}
			if (A.Location.Coord.Y != B.Location.Coord.Y)
			{
				return A.Location.Coord.Y < B.Location.Coord.Y;
			}
			if (A.Location.Coord.Z != B.Location.Coord.Z)
			{
				return A.Location.Coord.Z < B.Location.Coord.Z;
			}
			return A.InstanceIndex < B.InstanceIndex;
		});

		bool bIsIdentityIndexMap = true;
		TArray<int32> ReorderTable;
		ReorderTable.SetNumUninitialized(NumInstances);
		for (int32 Index = 0; Index < NumInstances; ++Index)
		{
			ReorderTable[Index] = SortedInstances[Index].InstanceIndex;
			bIsIdentityIndexMap &= (Index == SortedInstances[Index].InstanceIndex);
		}
		// Don't store a 1:1 mapping, matching FInstanceDataHelpers::BuildSpatialHashData's own convention: an empty
		// table tells the caller below that no reordering is needed.
		if (bIsIdentityIndexMap)
		{
			ReorderTable.Reset();
		}
		return ReorderTable;
	}
}

#if WITH_EDITOR
bool FPackedMeshBuilder::RefreshFromParts(UPackedMesh& PackedMesh)
{
	using namespace UE::PackedMeshBuilder::Private;

	// The refresh reads the parts as they are now, so like a bake it waits for any part still compiling, before
	// anything below reads a mesh.
	TArray<UStaticMesh*> BatchMeshes;
	BatchMeshes.Reserve(PackedMesh.Batches.Num());
	for (const FPackedMeshBatch& Batch : PackedMesh.Batches)
	{
		BatchMeshes.Add(Batch.Mesh);
	}
	FinishCompilingMeshes(BatchMeshes);

	// Pass 1: carry every explicit override onto the slot of the same name on the live mesh, merging one that now
	// equals the live default, and collect the unique material set (explicit overrides plus live defaults) the same
	// way a bake does. A batch whose mesh is missing cannot be resolved against anything live, so it keeps whatever
	// materials its old table already pointed at: they stay in the unique set and the batch resolves them again once
	// its mesh is restored.
	const TArray<TObjectPtr<UMaterialInterface>> OldUniqueMaterials = PackedMesh.UniqueMaterials;
	const TArray<FName> OldUniqueMaterialSlotNames = PackedMesh.UniqueMaterialSlotNames;
	TArray<TArray<UMaterialInterface*>> ExplicitPerBatch;
	ExplicitPerBatch.SetNum(PackedMesh.Batches.Num());
	TSet<UMaterialInterface*> UniqueMaterialSet;
	bool bAnyMesh = false;
	for (int32 BatchIndex = 0; BatchIndex < PackedMesh.Batches.Num(); ++BatchIndex)
	{
		const FPackedMeshBatch& Batch = PackedMesh.Batches[BatchIndex];
		if (Batch.Mesh == nullptr)
		{
			for (const int32 UniqueIndex : Batch.MaterialSlotToUniqueMaterial)
			{
				UMaterialInterface* Material = OldUniqueMaterials.IsValidIndex(UniqueIndex) ? OldUniqueMaterials[UniqueIndex].Get() : nullptr;
				if (Material != nullptr)
				{
					UniqueMaterialSet.Add(Material);
				}
			}
			continue;
		}
		bAnyMesh = true;

		const int32 NumSlots = Batch.Mesh->GetStaticMaterials().Num();
		TArray<UMaterialInterface*>& Explicit = ExplicitPerBatch[BatchIndex];
		Explicit.SetNumZeroed(NumSlots);
		for (int32 SlotIndex = 0; SlotIndex < NumSlots; ++SlotIndex)
		{
			const int32 UniqueIndex = Batch.ResolveUniqueMaterial(*Batch.Mesh, SlotIndex);
			UMaterialInterface* ExplicitOverride = OldUniqueMaterials.IsValidIndex(UniqueIndex) ? OldUniqueMaterials[UniqueIndex].Get() : nullptr;
			UMaterialInterface* LiveDefault = Batch.Mesh->GetMaterial(SlotIndex);
			Explicit[SlotIndex] = ExplicitOverride != LiveDefault ? ExplicitOverride : nullptr;
			UMaterialInterface* Resolved = Explicit[SlotIndex] != nullptr ? Explicit[SlotIndex] : LiveDefault;
			if (Resolved != nullptr)
			{
				UniqueMaterialSet.Add(Resolved);
			}
		}
	}
	if (!bAnyMesh)
	{
		return false;
	}

	TArray<UMaterialInterface*> UniqueMaterials = UniqueMaterialSet.Array();
	SortUniqueMaterialsByPath(UniqueMaterials);

	// Modify only records the pre-refresh state in an enclosing transaction when the flag is set, and the flag is saved with
	// the asset, so a packed mesh created without it would otherwise never become undoable.
	PackedMesh.SetFlags(RF_Transactional);
	PackedMesh.Modify();
	TArray<FName> NewSlotNames;
	AssignSlotNames(UniqueMaterials, OldUniqueMaterials, OldUniqueMaterialSlotNames, NewSlotNames);
	PackedMesh.UniqueMaterials.Reset();
	PackedMesh.UniqueMaterialSlotNames.Reset();
	for (int32 Index = 0; Index < UniqueMaterials.Num(); ++Index)
	{
		PackedMesh.UniqueMaterials.Add(UniqueMaterials[Index]);
		PackedMesh.UniqueMaterialSlotNames.Add(NewSlotNames[Index]);
	}

	// UniqueMaterialSlotNames are the Verse material fields on mesh_component, so a producer changing the mesh's
	// material slots between bakes adds or removes fields the same way editing the packed mesh's blueprint would.
	{
		const TSet<FName> OldSlotNameSet(OldUniqueMaterialSlotNames);
		const TSet<FName> NewSlotNameSet(PackedMesh.UniqueMaterialSlotNames);
		const TArray<FName> AddedSlotNames = NewSlotNameSet.Difference(OldSlotNameSet).Array();
		const TArray<FName> RemovedSlotNames = OldSlotNameSet.Difference(NewSlotNameSet).Array();
		if (!AddedSlotNames.IsEmpty() || !RemovedSlotNames.IsEmpty())
		{
			auto NameToString = [](FName Name)
			{
				return Name.ToString();
			};
			const FString AddedSlotNamesJoined = FString::JoinBy(AddedSlotNames, TEXT(", "), NameToString);
			const FString RemovedSlotNamesJoined = FString::JoinBy(RemovedSlotNames, TEXT(", "), NameToString);
			const FString PackedMeshPathName = PackedMesh.GetPathName();
			UE_LOGF(LogPackedMesh, Log, "Packed mesh '%ls': refresh from parts added Verse material fields [%ls] and removed [%ls]", *PackedMeshPathName, *AddedSlotNamesJoined, *RemovedSlotNamesJoined);
		}
	}

	// Pass 2: rewrite each batch's table against the live slots and recompute what else the mesh decides. A batch
	// whose mesh is still missing keeps its slot count and slot names untouched; only its unique-material indices
	// are remapped onto the rebuilt list, so its explicit overrides still resolve once the mesh comes back.
	PackedMesh.LocalBounds = FBox(ForceInit);
	for (int32 BatchIndex = 0; BatchIndex < PackedMesh.Batches.Num(); ++BatchIndex)
	{
		FPackedMeshBatch& Batch = PackedMesh.Batches[BatchIndex];
		if (Batch.Mesh != nullptr)
		{
			const TArray<FStaticMaterial>& StaticMaterials = Batch.Mesh->GetStaticMaterials();
			const TArray<UMaterialInterface*>& Explicit = ExplicitPerBatch[BatchIndex];
			Batch.MaterialSlotToUniqueMaterial.Reset(StaticMaterials.Num());
			Batch.MaterialSlotNames.Reset(StaticMaterials.Num());
			for (int32 SlotIndex = 0; SlotIndex < StaticMaterials.Num(); ++SlotIndex)
			{
				Batch.MaterialSlotToUniqueMaterial.Add(Explicit[SlotIndex] != nullptr ? UniqueMaterials.IndexOfByKey(Explicit[SlotIndex]) : INDEX_NONE);
				Batch.MaterialSlotNames.Add(StaticMaterials[SlotIndex].MaterialSlotName);
			}

			const FBox MeshBox = Batch.Mesh->GetBounds().GetBox();
			Batch.LocalBounds = FBox(ForceInit);
			for (int32 InstanceIndex = 0; InstanceIndex < Batch.GetNumInstances(); ++InstanceIndex)
			{
				Batch.LocalBounds += MeshBox.TransformBy(Batch.GetInstanceTransform(InstanceIndex));
			}
#if WITH_EDITORONLY_DATA
			if (!UPackedMesh::ComputeSourceDigest(*Batch.Mesh, Batch.SourceDigest))
			{
				UE_LOGF(LogPackedMesh, Warning, "Packed mesh '%ls': no source digest recorded for '%ls', which is still compiling after the refresh waited for it; staleness of that batch cannot be detected", *PackedMesh.GetPathName(), *Batch.Mesh->GetPathName());
			}
#endif
		}
		else
		{
			for (int32& UniqueIndex : Batch.MaterialSlotToUniqueMaterial)
			{
				UMaterialInterface* Material = OldUniqueMaterials.IsValidIndex(UniqueIndex) ? OldUniqueMaterials[UniqueIndex].Get() : nullptr;
				UniqueIndex = Material != nullptr ? UniqueMaterials.IndexOfByKey(Material) : INDEX_NONE;
			}
		}
		PackedMesh.LocalBounds += Batch.LocalBounds;
	}

	PackedMesh.MarkPackageDirty();
	PackedMesh.GetOnRefreshedDelegate().Broadcast(PackedMesh, OldUniqueMaterialSlotNames);
	PackedMesh.PostEditChange();
	return true;
}
#endif // WITH_EDITOR

namespace UE::PackedMeshBuilder::Private
{
	/**
	 * Shared by the public ComputeSourceHash and Build, which both need every instance's batch descriptor reduced to
	 * one hash: the caller has already paid for FSoftISMComponentDescriptor's own ComputeHash() once per instance
	 * building its bucket key or its standalone descriptor hash, so this does not pay for it again.
	 */
	static uint64 ComputeSourceHashFromDescriptorHashes(const FPackedMeshBuildInput& Input, TConstArrayView<uint32> DescriptorHashes)
	{
		check(DescriptorHashes.Num() == Input.Instances.Num());

		FXxHash64Builder Builder;
		HashPod(Builder, Input.Settings.PositionEpsilon);
		HashPod(Builder, Input.Settings.RotationEpsilon);
		HashPod(Builder, Input.Settings.ScaleEpsilon);
		HashPod(Builder, Input.Settings.bSortForLocality);
		HashPod(Builder, Input.Settings.RandomSeed);
		// MaxRecommendedExtent only controls a post-build warning; it never changes what gets baked, so it stays out
		// of the hash that decides whether an existing bake is stale.
		HashPod(Builder, Input.Instances.Num());

		for (int32 Index = 0; Index < Input.Instances.Num(); ++Index)
		{
			const FPackedMeshBuildInput::FInstance& Instance = Input.Instances[Index];
			HashString(Builder, GetPathNameSafe(Instance.Mesh));
			HashPod(Builder, Instance.MaterialOverrides.Num());
			for (const TObjectPtr<UMaterialInterface>& Material : Instance.MaterialOverrides)
			{
				HashString(Builder, GetPathNameSafe(Material));
			}
			HashPod(Builder, DescriptorHashes[Index]);
			const FSoftISMComponentDescriptor& InstanceDescriptor = Input.DescriptorTable[ResolveDescriptorIndex(Input, Instance)];
			HashString(Builder, InstanceDescriptor.OverlayMaterial.ToString());
			HashPod(Builder, InstanceDescriptor.RuntimeVirtualTextures.Num());
			for (const TSoftObjectPtr<URuntimeVirtualTexture>& RuntimeVirtualTexture : InstanceDescriptor.RuntimeVirtualTextures)
			{
				HashString(Builder, RuntimeVirtualTexture.ToString());
			}
			const FVector Location = Instance.Transform.GetLocation();
			const FQuat Rotation = Instance.Transform.GetRotation();
			const FVector Scale = Instance.Transform.GetScale3D();
			HashPod(Builder, Location);
			HashPod(Builder, Rotation);
			HashPod(Builder, Scale);
			HashPod(Builder, Instance.CustomData.Num());
			if (Instance.CustomData.Num() > 0)
			{
				Builder.Update(Instance.CustomData.GetData(), Instance.CustomData.Num() * sizeof(float));
			}
		}

		return Builder.Finalize().Hash;
	}

	/**
	 * The bake Build and RebuildInPlace share. AcquirePackedMesh is only called once the input is known to produce at least
	 * one batch, so a failed bake neither creates an object nor touches an existing one; the packed mesh it returns is filled
	 * from scratch. bKeepsTransientMaterials is true when the result is never saved (see the drop of transient overrides).
	 */
	static UPackedMesh* BuildInto(const FPackedMeshBuildInput& Input, bool bKeepsTransientMaterials, TFunctionRef<UPackedMesh&()> AcquirePackedMesh);
}

FSoftISMComponentDescriptor FPackedMeshBuildInput::MakeDefaultDescriptor()
{
	FSoftISMComponentDescriptor Descriptor;
	// The class default object is what IsComponentPropertyAtClassDefault measures a packed mesh_component against, so a
	// component left at its defaults and a batch baked from this descriptor agree on every value either can set.
	UE::SceneGraph::PackedMesh::CopyComponentValuesToDescriptor(*GetDefault<verse::mesh_component>(), Descriptor);
	// The copy constructor is explicit, so a named local cannot be returned without naming the copy.
	return FSoftISMComponentDescriptor(Descriptor);
}

uint64 FPackedMeshBuilder::ComputeSourceHash(const FPackedMeshBuildInput& Input)
{
	using namespace UE::PackedMeshBuilder::Private;

	// Called standalone as well as from Build/RebuildInPlace, so it validates its own input rather than relying on
	// a caller that already went through BuildInto.
	ValidateDescriptorTable(Input);
	WarnOnInvalidDescriptorIndices(Input);

	// Baked and hashed once per table entry rather than once per instance, matching BuildInto: many instances
	// commonly share the same descriptor.
	TArray<uint32> TableHashes;
	TableHashes.Reserve(Input.DescriptorTable.Num());
	for (const FSoftISMComponentDescriptor& TableDescriptor : Input.DescriptorTable)
	{
		FSoftISMComponentDescriptor Baked;
		MakeBatchDescriptor(TableDescriptor, Baked);
		TableHashes.Add(Baked.Hash);
	}

	TArray<uint32> DescriptorHashes;
	DescriptorHashes.Reserve(Input.Instances.Num());
	for (const FPackedMeshBuildInput::FInstance& Instance : Input.Instances)
	{
		DescriptorHashes.Add(TableHashes[ResolveDescriptorIndex(Input, Instance)]);
	}
	return ComputeSourceHashFromDescriptorHashes(Input, DescriptorHashes);
}

UPackedMesh* FPackedMeshBuilder::Build(const FPackedMeshBuildInput& Input, TNotNull<UObject*> Outer, FName Name)
{
	using namespace UE::PackedMeshBuilder::Private;

	TRACE_CPUPROFILER_EVENT_SCOPE(FPackedMeshBuilder::Build);

	// NewObject over a name already in use destroys that object and constructs the new one in its memory: the components
	// drawing it keep states sized for the old batches with nothing telling them, and an object of another class is a
	// fatal error. Replacing the content of an existing packed mesh is RebuildInPlace's job.
	if (!Name.IsNone())
	{
		if (const UObject* Existing = StaticFindObjectFast(nullptr, Outer, Name))
		{
			UE_LOGF(LogPackedMesh, Error, "FPackedMeshBuilder::Build: '%ls' already exists; use RebuildInPlace to replace the content of an existing packed mesh", *Existing->GetFullName());
			return nullptr;
		}
	}

	checkf(Outer->IsA<UPackage>(), TEXT("FPackedMeshBuilder::Build: packed meshes cannot be inlined inside '%s'; Outer must be a UPackage"), *Outer->GetPathName());

	// Standalone persistent packed meshes are top-level assets (RF_Public | RF_Standalone | RF_Transactional).
	// Transient or non-saved packages omit RF_Standalone so garbage collection can reclaim runtime/test/preview assets.
	const bool bNeverSaved = IsNeverSaved(*Outer);
	const EObjectFlags Flags = bNeverSaved ? (RF_Public | RF_Transactional) : (RF_Public | RF_Standalone | RF_Transactional);
	return BuildInto(Input, bNeverSaved, [Outer, Name, Flags]() -> UPackedMesh& { return *NewObject<UPackedMesh>(Outer, Name, Flags); });
}

FString FPackedMeshBuilder::MakeEntityOwnedPackageName(const FString& MapPackageName, FStringView EntityName, FStringView UniqueSuffix)
{
	auto SanitizeSegment = [](FStringView Raw, const TCHAR* Fallback) -> FString
	{
		FString Result;
		Result.Reserve(Raw.Len());
		for (const TCHAR Ch : Raw)
		{
			if (FChar::IsAlnum(Ch) || Ch == TEXT('_') || Ch == TEXT('-'))
			{
				Result.AppendChar(Ch);
			}
			else
			{
				Result.AppendChar(TEXT('_'));
			}
		}
		if (Result.IsEmpty())
		{
			Result = Fallback;
		}
		return Result;
	};

	const FString SafeEntityName = SanitizeSegment(EntityName, TEXT("Entity"));
	const FString SafeSuffix = UniqueSuffix.IsEmpty() ? FString() : SanitizeSegment(UniqueSuffix, TEXT(""));
	const FString AssetName = SafeSuffix.IsEmpty()
		? FString::Printf(TEXT("%s_PackedMesh"), *SafeEntityName)
		: FString::Printf(TEXT("%s_%s_PackedMesh"), *SafeEntityName, *SafeSuffix);

	const bool bIsPersistentMap = !MapPackageName.IsEmpty()
		&& MapPackageName != TEXT("/Engine/Transient")
		&& !MapPackageName.StartsWith(TEXT("/Engine/Transient/"))
		&& !MapPackageName.StartsWith(TEXT("/Temp/"))
		&& FPackageName::IsValidLongPackageName(MapPackageName);

	if (bIsPersistentMap)
	{
		const FString MapDir = FPackageName::GetLongPackagePath(MapPackageName);
		const FString MapName = SanitizeSegment(FPackageName::GetShortName(MapPackageName), TEXT("Map"));
		return FString::Printf(TEXT("%s/PackedMeshes/%s/%s"), *MapDir, *MapName, *AssetName);
	}

	return FString::Printf(TEXT("/Temp/PackedMeshes/%s"), *AssetName);
}

#if WITH_EDITOR
bool FPackedMeshBuilder::RebuildInPlace(const FPackedMeshBuildInput& Input, UPackedMesh& PackedMesh)
{
	using namespace UE::PackedMeshBuilder::Private;

	TRACE_CPUPROFILER_EVENT_SCOPE(FPackedMeshBuilder::RebuildInPlace);

	// A rebuild racing an in-flight load would be overwritten by it as soon as loading finishes, silently reverting
	// the new content to whatever the package serializes. Callers must fully load PackedMesh's package first.
	if (!ensureAlwaysMsgf(!PackedMesh.HasAnyFlags(RF_NeedLoad | RF_NeedPostLoad), TEXT("RebuildInPlace requires PackedMesh's package to be fully loaded first")))
	{
		return false;
	}

	const TArray<TObjectPtr<UMaterialInterface>> OldUniqueMaterials = PackedMesh.UniqueMaterials;
	const TArray<FName> OldUniqueMaterialSlotNames = PackedMesh.UniqueMaterialSlotNames;
	if (BuildInto(Input, IsTransientInOuterChain(PackedMesh), [&PackedMesh]() -> UPackedMesh& { return PackedMesh; }) == nullptr)
	{
		return false;
	}

	// BuildInto names the new table from scratch, the way Build does. Placements and Verse material fields address these
	// slots by name across the rebuild, so the names are reassigned the way RefreshFromParts assigns them: a material that
	// survives the rebuild keeps its name, and a name a removed material frees cannot move its override onto a newcomer.
	TArray<FName> NewSlotNames;
	AssignSlotNames(ObjectPtrDecay(PackedMesh.UniqueMaterials), OldUniqueMaterials, OldUniqueMaterialSlotNames, NewSlotNames);
	PackedMesh.UniqueMaterialSlotNames = MoveTemp(NewSlotNames);

	PackedMesh.MarkPackageDirty();
	PackedMesh.GetOnRefreshedDelegate().Broadcast(PackedMesh, OldUniqueMaterialSlotNames);
	PackedMesh.PostEditChange();
	return true;
}
#endif // WITH_EDITOR

UPackedMesh* UE::PackedMeshBuilder::Private::BuildInto(const FPackedMeshBuildInput& Input, bool bKeepsTransientMaterials, TFunctionRef<UPackedMesh&()> AcquirePackedMesh)
{
	// Waited for once, up front, before bucketing, the explicit-material comparison below or the digests read any
	// mesh: they all need the same finished state, not whatever partial state a still-compiling mesh hands out.
	TArray<UStaticMesh*> InputMeshes;
	InputMeshes.Reserve(Input.Instances.Num());
	for (const FPackedMeshBuildInput::FInstance& Instance : Input.Instances)
	{
		InputMeshes.Add(Instance.Mesh);
	}
	FinishCompilingMeshes(InputMeshes);

	// A save writes a transient material as null, so in a packed mesh that will be saved a transient override would render
	// until the next load and fall back to the mesh default afterwards, under a Verse material field named after an
	// object that no longer exists. It is dropped up front instead, so the slot follows its mesh default from the start
	// and merges with the instances already on it. Producers meet this when they collect the transient instance a Verse
	// material renders through rather than its authored asset. A packed mesh that is never saved keeps them.
	TSet<const UMaterialInterface*> DroppedTransientMaterials;

	// Transient meshes, overlay materials and runtime virtual textures are not dropped up front, since the batch keys on
	// them, but a save writes them as null as well, so the batch would load without them. Each is reported once, below.
	TArray<FString> LostTransientReferences;
	TSet<const UObject*> ReportedTransientObjects;
	auto NoteTransientReference = [bKeepsTransientMaterials, &LostTransientReferences, &ReportedTransientObjects](const UObject* Object, const TCHAR* Kind, const FString& Owner)
	{
		if (!bKeepsTransientMaterials && Object != nullptr && IsTransientInOuterChain(*Object) && !ReportedTransientObjects.Contains(Object))
		{
			ReportedTransientObjects.Add(Object);
			LostTransientReferences.Add(FString::Printf(TEXT("%s '%s' used by %s"), Kind, *Object->GetPathName(), *Owner));
		}
	};

	ValidateDescriptorTable(Input);
	WarnOnInvalidDescriptorIndices(Input);

	// Bucket instances by everything a batch must share.
	TMap<FBatchKey, FBucket> Buckets;
	TArray<UMaterialInterface*> ExplicitMaterials;
	// Objects pulled in by a synchronous load are only referenced by stack containers until the packed mesh references
	// them, so they are held here for the duration of the build. A TSet rather than a TArray because the same
	// material or texture is commonly pulled in by many instances.
	TSet<TStrongObjectPtr<UObject>> LoadedReferences;

	// Every instance references a shared entry in Input.DescriptorTable, so its batch descriptor is baked and
	// hashed, and its soft overlay material and runtime virtual textures resolved, once per table entry rather than
	// once per instance: a producer that puts many instances on the same descriptor pays for the copy, the hash and
	// the loads exactly once, not once per instance.
	TArray<FSoftISMComponentDescriptor> BakedDescriptorTable;
	BakedDescriptorTable.Reserve(Input.DescriptorTable.Num());
	TArray<UMaterialInterface*> OverlayMaterialTable;
	OverlayMaterialTable.Reserve(Input.DescriptorTable.Num());
	TArray<TArray<URuntimeVirtualTexture*>> RuntimeVirtualTexturesTable;
	RuntimeVirtualTexturesTable.SetNum(Input.DescriptorTable.Num());
	for (int32 TableIndex = 0; TableIndex < Input.DescriptorTable.Num(); ++TableIndex)
	{
		const FSoftISMComponentDescriptor& TableDescriptor = Input.DescriptorTable[TableIndex];
		MakeBatchDescriptor(TableDescriptor, BakedDescriptorTable.AddDefaulted_GetRef());

		// Soft references become hard references on the batch so an inlined asset never depends on them at load.
		UMaterialInterface* LoadedOverlay = TableDescriptor.OverlayMaterial.LoadSynchronous();
		OverlayMaterialTable.Add(LoadedOverlay);
		NoteTransientReference(LoadedOverlay, TEXT("overlay material"), FString::Printf(TEXT("descriptor table entry %d"), TableIndex));
		if (LoadedOverlay != nullptr)
		{
			LoadedReferences.Emplace(LoadedOverlay);
		}
		for (const TSoftObjectPtr<URuntimeVirtualTexture>& RuntimeVirtualTexture : TableDescriptor.RuntimeVirtualTextures)
		{
			if (URuntimeVirtualTexture* LoadedTexture = RuntimeVirtualTexture.LoadSynchronous())
			{
				NoteTransientReference(LoadedTexture, TEXT("runtime virtual texture"), FString::Printf(TEXT("descriptor table entry %d"), TableIndex));
				RuntimeVirtualTexturesTable[TableIndex].Add(LoadedTexture);
				LoadedReferences.Emplace(LoadedTexture);
			}
		}
	}

	// One entry per instance, in input order, shared with ComputeSourceHashFromDescriptorHashes so building the
	// final packed mesh's SourceHash below reuses the per-table-entry hash looked up here instead of recomputing it.
	TArray<uint32> DescriptorHashes;
	DescriptorHashes.Reserve(Input.Instances.Num());
	int32 NumEditorOnlyInstances = 0;
	for (int32 InstanceIndex = 0; InstanceIndex < Input.Instances.Num(); ++InstanceIndex)
	{
		const FPackedMeshBuildInput::FInstance& Instance = Input.Instances[InstanceIndex];
		const int32 DescriptorIndex = ResolveDescriptorIndex(Input, Instance);

		// A full copy of the table's baked descriptor: FSoftISMComponentDescriptor declares a destructor and a copy
		// constructor, which suppresses its implicit move assignment, and FBatchKey is compared and hashed by value,
		// so the bucket this instance joins needs its own copy regardless of how many other instances share it.
		FBatchKey Key;
		Key.Descriptor = BakedDescriptorTable[DescriptorIndex];
		DescriptorHashes.Add(Key.Descriptor.Hash);

		// Nothing editor-only ships in a packed mesh, so such an instance is left out of the bake. It still counts in the source
		// hash, which flips when its descriptor does.
		if (Key.Descriptor.bIsEditorOnly)
		{
			++NumEditorOnlyInstances;
			continue;
		}

		if (Instance.Mesh == nullptr)
		{
			continue;
		}

		NoteTransientReference(Instance.Mesh, TEXT("mesh"), FString::Printf(TEXT("instance %d"), InstanceIndex));
		CollectExplicitMaterials(Instance, ExplicitMaterials);
		if (!bKeepsTransientMaterials)
		{
			for (UMaterialInterface*& Material : ExplicitMaterials)
			{
				if (Material != nullptr && IsTransientInOuterChain(*Material))
				{
					DroppedTransientMaterials.Add(Material);
					Material = nullptr;
				}
			}
		}

		Key.Mesh = Instance.Mesh;
		Key.ExplicitMaterials = ExplicitMaterials;
		Key.OverlayMaterial = OverlayMaterialTable[DescriptorIndex];
		Key.RuntimeVirtualTextures = RuntimeVirtualTexturesTable[DescriptorIndex];
		Key.NumCustomDataFloats = Instance.CustomData.Num();

		FBucket& Bucket = Buckets.FindOrAdd(Key);
		if (Bucket.Transforms.IsEmpty())
		{
			// An existing bucket already carries its own copy of the key from the instance that added it; only a
			// newly added bucket needs the copy, which otherwise runs for every instance regardless.
			Bucket.Key = MoveTemp(Key);
		}
		Bucket.Transforms.Add(Instance.Transform);
		Bucket.CustomData.Append(Instance.CustomData);
	}

	if (NumEditorOnlyInstances > 0)
	{
		UE_LOGF(LogPackedMesh, Log, "FPackedMeshBuilder: left out %d instance(s) whose descriptor is editor-only", NumEditorOnlyInstances);
	}

	if (Buckets.IsEmpty())
	{
		UE_LOGF(LogPackedMesh, Warning, "FPackedMeshBuilder::Build: no instance has a valid mesh, nothing to build");
		return nullptr;
	}

	// Deterministic batch order so identical inputs give identical assets.
	TArray<FBucket*> OrderedBuckets;
	OrderedBuckets.Reserve(Buckets.Num());
	for (TPair<FBatchKey, FBucket>& Pair : Buckets)
	{
		OrderedBuckets.Add(&Pair.Value);
	}
	TMap<const UObject*, FString> BatchKeyPathNameCache;
	BuildBatchKeyPathNameCache(OrderedBuckets, BatchKeyPathNameCache);
	Algo::Sort(OrderedBuckets, [&BatchKeyPathNameCache](const FBucket* A, const FBucket* B)
	{
		return KeyLess(A->Key, B->Key, BatchKeyPathNameCache);
	});

	// Unique materials, mesh defaults included, ordered by asset path.
	TSet<UMaterialInterface*> UniqueMaterialSet;
	for (const FBucket* Bucket : OrderedBuckets)
	{
		for (int32 SlotIndex = 0; SlotIndex < Bucket->Key.ExplicitMaterials.Num(); ++SlotIndex)
		{
			UMaterialInterface* Material = Bucket->Key.ExplicitMaterials[SlotIndex];
			if (Material == nullptr)
			{
				Material = Bucket->Key.Mesh->GetMaterial(SlotIndex);
			}
			if (Material != nullptr)
			{
				UniqueMaterialSet.Add(Material);
			}
		}
	}
	TArray<UMaterialInterface*> UniqueMaterials = UniqueMaterialSet.Array();
	SortUniqueMaterialsByPath(UniqueMaterials);

	UPackedMesh* PackedMesh = &AcquirePackedMesh();
	// A packed mesh rebuilt in place still holds its previous bake, and everything below accumulates into these.
	PackedMesh->Batches.Reset();
	PackedMesh->UniqueMaterials.Reset();
	PackedMesh->UniqueMaterialSlotNames.Reset();
	PackedMesh->LocalBounds = FBox(ForceInit);
	PackedMesh->BuildSettings = Input.Settings;
	PackedMesh->BuildId = FGuid::NewGuid();
	PackedMesh->SourceHash = ComputeSourceHashFromDescriptorHashes(Input, DescriptorHashes);

	for (const UMaterialInterface* Material : DroppedTransientMaterials)
	{
		UE_LOGF(LogPackedMesh, Warning, "Packed mesh '%ls': override material '%ls' is transient and cannot be saved with the packed mesh; the slots it overrides keep their mesh default", *PackedMesh->GetPathName(), *Material->GetPathName());
	}

	for (const FString& LostReference : LostTransientReferences)
	{
		UE_LOGF(LogPackedMesh, Warning, "Packed mesh '%ls': %ls is transient and will be null after the packed mesh is saved and loaded", *PackedMesh->GetPathName(), *LostReference);
	}

	TSet<FName> UsedSlotNames;
	for (UMaterialInterface* Material : UniqueMaterials)
	{
		PackedMesh->UniqueMaterials.Add(Material);
		PackedMesh->UniqueMaterialSlotNames.Add(MakeUniqueSlotName(Material, UsedSlotNames));
	}

	PackedMesh->Batches.Reserve(OrderedBuckets.Num());
	for (int32 BatchIndex = 0; BatchIndex < OrderedBuckets.Num(); ++BatchIndex)
	{
		FBucket& Bucket = *OrderedBuckets[BatchIndex];
		const int32 NumInstances = Bucket.Transforms.Num();

		FPackedMeshBatch& Batch = PackedMesh->Batches.AddDefaulted_GetRef();
		Batch.Mesh = Bucket.Key.Mesh;
		Batch.Descriptor = Bucket.Key.Descriptor;
		Batch.OverlayMaterial = Bucket.Key.OverlayMaterial;
		Batch.RuntimeVirtualTextures.Append(Bucket.Key.RuntimeVirtualTextures);
		Batch.NumCustomDataFloats = Bucket.Key.NumCustomDataFloats;
		Batch.RandomSeed = DeriveBatchSeed(Input.Settings.RandomSeed, Bucket.Key);
#if WITH_EDITORONLY_DATA
		if (!UPackedMesh::ComputeSourceDigest(*Batch.Mesh, Batch.SourceDigest))
		{
			UE_LOGF(LogPackedMesh, Warning, "Packed mesh '%ls': no source digest recorded for '%ls', which is still compiling after the bake waited for it; staleness of that batch cannot be detected", *PackedMesh->GetPathName(), *Batch.Mesh->GetPathName());
		}
#endif

		// Only explicit overrides are recorded, against the name of the slot they were applied to. A slot left on its
		// mesh default, or an override that merged with the default above because it named the same material, keeps
		// following that default, so a material reassigned on the mesh shows up without a rebake.
		const TArray<FStaticMaterial>& StaticMaterials = Bucket.Key.Mesh->GetStaticMaterials();
		for (int32 SlotIndex = 0; SlotIndex < Bucket.Key.ExplicitMaterials.Num(); ++SlotIndex)
		{
			UMaterialInterface* Material = Bucket.Key.ExplicitMaterials[SlotIndex];
			Batch.MaterialSlotToUniqueMaterial.Add(Material != nullptr ? UniqueMaterials.IndexOfByKey(Material) : INDEX_NONE);
			Batch.MaterialSlotNames.Add(StaticMaterials.IsValidIndex(SlotIndex) ? StaticMaterials[SlotIndex].MaterialSlotName : NAME_None);
		}

		// Spatial locality order. Locality is invariant under the rigid placement of the whole packed mesh, so it
		// stays useful wherever the owning entity ends up.
		TArray<int32> ReorderTable;
		if (Input.Settings.bSortForLocality && NumInstances > 1)
		{
			const FBoxSphereBounds MeshBounds = Bucket.Key.Mesh->GetBounds();
			// See PinnedSpatialHashMinCellSize and BuildLocalSpatialSortReorderTable: sorted locally, at a pinned
			// cell size, without touching r.SceneCulling.MinCellSize at all.
			ReorderTable = BuildLocalSpatialSortReorderTable(NumInstances, [&Bucket, &MeshBounds](int32 InstanceIndex) -> FSphere
			{
				return FSphere(Bucket.Transforms[InstanceIndex].TransformPosition(MeshBounds.Origin), MeshBounds.SphereRadius * Bucket.Transforms[InstanceIndex].GetMaximumAxisScale());
			});
		}
		const bool bReorder = ReorderTable.Num() == NumInstances;

		TArray<FTransform> OrderedTransforms;
		OrderedTransforms.Reserve(NumInstances);
		Batch.PerInstanceCustomData.Reserve(Bucket.CustomData.Num());
		for (int32 NewIndex = 0; NewIndex < NumInstances; ++NewIndex)
		{
			const int32 OldIndex = bReorder ? ReorderTable[NewIndex] : NewIndex;
			OrderedTransforms.Add(Bucket.Transforms[OldIndex]);
			for (int32 FloatIndex = 0; FloatIndex < Batch.NumCustomDataFloats; ++FloatIndex)
			{
				Batch.PerInstanceCustomData.Add(Bucket.CustomData[OldIndex * Batch.NumCustomDataFloats + FloatIndex]);
			}
		}

		// Random ids are generated in original order, then permuted, so a rebuild with the same seed gives the same ids per placed instance.
		TArray<float> RandomIds = FInstanceDataHelpers::GenerateInstanceRandomIDs(NumInstances, Batch.RandomSeed, TArray<FInstancedStaticMeshRandomSeed>());
		Batch.PerInstanceRandomIDs.SetNumUninitialized(NumInstances);
		for (int32 NewIndex = 0; NewIndex < NumInstances; ++NewIndex)
		{
			Batch.PerInstanceRandomIDs[NewIndex] = RandomIds[bReorder ? ReorderTable[NewIndex] : NewIndex];
		}

		// Precision is decided per batch: compressed only when every instance round-trips.
		bool bAllRoundTrip = true;
		for (const FTransform& Transform : OrderedTransforms)
		{
			if (!RoundTripsWithinEpsilons(Transform, Input.Settings))
			{
				bAllRoundTrip = false;
				break;
			}
		}
		if (bAllRoundTrip)
		{
			Batch.TransformPrecision = EPackedMeshTransformPrecision::Compressed;
			Batch.CompressedTransforms.Reserve(NumInstances);
			for (const FTransform& Transform : OrderedTransforms)
			{
				Batch.CompressedTransforms.Add(FTransform3f(Transform));
			}
		}
		else
		{
			Batch.TransformPrecision = EPackedMeshTransformPrecision::Full;
			Batch.FullTransforms = MoveTemp(OrderedTransforms);
		}

		const FBox MeshBox = Bucket.Key.Mesh->GetBounds().GetBox();
		Batch.LocalBounds = FBox(ForceInit);
		for (int32 InstanceIndex = 0; InstanceIndex < NumInstances; ++InstanceIndex)
		{
			Batch.LocalBounds += MeshBox.TransformBy(Batch.GetInstanceTransform(InstanceIndex));
		}
		PackedMesh->LocalBounds += Batch.LocalBounds;
	}

	if (Input.Settings.MaxRecommendedExtent > 0.0 && PackedMesh->LocalBounds.GetSize().GetMax() > Input.Settings.MaxRecommendedExtent)
	{
		UE_LOGF(LogPackedMesh, Warning, "Packed mesh '%ls' extent %.0f exceeds MaxRecommendedExtent %.0f; it will stream at a coarser grid level than intended", *PackedMesh->GetPathName(), PackedMesh->LocalBounds.GetSize().GetMax(), Input.Settings.MaxRecommendedExtent);
	}

	return PackedMesh;
}
