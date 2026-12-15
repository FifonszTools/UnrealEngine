// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PackedMesh.h"

#include "Algo/Count.h"
#include "Containers/UnrealString.h"
#include "Engine/StaticMesh.h"
#include "EngineUtils.h"
#include "Materials/MaterialInterface.h"
#include "PackedMeshLog.h"
#include "Misc/Base64.h"
#include "Misc/CString.h"
#include "Misc/Char.h"
#include "Misc/DataValidation.h"
#include "Misc/OutputDevice.h"
#include "Misc/Parse.h"
#include "Misc/StringBuilder.h"
#include "Serialization/Archive.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "StaticMeshCompiler.h"
#include "UObject/AssetRegistryTagsContext.h"
#include "UObject/OverridableManager.h"
#include "UObject/UObjectBaseUtility.h"
#include "VT/RuntimeVirtualTexture.h"

#if WITH_EDITOR
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "MeshEntityComponent.h"
#include "Misc/Change.h"
#include "Misc/ITransaction.h"
#include "Misc/PackageName.h"
#include "UObject/UObjectIterator.h"
#endif // WITH_EDITOR

#include UE_INLINE_GENERATED_CPP_BY_NAME(PackedMesh)

DEFINE_LOG_CATEGORY(LogPackedMesh);

const FName UPackedMesh::NumBatchesTagName("NumBatches");
const FName UPackedMesh::NumInstancesTagName("NumInstances");
const FName UPackedMesh::UniqueMaterialsTagName("UniqueMaterials");
const FName UPackedMesh::OwnerEntityTagName("OwnerEntity");

int32 FPackedMeshBatch::GetNumInstances() const
{
	return TransformPrecision == EPackedMeshTransformPrecision::Compressed ? CompressedTransforms.Num() : FullTransforms.Num();
}

FTransform FPackedMeshBatch::GetInstanceTransform(int32 InstanceIndex) const
{
	if (TransformPrecision == EPackedMeshTransformPrecision::Compressed)
	{
		return FTransform(CompressedTransforms[InstanceIndex]);
	}
	return FullTransforms[InstanceIndex];
}

// Recompiling a mesh's render data can shift its bounding box by a few float32 ULPs across toolchains or platforms
// without any change to the source geometry; comparing bounds exactly would misreport that noise as a stale bake.
// The absolute tolerance is well above ULP-scale noise at typical part-mesh magnitudes but far below anything a real
// edit would produce. A ULP grows with magnitude (0.0625 at 1e6), so geometry far from its pivot uses the relative
// tolerance instead, about eight ULPs of the largest coordinate.
static constexpr double SourceDigestBoundsTolerance = 0.01;
static constexpr double SourceDigestBoundsRelativeTolerance = 1.0e-6;

static bool AreSourceDigestBoundsEqual(const FBox& A, const FBox& B)
{
	const double Magnitude = FMath::Max(FMath::Max(A.Min.GetAbsMax(), A.Max.GetAbsMax()), FMath::Max(B.Min.GetAbsMax(), B.Max.GetAbsMax()));
	return A.Equals(B, FMath::Max(SourceDigestBoundsTolerance, Magnitude * SourceDigestBoundsRelativeTolerance));
}

bool FPackedMeshSourceDigest::operator==(const FPackedMeshSourceDigest& Other) const
{
	return SlotNames == Other.SlotNames
		&& DefaultMaterials == Other.DefaultMaterials
		&& AreSourceDigestBoundsEqual(MeshBounds, Other.MeshBounds);
}

FString FPackedMeshSourceDigest::DescribeDifference(const FPackedMeshSourceDigest& Other) const
{
	TArray<const TCHAR*> DifferingParts;
	if (SlotNames != Other.SlotNames)
	{
		DifferingParts.Add(TEXT("slot names"));
	}
	if (DefaultMaterials != Other.DefaultMaterials)
	{
		DifferingParts.Add(TEXT("default materials"));
	}
	if (!AreSourceDigestBoundsEqual(MeshBounds, Other.MeshBounds))
	{
		DifferingParts.Add(TEXT("bounds"));
	}
	return FString::Join(DifferingParts, TEXT(", "));
}

bool FPackedMeshBatch::HasConsistentCustomData() const
{
	// int64 keeps a crafted or corrupted NumCustomDataFloats from wrapping the product around to the real count.
	return NumCustomDataFloats >= 0
		&& static_cast<int64>(PerInstanceCustomData.Num()) == static_cast<int64>(GetNumInstances()) * static_cast<int64>(NumCustomDataFloats);
}

int32 FPackedMeshBatch::ResolveUniqueMaterial(const UStaticMesh& LiveMesh, int32 LiveSlotIndex) const
{
	const TArray<FStaticMaterial>& LiveSlots = LiveMesh.GetStaticMaterials();
	if (!LiveSlots.IsValidIndex(LiveSlotIndex))
	{
		return INDEX_NONE;
	}

	// A live slot name is only trusted when it identifies exactly one baked entry and exactly one live slot; a
	// repeated or NAME_None name cannot tell which surface an override belongs on, so it falls through to position.
	const FName LiveName = LiveSlots[LiveSlotIndex].MaterialSlotName;
	if (!LiveName.IsNone())
	{
		int32 NumBakedMatches = 0;
		int32 BakedIndex = INDEX_NONE;
		for (int32 Index = 0; Index < MaterialSlotNames.Num(); ++Index)
		{
			if (MaterialSlotNames[Index] == LiveName)
			{
				++NumBakedMatches;
				BakedIndex = Index;
			}
		}

		int32 NumLiveMatches = 0;
		for (const FStaticMaterial& Slot : LiveSlots)
		{
			if (Slot.MaterialSlotName == LiveName)
			{
				++NumLiveMatches;
			}
		}

		if (NumBakedMatches == 1 && NumLiveMatches == 1 && MaterialSlotToUniqueMaterial.IsValidIndex(BakedIndex))
		{
			return MaterialSlotToUniqueMaterial[BakedIndex];
		}
	}

	// A batch with no recorded slot names, or a name that could not disambiguate above, resolves by position: the
	// same slot count carries a rename through by index, a changed count drops the override.
	if (LiveSlots.Num() != MaterialSlotToUniqueMaterial.Num())
	{
		return INDEX_NONE;
	}

	// Position only stands in for a name: a baked slot that another live slot still claims by its name keeps its entry
	// for that slot alone, or both slots would draw the same override.
	const FName BakedName = MaterialSlotNames.IsValidIndex(LiveSlotIndex) ? MaterialSlotNames[LiveSlotIndex] : NAME_None;
	if (!BakedName.IsNone())
	{
		const int32 NumBakedSlotsWithName = Algo::Count(MaterialSlotNames, BakedName);
		const int32 NumLiveSlotsWithName = Algo::CountIf(LiveSlots, [BakedName](const FStaticMaterial& Slot)
		{
			return Slot.MaterialSlotName == BakedName;
		});
		if (NumBakedSlotsWithName == 1 && NumLiveSlotsWithName == 1)
		{
			return INDEX_NONE;
		}
	}
	return MaterialSlotToUniqueMaterial.IsValidIndex(LiveSlotIndex) ? MaterialSlotToUniqueMaterial[LiveSlotIndex] : INDEX_NONE;
}

void FPackedMeshBatch::SerializeBulkData(FArchive& Ar, bool bStripRenderOnlyData)
{
	// FTransform3f and FTransform cannot be bulk-serialized: their in-memory size does not match the
	// number of bytes their own operator<< writes, so each element is serialized individually.
	Ar << CompressedTransforms;
	Ar << FullTransforms;

	if (bStripRenderOnlyData)
	{
		// A server never renders, so the render-only payload is neither written nor read. Only clear the
		// arrays when loading: a stripping save must leave the live asset untouched, since the same load
		// can be saved again right after for a platform that keeps the data.
		if (Ar.IsLoading())
		{
			PerInstanceCustomData.Empty();
			PerInstanceRandomIDs.Empty();
		}
		return;
	}

	// float is arithmetic, so its per-element serialized layout and its raw memory layout coincide,
	// which is what makes the bulk load path valid here.
	PerInstanceCustomData.BulkSerialize(Ar);
	PerInstanceRandomIDs.BulkSerialize(Ar);
}

int32 UPackedMesh::GetNumInstances() const
{
	int32 NumInstances = 0;
	for (const FPackedMeshBatch& Batch : Batches)
	{
		NumInstances += Batch.GetNumInstances();
	}
	return NumInstances;
}

int32 UPackedMesh::GetUniqueMaterialSlotIndex(FName SlotName) const
{
	return UniqueMaterialSlotNames.IndexOfByKey(SlotName);
}

namespace UE::SceneGraph::PackedMesh::Private
{
	constexpr TCHAR TagEscapeCharacter = TEXT('\\');
	constexpr TCHAR TagEntrySeparator = TEXT(';');
	constexpr TCHAR TagNameValueSeparator = TEXT('=');

	static bool IsTagSpecialCharacter(TCHAR Character)
	{
		return Character == TagEscapeCharacter || Character == TagEntrySeparator || Character == TagNameValueSeparator;
	}

	static void AppendEscapedTagText(TStringBuilderBase<TCHAR>& Builder, const FString& Text)
	{
		for (const TCHAR Character : Text)
		{
			if (IsTagSpecialCharacter(Character))
			{
				Builder << TagEscapeCharacter;
			}
			Builder << Character;
		}
	}

	// Members of mesh_component, its bases and the Epic-internal extensions in MeshComponent.native.verse. A material
	// field with one of these names would clash with the member in the generated subclass.
	static const TCHAR* const ReservedSlotNames[] =
	{
		TEXT("Mesh"), TEXT("Enable"), TEXT("Disable"), TEXT("IsEnabled"), TEXT("Enabled"), TEXT("Entity"),
		TEXT("Collidable"), TEXT("Queryable"), TEXT("Visible"), TEXT("CanAffectNavigation"),
		TEXT("CollidableInternal"), TEXT("QueryableInternal"), TEXT("VisibleInternal"), TEXT("CanAffectNavigationInternal"),
		TEXT("bWantsImplementation"), TEXT("EntityEnteredEvent"), TEXT("EntityExitedEvent"),
		TEXT("CollisionEnteredEvent"), TEXT("CollisionEvent"), TEXT("CollisionExitedEvent"),
		TEXT("GetMaterials"), TEXT("GetRigidBody"), TEXT("GetMeshParts"), TEXT("GetMeshPartsPredicts"),
		TEXT("GetBoundedGlobalBox"), TEXT("GetBoundedLocalBox"), TEXT("GetBoundedGlobalBoxPredicts"), TEXT("GetBoundedLocalBoxPredicts"), TEXT("CachedLocalBounds"),
		TEXT("HiddenInGame"), TEXT("CastShadow"), TEXT("CastShadowAsTwoSided"), TEXT("CastHiddenShadow"),
		TEXT("AffectDynamicIndirectLighting"), TEXT("AffectIndirectLightingWhileHidden"), TEXT("ReceivesDecals"),
		TEXT("RenderCustomDepth"), TEXT("CustomDepthStencilValue"), TEXT("TranslucencySortPriority"),
		TEXT("NeverDistanceCull"), TEXT("CastFarShadow"), TEXT("CastInsetShadow"), TEXT("CastContactShadow"),
		TEXT("AffectedByLightingChannel0"), TEXT("AffectedByLightingChannel1"), TEXT("AffectedByLightingChannel2"),
		TEXT("VisibleInReflections"), TEXT("VisibleInRayTracing"), TEXT("EvaluateWorldPositionOffset"),
		TEXT("WorldPositionOffsetDisableDistance"), TEXT("WorldPositionOffsetDisableDistanceInternal"),
		TEXT("DetailMode"), TEXT("MaxDrawDistance"),
	};
}

FString UPackedMesh::EncodeUniqueMaterialsTag(TConstArrayView<TPair<FName, FString>> Slots)
{
	using namespace UE::SceneGraph::PackedMesh::Private;

	TStringBuilder<1024> Builder;
	for (int32 SlotIndex = 0; SlotIndex < Slots.Num(); ++SlotIndex)
	{
		if (SlotIndex > 0)
		{
			Builder << TagEntrySeparator;
		}
		AppendEscapedTagText(Builder, Slots[SlotIndex].Key.ToString());
		Builder << TagNameValueSeparator;
		AppendEscapedTagText(Builder, Slots[SlotIndex].Value);
	}
	return FString(Builder.ToView());
}

void UPackedMesh::DecodeUniqueMaterialsTag(const FString& TagValue, TArray<TPair<FName, FString>>& OutSlots)
{
	using namespace UE::SceneGraph::PackedMesh::Private;

	FString SlotName;
	FString Path;
	bool bInPath = false;
	auto FlushEntry = [&SlotName, &Path, &bInPath, &OutSlots]()
	{
		if (!SlotName.IsEmpty() && !Path.IsEmpty())
		{
			OutSlots.Emplace(FName(*SlotName), Path);
		}
		SlotName.Reset();
		Path.Reset();
		bInPath = false;
	};

	const int32 TagLength = TagValue.Len();
	for (int32 CharacterIndex = 0; CharacterIndex < TagLength; ++CharacterIndex)
	{
		TCHAR Character = TagValue[CharacterIndex];
		if (Character == TagEscapeCharacter && CharacterIndex + 1 < TagLength && IsTagSpecialCharacter(TagValue[CharacterIndex + 1]))
		{
			++CharacterIndex;
			(bInPath ? Path : SlotName).AppendChar(TagValue[CharacterIndex]);
		}
		else if (Character == TagEntrySeparator)
		{
			FlushEntry();
		}
		else if (Character == TagNameValueSeparator && !bInPath)
		{
			bInPath = true;
		}
		else
		{
			(bInPath ? Path : SlotName).AppendChar(Character);
		}
	}
	FlushEntry();
}

namespace UE::SceneGraph::PackedMesh::Private
{
	// Compared as text so SanitizeSlotName checks the exact casing of the name it returns. IsReservedSlotName only sees the
	// casing its FName hands back, which outside case-preserving builds is whichever casing was registered first.
	static bool IsReservedSlotNameText(const FString& NameText)
	{
		for (const TCHAR* ReservedName : ReservedSlotNames)
		{
			if (FCString::Strcmp(*NameText, ReservedName) == 0)
			{
				return true;
			}
		}
		return false;
	}
}

bool UPackedMesh::IsReservedSlotName(FName SlotName)
{
	return UE::SceneGraph::PackedMesh::Private::IsReservedSlotNameText(SlotName.ToString());
}

FString UPackedMesh::SanitizeSlotName(const FString& Name)
{
	FString Sanitized = Name;
	for (TCHAR& Character : Sanitized)
	{
		const bool bIsAsciiAlnum = (Character >= TEXT('a') && Character <= TEXT('z')) || (Character >= TEXT('A') && Character <= TEXT('Z')) || (Character >= TEXT('0') && Character <= TEXT('9'));
		if (!bIsAsciiAlnum && Character != TEXT('_'))
		{
			Character = TEXT('_');
		}
	}
	if (Sanitized.IsEmpty() || FChar::IsDigit(Sanitized[0]))
	{
		Sanitized = TEXT("Material_") + Sanitized;
	}
	if (UE::SceneGraph::PackedMesh::Private::IsReservedSlotNameText(Sanitized))
	{
		Sanitized += TEXT("_Material");
	}
	return Sanitized;
}

#if WITH_EDITOR
bool UPackedMesh::ComputeSourceDigest(const UStaticMesh& Mesh, FPackedMeshSourceDigest& OutDigest)
{
	OutDigest = FPackedMeshSourceDigest();
	if (Mesh.IsCompiling())
	{
		return false;
	}

	for (const FStaticMaterial& Slot : Mesh.GetStaticMaterials())
	{
		OutDigest.SlotNames.Add(Slot.MaterialSlotName);
		OutDigest.DefaultMaterials.Add(FSoftObjectPath(Slot.MaterialInterface));
	}
	OutDigest.MeshBounds = Mesh.GetBounds().GetBox();
	return true;
}

void UPackedMesh::FindStaleBatches(TArray<int32>& OutBatchIndices) const
{
	OutBatchIndices.Reset();
	for (int32 BatchIndex = 0; BatchIndex < Batches.Num(); ++BatchIndex)
	{
		const FPackedMeshBatch& Batch = Batches[BatchIndex];
		if (Batch.Mesh == nullptr || !Batch.SourceDigest.IsSet())
		{
			continue;
		}

		FPackedMeshSourceDigest LiveDigest;
		if (ComputeSourceDigest(*Batch.Mesh, LiveDigest) && LiveDigest != Batch.SourceDigest)
		{
			OutBatchIndices.Add(BatchIndex);
		}
	}
}

void UPackedMesh::PrepareBatchesForValidation(TArray<int32>& OutMissingMeshBatchIndices) const
{
	OutMissingMeshBatchIndices.Reset();

	TArray<UStaticMesh*> CompilingMeshes;
	for (const FPackedMeshBatch& Batch : Batches)
	{
		if (Batch.Mesh != nullptr && Batch.Mesh->IsCompiling())
		{
			CompilingMeshes.AddUnique(Batch.Mesh.Get());
		}
	}
	if (!CompilingMeshes.IsEmpty())
	{
		FStaticMeshCompilingManager::Get().FinishCompilation(CompilingMeshes);
	}

	for (int32 BatchIndex = 0; BatchIndex < Batches.Num(); ++BatchIndex)
	{
		if (Batches[BatchIndex].Mesh == nullptr)
		{
			OutMissingMeshBatchIndices.Add(BatchIndex);
		}
	}
}

EDataValidationResult UPackedMesh::IsDataValid(FDataValidationContext& Context) const
{
	const EDataValidationResult Result = Super::IsDataValid(Context);

	// A validation pass is an explicit action, so it can afford to wait for a part still compiling instead of
	// silently skipping it; this also means both checks below see the finished build.
	const FText PackedMeshName = FText::FromString(GetPathName());
	TArray<int32> MissingMeshBatches;
	PrepareBatchesForValidation(MissingMeshBatches);
	for (int32 BatchIndex : MissingMeshBatches)
	{
		Context.AddWarning(FText::Format(NSLOCTEXT("PackedMesh", "MissingBatchMesh", "Packed mesh '{0}' batch {1} has no part mesh, so it does not render or collide; refreshing from parts keeps it that way."), PackedMeshName, FText::AsNumber(BatchIndex)));
	}

	// A stale bake still renders and collides from the live meshes, so it is reported, not failed.
	TArray<int32> StaleBatches;
	FindStaleBatches(StaleBatches);
	for (int32 BatchIndex : StaleBatches)
	{
		FPackedMeshSourceDigest LiveDigest;
		ComputeSourceDigest(*Batches[BatchIndex].Mesh, LiveDigest);
		const FText PartMeshName = FText::FromString(GetPathNameSafe(Batches[BatchIndex].Mesh));
		const FText ChangedSourceData = FText::FromString(LiveDigest.DescribeDifference(Batches[BatchIndex].SourceDigest));
		Context.AddWarning(FText::Format(NSLOCTEXT("PackedMesh", "StaleBatch", "Packed mesh '{0}' batch {1} is stale: the {3} of part '{2}' changed. It renders from the current part; refresh from parts to update it."), PackedMeshName, FText::AsNumber(BatchIndex), PartMeshName, ChangedSourceData));
	}
	return Result;
}

void UPackedMesh::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	// A force delete or a consolidation repoints the batches at another part mesh, or at none, and reports it as a redirect
	// before freeing the previous part. The global render state recreate around it rebuilds the batch proxies but not their
	// bodies, so the components drawing this packed mesh are told to refresh the batches whose part changed.
	if (PropertyChangedEvent.ChangeType == EPropertyChangeType::Redirected)
	{
		OnRefreshedDelegate.Broadcast(*this, UniqueMaterialSlotNames);
	}
}

void UPackedMesh::PreEditUndo()
{
	Super::PreEditUndo();
	UniqueMaterialSlotNamesBeforeUndo = UniqueMaterialSlotNames;
}

void UPackedMesh::PostEditUndo()
{
	Super::PostEditUndo();

	// The transaction restored the unique materials in place (and the batches with their BuildId, when it spans a rebuild),
	// so the components drawing this packed mesh still hold material caches indexed by the names from before the undo or redo;
	// they re-derive them exactly as after a refresh, or after a rebuild when the BuildId changed. Without a PreEditUndo the
	// names are taken as unchanged, which leaves every cache entry where it is rather than dropping it.
	const TArray<FName> OldUniqueMaterialSlotNames = UniqueMaterialSlotNamesBeforeUndo.Get(UniqueMaterialSlotNames);
	UniqueMaterialSlotNamesBeforeUndo.Reset();
	OnRefreshedDelegate.Broadcast(*this, OldUniqueMaterialSlotNames);
}
#endif // WITH_EDITOR

void UPackedMesh::PostInitProperties()
{
	Super::PostInitProperties();

	// A packed mesh inlined in an entity inherits the entity's overridable serialization, under which only values
	// recorded as overridden survive a save. The batches are baked by code rather than edited through property change
	// events, so the asset opts out and serializes like any other asset.
	if (FOverridableManager* OverridableManager = FOverridableManager::TryGet())
	{
		OverridableManager->Disable(this);
	}
}

void UPackedMesh::Serialize(FArchive& Ar)
{
	Super::Serialize(Ar);

	// The global strip flags are derived from the cooking target when saving and read back when loading.
	// Server-only targets strip audio-visual data, which for a packed mesh is the render-only instance payload.
	FStripDataFlags StripFlags(Ar);
	const bool bStripRenderOnlyData = StripFlags.IsAudioVisualDataStripped();

	// The count leads the payloads so a load whose batches come from somewhere other than this archive, an archetype's for
	// one, cannot read a different number of payloads than the archive holds and desynchronize everything after them.
	int32 NumSerializedBatches = Batches.Num();
	Ar << NumSerializedBatches;
	if (Ar.IsLoading() && NumSerializedBatches != Batches.Num())
	{
		if (NumSerializedBatches < 0)
		{
			Ar.SetError();
			return;
		}

		UE_LOGF(LogPackedMesh, Error, "Packed mesh '%ls': the archive holds the instance data of %d batch(es) but the packed mesh has %d; the instance data is dropped", *GetPathName(), NumSerializedBatches, Batches.Num());
		// A corrupt count can be near MAX_int32, so the reads stop as soon as the archive runs out of data.
		FPackedMeshBatch DiscardedBatch;
		for (int32 BatchIndex = 0; BatchIndex < NumSerializedBatches && !Ar.IsError(); ++BatchIndex)
		{
			DiscardedBatch.SerializeBulkData(Ar, bStripRenderOnlyData);
		}
		return;
	}

	for (FPackedMeshBatch& Batch : Batches)
	{
		Batch.SerializeBulkData(Ar, bStripRenderOnlyData);
	}
}

void UPackedMesh::PostLoad()
{
	Super::PostLoad();
	FixupBatchDescriptors();
}

void UPackedMesh::PostDuplicate(bool bDuplicateForPIE)
{
	Super::PostDuplicate(bDuplicateForPIE);
	FixupBatchDescriptors();
}

void UPackedMesh::FixupBatchDescriptors()
{
	// FBodyInstance keeps its per-channel collision responses in a transient container rebuilt from the serialized
	// array; without this every batch descriptor reverts to its class default responses whenever the owning asset
	// is loaded or duplicated outside PIE, where the wrapper shares the source asset instead of copying it.
	for (FPackedMeshBatch& Batch : Batches)
	{
		Batch.Descriptor.PostLoadFixup(this);
	}
}

namespace UE::SceneGraph::PackedMesh::Private
{
	/** Layout version of the instance payload carried through T3D text; bump it whenever that payload changes. */
	static constexpr int32 TextInstancePayloadVersion = 1;

	static bool HasConsistentInstanceArrays(const FPackedMeshBatch& Batch)
	{
		const int32 NumInstances = Batch.GetNumInstances();
		const int32 NumUnusedTransforms = Batch.TransformPrecision == EPackedMeshTransformPrecision::Compressed ? Batch.FullTransforms.Num() : Batch.CompressedTransforms.Num();
		return NumUnusedTransforms == 0
			&& Batch.HasConsistentCustomData()
			&& Batch.PerInstanceRandomIDs.Num() == NumInstances;
	}

	/** Bytes one element takes through its own operator<<, measured rather than assumed. */
	template<typename ElementType>
	static int64 GetSerializedElementSize()
	{
		static const int64 SerializedElementSize = []()
		{
			TArray<uint8> Bytes;
			FMemoryWriter Writer(Bytes);
			ElementType Element;
			Writer << Element;
			return static_cast<int64>(Bytes.Num());
		}();
		return SerializedElementSize;
	}

	/**
	 * Walks one batch of the payload the way FPackedMeshBatch::SerializeBulkData lays it out, reading only the counts,
	 * and puts the reader back where it was. Loading an array reserves its serialized count before reading a single
	 * element, and a bulk array ensures on a bad element size or count, so a corrupted count has to be caught first.
	 */
	static bool HasArrayCountsWithinPayload(FMemoryReader& Reader)
	{
		const int64 BatchStart = Reader.Tell();
		auto SkipArray = [&Reader](int64 ElementSize) -> bool
		{
			int32 Num = INDEX_NONE;
			Reader << Num;
			if (Reader.IsError() || Num < 0 || Num > (Reader.TotalSize() - Reader.Tell()) / ElementSize)
			{
				return false;
			}
			Reader.Seek(Reader.Tell() + Num * ElementSize);
			return true;
		};
		// TArray::BulkSerialize writes the element size ahead of the count.
		auto SkipBulkArray = [&Reader, &SkipArray](int64 ElementSize) -> bool
		{
			int32 SerializedElementSize = INDEX_NONE;
			Reader << SerializedElementSize;
			return !Reader.IsError() && SerializedElementSize == ElementSize && SkipArray(ElementSize);
		};

		const bool bWithinTransforms = SkipArray(GetSerializedElementSize<FTransform3f>()) && SkipArray(GetSerializedElementSize<FTransform>());
		const bool bWithinCustomData = bWithinTransforms && SkipBulkArray(sizeof(float));
		const bool bWithinPayload = bWithinCustomData && SkipBulkArray(sizeof(float));
		Reader.Seek(BatchStart);
		return bWithinPayload;
	}
}

void UPackedMesh::ExportCustomProperties(FOutputDevice& Out, uint32 Indent)
{
	Super::ExportCustomProperties(Out, Indent);

	// Editor copy, paste and Duplicate go through T3D text, which carries only reflected properties, so the instance
	// arrays SerializeBulkData writes by hand travel as one binary payload. The URL-safe alphabet keeps '/' out of the
	// text, since T3D line parsing reads "//" as the start of a comment.
	FString EncodedPayload;
	{
		TArray<uint8> Payload;
		FMemoryWriter Writer(Payload);
		int32 Version = UE::SceneGraph::PackedMesh::Private::TextInstancePayloadVersion;
		int32 NumBatches = Batches.Num();
		Writer << Version << NumBatches;
		for (FPackedMeshBatch& Batch : Batches)
		{
			Batch.SerializeBulkData(Writer, /*bStripRenderOnlyData=*/false);
		}
		EncodedPayload = FBase64::Encode(Payload, EBase64Mode::UrlSafe);
	}
	// Written in pieces rather than through one format, which would build yet another copy of a payload that can hold
	// the instance data of a large cell.
	Out.Logf(TEXT("%sCustomProperties Instances Payload="), FCString::Spc(Indent));
	Out.Log(EncodedPayload);
	Out.Log(TEXT("\r\n"));
}

void UPackedMesh::ImportCustomProperties(const TCHAR* SourceText, FFeedbackContext* Warn)
{
	Super::ImportCustomProperties(SourceText, Warn);

	if (!FParse::Command(&SourceText, TEXT("Instances")))
	{
		return;
	}

	// The reflected batches were imported from the lines above this one, so the payload fills batches that already
	// exist. BuildId came with them: the copy holds the same bake, as a binary duplicate does. Nothing is broadcast, since
	// a paste imports into an object it has just created, which no component draws yet.
	FString EncodedPayload;
	TArray<uint8> Payload;
	int32 Version = INDEX_NONE;
	int32 NumBatches = INDEX_NONE;
	if (FParse::Value(SourceText, TEXT("Payload="), EncodedPayload) && FBase64::Decode(EncodedPayload, Payload, EBase64Mode::UrlSafe))
	{
		FMemoryReader Reader(Payload);
		Reader << Version << NumBatches;
		if (!Reader.IsError() && Version == UE::SceneGraph::PackedMesh::Private::TextInstancePayloadVersion && NumBatches == Batches.Num())
		{
			bool bConsistent = true;
			for (FPackedMeshBatch& Batch : Batches)
			{
				if (!UE::SceneGraph::PackedMesh::Private::HasArrayCountsWithinPayload(Reader))
				{
					bConsistent = false;
					break;
				}
				Batch.SerializeBulkData(Reader, /*bStripRenderOnlyData=*/false);
				if (Reader.IsError() || !UE::SceneGraph::PackedMesh::Private::HasConsistentInstanceArrays(Batch))
				{
					bConsistent = false;
					break;
				}
			}
			// Bytes left over mean the payload does not describe these batches, even if every batch read back consistently.
			if (bConsistent && Reader.Tell() == Reader.TotalSize())
			{
				// Neither PostLoad nor PostEditImport runs on the entity paste path, so the fixup the binary paths run is done here.
				FixupBatchDescriptors();
				return;
			}
		}
	}

	// A payload that does not match the batches would make the render and physics states index past the arrays, so the
	// copy is left without instances instead.
	UE_LOGF(LogPackedMesh, Warning, "Packed mesh '%ls': the pasted instance data (version %d, %d batches) is malformed or does not match its %d batches; the copy has no instances", *GetPathName(), Version, NumBatches, Batches.Num());
	for (FPackedMeshBatch& Batch : Batches)
	{
		Batch.CompressedTransforms.Empty();
		Batch.FullTransforms.Empty();
		Batch.PerInstanceCustomData.Empty();
		Batch.PerInstanceRandomIDs.Empty();
	}
	FixupBatchDescriptors();
}

void UPackedMesh::GetAssetRegistryTags(FAssetRegistryTagsContext Context) const
{
	Super::GetAssetRegistryTags(Context);

	Context.AddTag(FAssetRegistryTag(NumBatchesTagName, LexToString(Batches.Num()), FAssetRegistryTag::TT_Numerical));
	Context.AddTag(FAssetRegistryTag(NumInstancesTagName, LexToString(GetNumInstances()), FAssetRegistryTag::TT_Numerical));

	TArray<TPair<FName, FString>> Slots;
	Slots.Reserve(UniqueMaterials.Num());
	for (int32 MaterialIndex = 0; MaterialIndex < UniqueMaterials.Num(); ++MaterialIndex)
	{
		const FName SlotName = UniqueMaterialSlotNames.IsValidIndex(MaterialIndex) ? UniqueMaterialSlotNames[MaterialIndex] : NAME_None;
		Slots.Emplace(SlotName, GetPathNameSafe(UniqueMaterials[MaterialIndex]));
	}
	Context.AddTag(FAssetRegistryTag(UniqueMaterialsTagName, EncodeUniqueMaterialsTag(Slots), FAssetRegistryTag::TT_Hidden));
#if WITH_EDITORONLY_DATA
	if (OwnerEntity.IsValid())
	{
		Context.AddTag(FAssetRegistryTag(OwnerEntityTagName, OwnerEntity.ToString(), FAssetRegistryTag::TT_Alphabetical));
	}
#endif // WITH_EDITORONLY_DATA
}

void UPackedMesh::GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize)
{
	Super::GetResourceSizeEx(CumulativeResourceSize);

	// CompressedTransforms, FullTransforms, PerInstanceCustomData and PerInstanceRandomIDs are plain members rather
	// than UPROPERTYs, since neither FTransform3f nor FTransform bulk-serializes. For EstimatedObject/EstimatedTotal
	// the base class already counts them by running an FArchiveCountMem through Serialize, which walks the same
	// arrays through SerializeBulkData; adding them again here would double them. Exclusive is the only mode the
	// base class does nothing for, so it is the only mode that needs the manual addition.
	if (CumulativeResourceSize.GetResourceSizeMode() == EResourceSizeMode::Exclusive)
	{
		for (const FPackedMeshBatch& Batch : Batches)
		{
			CumulativeResourceSize.AddDedicatedSystemMemoryBytes(Batch.CompressedTransforms.GetAllocatedSize());
			CumulativeResourceSize.AddDedicatedSystemMemoryBytes(Batch.FullTransforms.GetAllocatedSize());
			CumulativeResourceSize.AddDedicatedSystemMemoryBytes(Batch.PerInstanceCustomData.GetAllocatedSize());
			CumulativeResourceSize.AddDedicatedSystemMemoryBytes(Batch.PerInstanceRandomIDs.GetAllocatedSize());
		}
	}
}

bool UE::SceneGraph::PackedMesh::ShouldCreateRenderStates(ENetMode NetMode)
{
	return NetMode != NM_DedicatedServer;
}

#if WITH_EDITOR
namespace UE::SceneGraph::PackedMesh::Private
{
	class FDeferredAssetDeleteChange final : public FSwapChange
	{
	public:
		explicit FDeferredAssetDeleteChange(bool bInRestoring)
			: bRestoring(bInRestoring)
		{
		}

		virtual TUniquePtr<FChange> Execute(UObject* Object) override
		{
			if (Object != nullptr)
			{
				UPackage* Package = Object->GetPackage();
				if (bRestoring)
				{
					Object->SetFlags(RF_Public | RF_Standalone);
					FAssetRegistryModule::AssetCreated(Object);
				}
				else
				{
					// Notify Asset Registry before clearing RF_Public: UAssetRegistryImpl::AssetDeleted requires IsAsset() (RF_Public).
					FAssetRegistryModule::AssetDeleted(Object);
					Object->ClearFlags(RF_Public | RF_Standalone);
					if (Package != nullptr)
					{
						Package->MarkPackageDirty();
					}
				}
			}
			return MakeUnique<FDeferredAssetDeleteChange>(!bRestoring);
		}

		virtual FString ToString() const override
		{
			return bRestoring ? TEXT("Restore Deferred-Deleted Packed Mesh") : TEXT("Defer-Delete Packed Mesh");
		}

	private:
		bool bRestoring = true;
	};
}

void UPackedMesh::DeferDeleteEntityOwnedAsset(UObject& Asset, TConstArrayView<const UObject*> IgnoredReferencers)
{
	if (!Asset.HasAnyFlags(RF_Public | RF_Standalone))
	{
		return;
	}

	// Do not delete an entity-owned packed mesh while another live loaded mesh_component (e.g. from entity duplication)
	// still references it.
	for (TObjectIterator<verse::mesh_component> It; It; ++It)
	{
		const verse::mesh_component* MeshComp = *It;
		if (MeshComp != nullptr
			&& !IgnoredReferencers.Contains(MeshComp)
			&& !IgnoredReferencers.Contains(MeshComp->GetOuter())
			&& IsValid(MeshComp)
			&& !MeshComp->HasAnyFlags(RF_ClassDefaultObject))
		{
			if (MeshComp->GetUEAsset() == &Asset)
			{
				return;
			}
		}
	}

	UPackage* Package = Asset.GetPackage();
	const FString PackageName = Package != nullptr ? Package->GetName() : FString();
	const bool bIsPersistentPackage = !PackageName.IsEmpty()
		&& PackageName != TEXT("/Engine/Transient")
		&& !PackageName.StartsWith(TEXT("/Engine/Transient/"))
		&& !PackageName.StartsWith(TEXT("/Temp/"));
	const bool bExistsOnDisk = bIsPersistentPackage && FPackageName::DoesPackageExist(PackageName);

	if (bExistsOnDisk && Package != nullptr)
	{
		// Also guard against unloaded external entities (e.g. duplicated entities on disk) still referencing this package.
		if (IAssetRegistry* AssetRegistry = IAssetRegistry::Get())
		{
			FName OwnerPackageName = NAME_None;
			if (const UPackedMesh* PackedMesh = Cast<UPackedMesh>(&Asset))
			{
				if (PackedMesh->OwnerEntity.IsValid())
				{
					OwnerPackageName = FName(*PackedMesh->OwnerEntity.GetLongPackageName());
				}
			}

			TArray<FName> Referencers;
			AssetRegistry->GetReferencers(Package->GetFName(), Referencers, UE::AssetRegistry::EDependencyCategory::Package);
			for (const FName Referencer : Referencers)
			{
				if (Referencer != Package->GetFName() && Referencer != OwnerPackageName)
				{
					return;
				}
			}
		}
	}

	if (bExistsOnDisk)
	{
		if (GUndo != nullptr)
		{
			GUndo->StoreUndo(&Asset, MakeUnique<UE::SceneGraph::PackedMesh::Private::FDeferredAssetDeleteChange>(/*bInRestoring=*/true));
		}
		// Notify Asset Registry before clearing RF_Public: UAssetRegistryImpl::AssetDeleted requires IsAsset() (RF_Public).
		FAssetRegistryModule::AssetDeleted(&Asset);
		Asset.ClearFlags(RF_Public | RF_Standalone);
		if (Package != nullptr)
		{
			Package->MarkPackageDirty();
		}
	}
	else
	{
		if (bIsPersistentPackage)
		{
			FAssetRegistryModule::AssetDeleted(&Asset);
		}
		Asset.ClearFlags(RF_Public | RF_Standalone);
		Asset.MarkAsGarbage();
		if (Package != nullptr)
		{
			Package->SetDirtyFlag(false);
		}
	}
}
#endif // WITH_EDITOR
