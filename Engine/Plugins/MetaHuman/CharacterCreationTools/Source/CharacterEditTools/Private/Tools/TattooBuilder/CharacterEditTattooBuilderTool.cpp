// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tools/TattooBuilder/CharacterEditTattooBuilderTool.h"

#include "Algo/AnyOf.h"
#include "CharacterEditToolsLog.h"
#include "CharacterTattooBuilderLayerIssues.h"
#include "CharacterTattooBuilderMaterialBinding.h"
#include "CharacterTattooBuilderToolTestHooks.h"
#include "Components/SkinnedMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureRenderTarget2D.h"
#include "HAL/PlatformTime.h"
#include "Hash/CityHash.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/App.h"
#include "Misc/CoreMisc.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopeLock.h"
#include "RHI.h"
#include "Math/Ray.h"
#include "Tasks/Task.h"
#include "Templates/UnrealTemplate.h"
#include "Tools/CharacterEditAssetLock.h"
#include "Tools/TattooBuilder/CharacterTattooBuilderUtils.h"
#include "Tools/TattooBuilder/CharacterTattooBuilderSurfaceData.h"
#include "Tools/TattooBuilder/Compositor/CharacterTattooBuilderGPUCompositor.h"
#include "Tools/TattooBuilder/Compositor/CharacterTattooBuilderStampBuffers.h"
#include "Tools/TattooBuilder/Compositor/CharacterTattooBuilderTransferBuffers.h"
#include "Tools/TattooBuilder/Compositor/ICharacterTattooBuilderCompositor.h"
#include "Tools/TattooBuilder/Core/CharacterTattooBuilderAnchors.h"
#include "Tools/TattooBuilder/Core/CharacterTattooBuilderCompositionPlan.h"
#include "Tools/TattooBuilder/Core/CharacterTattooBuilderLiveGeometry.h"
#include "Tools/TattooBuilder/Core/CharacterTattooBuilderSkinSurface.h"
#include "Tools/TattooBuilder/Core/CharacterTattooBuilderStampFootprint.h"
#include "Tools/TattooBuilder/Core/CharacterTattooBuilderStampProjection.h"
#include "Tools/TattooBuilder/Core/CharacterTattooBuilderTriangleTree.h"
#include "Tools/TattooBuilder/Core/CharacterTattooBuilderUprightFrames.h"
#include "Tools/TattooBuilder/Picking/CharacterTattooBuilderCPUPicker.h"
#include "Tools/TattooBuilder/Picking/CharacterTattooBuilderGPUPicker.h"
#include "Tools/TattooBuilder/Picking/ICharacterTattooBuilderPicker.h"
#include "ContentStreaming.h"
#include "UObject/Package.h"
#include "VectorTypes.h"

#if WITH_EDITOR
#include "AssetCompilingManager.h"
#include "ScopedTransaction.h"
#include "TextureCompiler.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(CharacterEditTattooBuilderTool)

#include <atomic>

#if WITH_EDITORONLY_DATA
#include "RenderCooker/TextureBuildData.h"
#endif

#define LOCTEXT_NAMESPACE "CharacterEditTattooBuilderTool"

/**
 * Viewport-model state: preview and footprint projection jobs, preview slots, footprint failures, transfer inverses, the picker
 * backend choice and the surface data held for the current body. Game thread only: tasks hold FResults, never the runtime itself.
 */
struct FCharacterTattooBuilderViewportRuntime
{
	using FPatchPtr = TSharedPtr<const FCharacterTattooBuilderProjectedPatch>;

	/** A finished viewport projection (preview slot or footprint). */
	struct FResult
	{
		uint64 JobId = 0;
		bool bSucceeded = false;
		bool bCancelled = false;
		FPatchPtr Patch;
		FText Error;
	};

	/** Task results; the only part shared with tasks. */
	struct FResults
	{
		void Push(FResult&& InResult)
		{
			FScopeLock Lock(&Mutex);
			Items.Add(MoveTemp(InResult));
		}

		TArray<FResult> Take()
		{
			FScopeLock Lock(&Mutex);
			return MoveTemp(Items);
		}

		FCriticalSection Mutex;
		TArray<FResult> Items;
	};

	/** A running viewport projection. Slot = the preview slot, NAME_None = a footprint projection (result goes to the projection cache). */
	struct FJob
	{
		FName Slot;
		FString Key;
		uint64 SnapshotRevision = 0;
		TSharedPtr<std::atomic<bool>> bCancel;
		UE::Tasks::FTask Task;
	};

	/** One preview slot (hover ghost, drag): the newest requested key, its job, the newest finished patch and the newest error. */
	struct FSlot
	{
		FString PendingKey;
		uint64 PendingJob = 0;
		FString PatchKey;
		FPatchPtr Patch;
		FText Error;
	};

	TSharedPtr<FResults> Results = MakeShared<FResults>();
	TMap<uint64, FJob> Running;
	uint64 NextJobId = 1;
	TMap<FName, FSlot> Slots;
	/** Footprint build or projection failures by footprint key / CPU projection key (not retried until the snapshot changes). */
	TMap<FString, FText> FootprintFailures;
	/** Transfer inverses (footprints, TraceSkin authoring UV) by surface data path + mapping revision. */
	TMap<FString, TSharedPtr<const FCharacterTattooBuilderTransferInverse>> Inverses;
	/** Authoring-UV lookup of Transfer surfaces (TraceSkin) by surface data path + mapping revision. */
	TMap<FString, TSharedPtr<const struct FCharacterTattooBuilderTransferPointIndex>> PointIndices;
	/** SetPickerBackend override (unset = Config->Quality.PickerBackend) and the backend the current picker was made for. */
	TOptional<ECharacterTattooBuilderBackend> PickerBackendOverride;
	TOptional<ECharacterTattooBuilderBackend> PickerBackend;
	/** Surfaces whose maps were last composited at Quality.InteractiveResolution (Commit renders them again at full resolution). */
	TSet<FName> InteractiveSurfaces;
};

/** Projection jobs, failures, live geometry and skin masks of the stamps. Jobs push results from task threads; the rest is game thread. */
struct FCharacterTattooBuilderStampRuntime
{
	using FPatchPtr = TSharedPtr<const FCharacterTattooBuilderProjectedPatch>;

	struct FJob
	{
		FGuid LayerId;
		FString Key;
		uint64 SnapshotRevision = 0;
		TSharedPtr<std::atomic<bool>> bCancel;
		UE::Tasks::FTask Task;
	};

	struct FResult
	{
		uint64 JobId = 0;
		bool bSucceeded = false;
		bool bCancelled = false;
		FPatchPtr Patch;
		FText Error;
		double Milliseconds = 0.0;
	};

	/** Any thread. */
	void PushResult(FResult&& InResult)
	{
		FScopeLock Lock(&ResultsMutex);
		Results.Add(MoveTemp(InResult));
	}

	/** Game thread. */
	TArray<FResult> TakeResults()
	{
		FScopeLock Lock(&ResultsMutex);
		return MoveTemp(Results);
	}

	FCriticalSection ResultsMutex;
	TArray<FResult> Results;

	/** Game thread from here on. */
	TMap<uint64, FJob> Running;
	/** Results taken from Results, waiting for HandleProjectionDone. */
	TMap<uint64, FResult> Arrived;
	TMap<FGuid, uint64> LatestJobByLayer;
	/** Last projection error per projection key (ProjectionFailed issues). */
	TMap<FString, FText> Failures;
	/**
	 * Projections of the contributing stamps, by projection key: the stack being composited is pinned here so the bounded
	 * projection cache can't evict it (more or bigger stamps than the cache holds would re-project forever). Rebuilt by ResolveStamps.
	 */
	TMap<FString, FPatchPtr> ActivePatches;
	/** Bumped whenever ActivePatches changes outside a synchronous ResolveStamps (live pass, projection completion, reset). */
	uint64 PinGeneration = 0;

	/** The projection of InKey: pinned, else from InCache (null when neither has it). */
	FPatchPtr FindProjection(FCharacterTattooBuilderProjectionCache* InCache, const FString& InKey) const
	{
		if (const FPatchPtr* Active = ActivePatches.Find(InKey))
		{
			return *Active;
		}
		return InCache ? InCache->Find(InKey) : nullptr;
	}
	/** Per surface: why its live geometry is not used (SetSurfaceMesh fallback). */
	TMap<FName, FText> LiveWarnings;
	/**
	 * Per surface: information about its live geometry that is not a fallback (the render order differs from the surface data's
	 * and was remapped). Logged by SetSurfaceMesh, read by GetSurfaceBindingInfo; not part of IsSupported's reason.
	 */
	TMap<FName, FText> LiveInfos;
	/** Per surface: the render binding its live geometry was captured through (FindOrResolveRenderBinding cache entry). */
	TMap<FName, TSharedPtr<const FCharacterTattooBuilderRenderBinding>> RenderBindings;
	/** Boundaries that match between surfaces but are too far apart to join. */
	TArray<FText> SnapshotWarnings;
	/** Per surface: skin triangles in its output UV (final mask). */
	TMap<FName, TSharedPtr<const FCharacterTattooBuilderSkinMaskGeometry>> SkinMasks;
	/**
	 * GPU stamp inputs kept alive between requests, so the GPU compositor's buffer caches (keyed by these objects, weak) hit instead
	 * of re-uploading them per update. Reset with the snapshot (RebuildSkinSnapshot: also on SetBody / SetSurfaceMesh) and on Shutdown.
	 * - StampGeometry: the stamp surface geometry per snapshot surface (FindOrCreate only caches it weakly).
	 * - StampTriangles / TrianglesByContent: the connected-triangle list per projected patch and surface, shared by content. The key is
	 *   the patch address; the weak patch is compared before reuse, so a new patch allocated at the address of a dead one is looked up again.
	 * - StampOccluders / OccludersByContent: the occluders handed to the compositor per projected patch, shared by content.
	 * Content sharing means a new projection whose triangles did not change (depth, a move within the same triangles, a drag back and
	 * forth) reuses the uploaded buffers: the compositor caches them per object.
	 */
	TMap<int32, TSharedPtr<const FCharacterTattooBuilderStampSurfaceGeometry>> StampGeometry;
	struct FStampTriangles
	{
		TWeakPtr<const FCharacterTattooBuilderProjectedPatch> Patch;
		TSharedPtr<const TArray<int32>> List;
	};
	TMap<TPair<const void*, int32>, FStampTriangles> StampTriangles;
	TMap<uint64, TWeakPtr<const TArray<int32>>> TrianglesByContent;
	struct FStampOccluders
	{
		TWeakPtr<const FCharacterTattooBuilderProjectedPatch> Patch;
		TSharedPtr<const FCharacterTattooBuilderStampOccluders> Occluders;
	};
	TMap<const void*, FStampOccluders> StampOccluders;
	TMap<uint64, TWeakPtr<const FCharacterTattooBuilderStampOccluders>> OccludersByContent;
	/** New projections whose occluders were shared with an earlier projection of the same content (tests). */
	uint64 NumOccludersShared = 0;

	/** InNew, or an alive object of InByContent with the same elements (content hash, then a full compare). */
	template <typename ElementType>
	static TSharedPtr<const TArray<ElementType>> ShareByContent(TMap<uint64, TWeakPtr<const TArray<ElementType>>>& InOutByContent, TConstArrayView<ElementType> InElements,
		TFunctionRef<TSharedPtr<const TArray<ElementType>>()> InMakeNew, bool& bOutShared)
	{
		const uint64 Hash = CityHash64(reinterpret_cast<const char*>(InElements.GetData()), InElements.Num() * sizeof(ElementType));
		bOutShared = false;
		if (const TWeakPtr<const TArray<ElementType>>* Found = InOutByContent.Find(Hash))
		{
			if (TSharedPtr<const TArray<ElementType>> Existing = Found->Pin(); Existing && Existing->Num() == InElements.Num()
				&& FMemory::Memcmp(Existing->GetData(), InElements.GetData(), InElements.Num() * sizeof(ElementType)) == 0)
			{
				bOutShared = true;
				return Existing;
			}
		}
		TSharedPtr<const TArray<ElementType>> New = InMakeNew();
		InOutByContent.Add(Hash, New);
		return New;
	}

	/** Drops the entries of dead patches and occluders (once per request). */
	void PruneStampInputs()
	{
		for (auto It = StampTriangles.CreateIterator(); It; ++It)
		{
			if (!It.Value().Patch.IsValid())
			{
				It.RemoveCurrent();
			}
		}
		for (auto It = StampOccluders.CreateIterator(); It; ++It)
		{
			if (!It.Value().Patch.IsValid())
			{
				It.RemoveCurrent();
			}
		}
		for (auto It = OccludersByContent.CreateIterator(); It; ++It)
		{
			if (!It.Value().IsValid())
			{
				It.RemoveCurrent();
			}
		}
		for (auto It = TrianglesByContent.CreateIterator(); It; ++It)
		{
			if (!It.Value().IsValid())
			{
				It.RemoveCurrent();
			}
		}
	}

	void ResetStampInputs()
	{
		StampGeometry.Reset();
		StampTriangles.Reset();
		TrianglesByContent.Reset();
		StampOccluders.Reset();
		OccludersByContent.Reset();
	}

	/** The connected-triangle list of InPatch on InSurface: one object per patch and surface, shared with equal lists. */
	TSharedPtr<const TArray<int32>> FindOrAddTriangles(const FPatchPtr& InPatch, int32 InSurface)
	{
		FStampTriangles& Entry = StampTriangles.FindOrAdd(TPair<const void*, int32>(InPatch.Get(), InSurface));
		if (!Entry.List || Entry.Patch.Pin() != InPatch)
		{
			const TArray<int32>& Triangles = InPatch->ConnectedTriangles[InSurface];
			bool bShared = false;
			Entry.Patch = InPatch;
			Entry.List = ShareByContent<int32>(TrianglesByContent, Triangles, [&Triangles]() { return MakeShared<const TArray<int32>>(Triangles); }, bShared);
		}
		return Entry.List;
	}

	/** The occluders of InPatch, or an alive object with the same positions (content hash, then a full compare). */
	TSharedPtr<const FCharacterTattooBuilderStampOccluders> FindOrAddOccluders(const FPatchPtr& InPatch)
	{
		if (!InPatch->Occluders)
		{
			return nullptr;
		}
		FStampOccluders& Entry = StampOccluders.FindOrAdd(InPatch.Get());
		if (Entry.Occluders && Entry.Patch.Pin() == InPatch)
		{
			return Entry.Occluders;
		}
		const TArray<FVector3f>& Positions = InPatch->Occluders->Positions;
		const uint64 Hash = CityHash64(reinterpret_cast<const char*>(Positions.GetData()), Positions.Num() * sizeof(FVector3f));
		TSharedPtr<const FCharacterTattooBuilderStampOccluders> Shared;
		if (const TWeakPtr<const FCharacterTattooBuilderStampOccluders>* Found = OccludersByContent.Find(Hash))
		{
			const TSharedPtr<const FCharacterTattooBuilderStampOccluders> Existing = Found->Pin();
			if (Existing && Existing->Positions.Num() == Positions.Num()
				&& FMemory::Memcmp(Existing->Positions.GetData(), Positions.GetData(), Positions.Num() * sizeof(FVector3f)) == 0)
			{
				Shared = Existing;
				++NumOccludersShared;
			}
		}
		if (!Shared)
		{
			Shared = InPatch->Occluders;
			OccludersByContent.Add(Hash, Shared);
		}
		Entry.Patch = InPatch;
		Entry.Occluders = Shared;
		return Shared;
	}

	/** The pinned stamp geometry of InSurface (InIndex in the snapshot), rebuilt when the surface's geometry key changed. */
	TSharedPtr<const FCharacterTattooBuilderStampSurfaceGeometry> FindOrAddGeometry(int32 InIndex, const FCharacterTattooBuilderSkinSurface& InSurface)
	{
		TSharedPtr<const FCharacterTattooBuilderStampSurfaceGeometry>& Geometry = StampGeometry.FindOrAdd(InIndex);
		const UCharacterTattooBuilderSurfaceData* Data = InSurface.Data.Get();
		const FString* Key = !InSurface.GeometryKey.IsEmpty() ? &InSurface.GeometryKey : (Data ? &Data->GeometryRevision : nullptr);
		if (!Geometry || !Key || Geometry->Key != *Key)
		{
			Geometry = FCharacterTattooBuilderStampSurfaceGeometry::FindOrCreate(InSurface);
		}
		return Geometry;
	}
	/** Per surface: bHasContent of the last submitted contributions (skipped surfaces keep it; an older completion may be cancelled). */
	TMap<FName, bool> SubmittedHasContent;
	uint64 NextJobId = 1;
};

#if WITH_DEV_AUTOMATION_TESTS
namespace UE::CharacterEditTools::Tattoo::ToolTestHooks
{
	FObserver*& GetObserver()
	{
		static FObserver* Observer = nullptr;
		return Observer;
	}
}
#endif

namespace UE::CharacterEditTools::Tattoo::Private
{

	/** Refusal message of a declared function whose behaviour is not implemented yet. */
	FText NotAvailableYet(const TCHAR* InFunctionName)
	{
		return FText::Format(LOCTEXT("NotAvailableYet", "{0} is not available yet (S3/S4/S5)."), FText::FromString(InFunctionName));
	}

	/** Refusal message of a declared function whose behaviour is not implemented yet; InMissingPart names what is missing. */
	FText NotAvailableYetInLane(const TCHAR* InFunctionName, const TCHAR* InMissingPart)
	{
		return FText::Format(LOCTEXT("NotAvailableYetInLane", "{0} is not available yet ({1})."), FText::FromString(InFunctionName), FText::FromString(InMissingPart));
	}

	/** OnStampPreviewReadyNative slot fired when footprint projections landed (the canvases redraw). */
	const FName FootprintsSlot = TEXT("Footprints");

	FText NoSuchLayer(const FGuid& InLayerId)
	{
		return FText::Format(LOCTEXT("NoSuchLayer", "There is no tattoo layer with Id {0}."), FText::FromString(InLayerId.ToString(EGuidFormats::DigitsWithHyphens)));
	}

	/**
	 * InFormat, or Float16 when this RHI can't write the Compact8 maps: the coverage map (R8) is written through a typed UAV, the
	 * colour map through an R8G8B8A8 transient. Without a renderer the formats don't matter (CPU uploads), so Compact8 stays.
	 */
	ECharacterTattooBuilderOutputFormat ResolveOutputFormat(ECharacterTattooBuilderOutputFormat InFormat)
	{
		if (InFormat != ECharacterTattooBuilderOutputFormat::Compact8 || !FApp::CanEverRender()
			|| (RHIIsTypedUAVStoreSupported(PF_G8) && RHIIsTypedUAVStoreSupported(PF_R8G8B8A8)))
		{
			return InFormat;
		}
		static bool bLogged = false;
		if (!bLogged)
		{
			bLogged = true;
			UE_LOGF(LogCharacterEditTools, Log, "Tattoo builder: this RHI has no typed UAV stores of R8/R8G8B8A8; the tattoo maps use Float16 instead of Compact8");
		}
		return ECharacterTattooBuilderOutputFormat::Float16;
	}

	/**
	 * A persistent output map, created once (live) or per bake. Float16: RGBA16F with a UAV (colour and coverage alike). Compact8:
	 * colour = R8G8B8A8 sRGB without a UAV (the compositor resolves into a UNORM transient and copies), coverage = R8 (PF_G8) with a
	 * UAV. Not RTF_RGBA8_SRGB: that is B8G8R8A8, whose transient would need B8G8R8A8 typed UAV stores.
	 */
	UTextureRenderTarget2D* MakeOutputTarget(UObject* InOuter, int32 InResolution, bool bInColor, ECharacterTattooBuilderOutputFormat InFormat)
	{
		UTextureRenderTarget2D* Target = NewObject<UTextureRenderTarget2D>(InOuter, NAME_None, RF_Transient);
		Target->bAutoGenerateMips = false;
		Target->ClearColor = FLinearColor::Transparent;
		Target->AddressX = TA_Clamp;
		Target->AddressY = TA_Clamp;
		if (InFormat == ECharacterTattooBuilderOutputFormat::Compact8 && bInColor)
		{
			Target->bCanCreateUAV = false;
			Target->InitCustomFormat(InResolution, InResolution, PF_R8G8B8A8, /*bInForceLinearGamma*/ false);
		}
		else
		{
			Target->RenderTargetFormat = InFormat == ECharacterTattooBuilderOutputFormat::Compact8 ? RTF_R8 : RTF_RGBA16f;
			Target->bCanCreateUAV = true;
			Target->InitAutoFormat(InResolution, InResolution);
		}
		Target->UpdateResourceImmediate(/*bClearRenderTarget*/ true);
		return Target;
	}

	/**
	 * Height / width of the artwork: the source size in the editor, else the platform data size,
	 * else square. GetSizeX/Y read the platform data, which is empty without a renderer (-nullrhi) and while the texture compiles.
	 */
	double GetArtworkAspect(TNotNull<const UTexture2D*> InArtwork)
	{
#if WITH_EDITORONLY_DATA
		if (InArtwork->GetPartial<FTextureBuildData>().Source.IsValid() && InArtwork->GetPartial<FTextureBuildData>().Source.GetSizeX() > 0 && InArtwork->GetPartial<FTextureBuildData>().Source.GetSizeY() > 0)
		{
			return double(InArtwork->GetPartial<FTextureBuildData>().Source.GetSizeY()) / double(InArtwork->GetPartial<FTextureBuildData>().Source.GetSizeX());
		}
#endif
		const int32 SizeX = InArtwork->GetSizeX();
		const int32 SizeY = InArtwork->GetSizeY();
		return SizeX > 0 && SizeY > 0 ? double(SizeY) / double(SizeX) : 1.0;
	}

	/** A new visible UV layer named after its artwork. */
	FCharacterTattooBuilderLayer MakeUVLayer(TNotNull<UTexture2D*> InArtwork, const FCharacterTattooBuilderUVPlacement& InPlacement, bool bInMatchTextureAspect)
	{
		FCharacterTattooBuilderLayer Layer;
		Layer.Id = FGuid::NewGuid();
		Layer.Name = InArtwork->GetName();
		Layer.Kind = ECharacterTattooBuilderLayerKind::UV;
		Layer.Artwork = InArtwork;
		Layer.UV = InPlacement;
		if (bInMatchTextureAspect)
		{
			// Prototype TattooSkinSession.cpp: height follows the texture aspect.
			Layer.UV.Size.Y = Layer.UV.Size.X * GetArtworkAspect(InArtwork);
		}
		return Layer;
	}

	/** Whether InIssues leave InLayer out of the composite: a stamp with an issue, or a UV layer whose issue is on its own surface. */
	bool IsLeftOutByIssue(const FCharacterTattooBuilderLayer& InLayer, const TMap<FGuid, FCharacterTattooBuilderLayerIssue>& InIssues)
	{
		const FCharacterTattooBuilderLayerIssue* Issue = InIssues.Find(InLayer.Id);
		return Issue && (InLayer.Kind == ECharacterTattooBuilderLayerKind::Stamp || Issue->Surface == InLayer.UV.Surface);
	}

	/** Whether the artwork can be sampled at full quality now: compiled (not the default placeholder) and fully streamed in. */
	bool IsArtworkReady(TNotNull<UTexture2D*> InArtwork)
	{
#if WITH_EDITOR
		// While the texture compiler builds the artwork, its resource is the default placeholder.
		if (InArtwork->IsDefaultTexture())
		{
			return false;
		}
#endif
		return InArtwork->GetResource() != nullptr && InArtwork->IsFullyStreamedIn();
	}

	/** Whether the artwork can be sampled now; otherwise asks the streamer for every mip (and waits when asked to). */
	bool PrepareArtwork(TNotNull<UTexture2D*> InArtwork, bool bInWait)
	{
		const auto IsReady = [InArtwork]()
		{
			return IsArtworkReady(InArtwork);
		};
		if (IsReady())
		{
			return true;
		}
		InArtwork->SetForceMipLevelsToBeResident(30.f);
		if (bInWait)
		{
#if WITH_EDITOR
			if (InArtwork->IsDefaultTexture())
			{
				UTexture* const Texture = InArtwork;
				FTextureCompilingManager::Get().FinishCompilation(MakeArrayView(&Texture, 1));
			}
#endif
			InArtwork->WaitForStreaming();
			return IsReady();
		}
		return false;
	}

	/** The surface data of InSurface for InBodyId (SurfaceData[Body], else the "" fallback), or null when there is none. */
	const UCharacterTattooBuilderSurfaceData* FindSurfaceData(const FCharacterTattooBuilderSurfaceConfig& InSurface, FName InBodyId)
	{
		const UCharacterTattooBuilderSurfaceData* SurfaceData = InSurface.SurfaceData.FindRef(InBodyId);
		return SurfaceData ? SurfaceData : InSurface.SurfaceData.FindRef(NAME_None).Get();
	}

	/** The config's stamp projection mode is the projector-depth GPU pass. */
	bool IsGPUStampMode(TNotNull<const UCharacterTattooBuilderConfig*> InConfig)
	{
		return InConfig->Quality.StampProjection == TEXT("GPU");
	}

	/** Projection identity of a stamp in the current mode (the GPU mode's inputs differ from the CPU patches). */
	FString MakeProjectionKey(const FCharacterTattooBuilderStamp& InStamp, const FCharacterTattooBuilderSkinSnapshot& InSnapshot, TNotNull<const UCharacterTattooBuilderConfig*> InConfig)
	{
		return FCharacterTattooBuilderStampProjection::MakeKey(InStamp, InSnapshot.Revision) + (IsGPUStampMode(InConfig) ? TEXT("-gpu") : TEXT("-cpu"));
	}

	/**
	 * Layer issues of InState on InBodyId: the UV guard, then the stamps: UnresolvedAnchor when the anchor does not resolve on
	 * InSnapshot (hidden stamps too: their correspondence must stay valid), ProjectionFailed when the contributing stamp's current
	 * projection key has a recorded failure (InFailures). A stamp's issue surface is its anchor surface. The UV guard samples at the
	 * surfaces' map sizes (InSamplingResolutions for maps made at another size, else the InOutputSettings overrides).
	 */
	void ComputeLayerIssues(const FCharacterTattooBuilderState& InState, TNotNull<const UCharacterTattooBuilderConfig*> InConfig, FName InBodyId,
		const FCharacterTattooBuilderSkinSnapshot* InSnapshot, const TMap<FString, FText>* InFailures,
		const TMap<FName, FCharacterTattooBuilderOutputSettings>& InOutputSettings, TMap<FGuid, FCharacterTattooBuilderLayerIssue>& OutIssues,
		const TMap<FName, int32>* InSamplingResolutions = nullptr)
	{
		OutIssues.Reset();
		UE::CharacterEditTools::Tattoo::ComputeUVLayerIssues(InState, InConfig,
			[InBodyId](const FCharacterTattooBuilderSurfaceConfig& InSurface)
			{
				return FindSurfaceData(InSurface, InBodyId);
			},
			OutIssues, &InOutputSettings, InSamplingResolutions);

		for (const FCharacterTattooBuilderLayer& Layer : InState.Layers)
		{
			if (Layer.Kind != ECharacterTattooBuilderLayerKind::Stamp)
			{
				continue;
			}
			FCharacterTattooBuilderLayerIssue Issue;
			Issue.LayerId = Layer.Id;
			Issue.Surface = Layer.Stamp.Anchor.Surface;
			FText Reason;
			if (!InSnapshot)
			{
				Issue.Issue = ECharacterTattooBuilderLayerIssueReason::UnresolvedAnchor;
				Reason = FText::Format(LOCTEXT("NoSkinGeometry", "{0} has no skin geometry on body '{1}'."), FText::FromName(Layer.Stamp.Anchor.Surface), FText::FromName(InBodyId));
			}
			else if (!UE::CharacterEditTools::Tattoo::Anchors::Resolve(*InSnapshot, Layer.Stamp.Anchor, Reason))
			{
				Issue.Issue = ECharacterTattooBuilderLayerIssueReason::UnresolvedAnchor;
			}
			else if (const FText* Failure = InFailures && Layer.Contributes() ? InFailures->Find(MakeProjectionKey(Layer.Stamp, *InSnapshot, InConfig)) : nullptr)
			{
				Issue.Issue = ECharacterTattooBuilderLayerIssueReason::ProjectionFailed;
				Reason = *Failure;
			}
			if (Issue.Issue != ECharacterTattooBuilderLayerIssueReason::None)
			{
				Issue.Message = FText::Format(LOCTEXT("StampIssue", "Stamp layer {0} is not rendered: {1}"), Layer.Describe(), Reason);
				OutIssues.Add(Layer.Id, MoveTemp(Issue));
			}
		}
	}

	/** Runs one projection of InLayer on InSnapshot in the config's mode. */
	bool RunProjection(const FCharacterTattooBuilderSkinSnapshot& InSnapshot, const FCharacterTattooBuilderLayer& InLayer, TNotNull<const UCharacterTattooBuilderConfig*> InConfig,
		TFunctionRef<bool()> InCancel, FCharacterTattooBuilderProjectedPatch& OutPatch, FText& OutError)
	{
		const bool bCPU = !IsGPUStampMode(InConfig);
		return FCharacterTattooBuilderStampProjection::Project(InSnapshot, InLayer, InConfig->Limits.MaxStampTriangles, /*bInBuildPatches*/ bCPU,
			/*bInExactOcclusion*/ bCPU, InCancel, OutPatch, OutError);
	}

#if WITH_DEV_AUTOMATION_TESTS
	/** Test observer (null unless a test installed one; compiled out without WITH_DEV_AUTOMATION_TESTS). */
	UE::CharacterEditTools::Tattoo::ToolTestHooks::FObserver* GetTestObserver()
	{
		return UE::CharacterEditTools::Tattoo::ToolTestHooks::GetObserver();
	}
#endif

	/** Stamp default depth: clamp(max(w, h) * DepthRatio, DepthClamp), rounded to 1e-10 (prototype). */
	float StampDepthForSize(const FVector2D& InSizeCm, const FCharacterTattooBuilderLimits& InLimits)
	{
		const double Depth = FMath::Clamp(FMath::Max(InSizeCm.X, InSizeCm.Y) * InLimits.DepthRatio, double(InLimits.DepthClampCm.X), double(InLimits.DepthClampCm.Y));
		return static_cast<float>(FMath::RoundToDouble(Depth * 1e10) / 1e10);
	}

	/** Prototype TattooStampTransform::ClampRatio: InSize * InFactor with the factor limited so both axes stay inside InRange. */
	FVector2D ClampRatio(const FVector2D& InSize, double InFactor, const FVector2f& InRange)
	{
		const double Low = InRange.X / FMath::Max(1e-12, InSize.GetMin());
		const double High = InRange.Y / FMath::Max(1e-12, InSize.GetMax());
		return InSize * (Low <= High ? FMath::Clamp(InFactor, Low, High) : Low);
	}

	/** The skin point at authoring UV InUV of InSurface (through InTransferData on Transfer surfaces); false off the skin. */
	bool GetSkinPointAtUV(const FCharacterTattooBuilderSkinSnapshot& InSnapshot, const UCharacterTattooBuilderSurfaceData* InTransferData, FName InSurface,
		const FVector2D& InUV, FVector3d& OutPoint)
	{
		FCharacterTattooBuilderSurfaceAnchor Anchor;
		FText AnchorError;
		if (!UE::CharacterEditTools::Tattoo::Anchors::MakeFromUV(InSnapshot, InTransferData, InSurface, InUV, Anchor, AnchorError))
		{
			return false;
		}
		OutPoint = InSnapshot.Surfaces[InSnapshot.FindSurface(InSurface)]->PointAt(Anchor.Triangle, FVector3d(Anchor.Barycentric));
		return true;
	}

	/** A skin point and its derivatives per authoring UV unit (ConvertLayer). */
	struct FUVSurfaceFrame
	{
		FVector3d Point = FVector3d::ZeroVector;
		FVector3d DU = FVector3d::ZeroVector;
		FVector3d DV = FVector3d::ZeroVector;
	};

	/**
	 * The frame at InUV from one-sided differences. With both sides on the skin the shorter derivative wins: a step that crosses a UV seam lands on
	 * another island far away on the skin, which shows as a much longer derivative.
	 */
	bool MakeUVSurfaceFrame(const FCharacterTattooBuilderSkinSnapshot& InSnapshot, const UCharacterTattooBuilderSurfaceData* InTransferData, FName InSurface,
		const FVector2D& InUV, FUVSurfaceFrame& OutFrame)
	{
		if (!GetSkinPointAtUV(InSnapshot, InTransferData, InSurface, InUV, OutFrame.Point))
		{
			return false;
		}
		constexpr double Step = 1e-3;
		const auto MakeDerivative = [&InSnapshot, InTransferData, InSurface, &InUV, &OutFrame](const FVector2D& InAxis, FVector3d& OutDerivative)
		{
			FVector3d Forward = FVector3d::ZeroVector;
			FVector3d Backward = FVector3d::ZeroVector;
			const bool bForward = GetSkinPointAtUV(InSnapshot, InTransferData, InSurface, InUV + InAxis * Step, Forward);
			const bool bBackward = GetSkinPointAtUV(InSnapshot, InTransferData, InSurface, InUV - InAxis * Step, Backward);
			if (!bForward && !bBackward)
			{
				return false;
			}
			const FVector3d ForwardDerivative = (Forward - OutFrame.Point) / Step;
			const FVector3d BackwardDerivative = (OutFrame.Point - Backward) / Step;
			const bool bUseForward = bForward && (!bBackward || ForwardDerivative.SizeSquared() <= BackwardDerivative.SizeSquared());
			OutDerivative = bUseForward ? ForwardDerivative : BackwardDerivative;
			return true;
		};
		return MakeDerivative(FVector2D(1.0, 0.0), OutFrame.DU) && MakeDerivative(FVector2D(0.0, 1.0), OutFrame.DV);
	}

	/** InVector without its component along the unit InNormal. */
	FVector3d ProjectOnPlane(const FVector3d& InVector, const FVector3d& InNormal)
	{
		return InVector - InNormal * InVector.Dot(InNormal);
	}

	/** The CPU-mode projection key of a stamp (patches per surface: footprints, previews, layer under a trace). */
	FString MakeCPUProjectionKey(const FCharacterTattooBuilderStamp& InStamp, const FCharacterTattooBuilderSkinSnapshot& InSnapshot)
	{
		return FCharacterTattooBuilderStampProjection::MakeKey(InStamp, InSnapshot.Revision) + TEXT("-cpu");
	}

	/** Cache key of a surface data's transfer (path + mapping revision + size). */
	FString MakeTransferKey(TNotNull<const UCharacterTattooBuilderSurfaceData*> InData)
	{
		return FString::Printf(TEXT("%s|%s|%d"), *InData->GetPathName(), *InData->MappingRevision, InData->TransferTargetUVs.Num());
	}

	/** Barycentric of InPoint in the 2D triangle (InA, InB, InC); false when degenerate. */
	bool Barycentric2D(const FVector2d& InPoint, const FVector2d& InA, const FVector2d& InB, const FVector2d& InC, FVector3d& OutWeights)
	{
		using UE::Geometry::Orient;
		const double Det = Orient(InA, InB, InC);
		if (FMath::Abs(Det) < 1e-18)
		{
			return false;
		}
		const double W0 = Orient(InPoint, InB, InC) / Det;
		const double W1 = Orient(InA, InPoint, InC) / Det;
		OutWeights = FVector3d(W0, W1, 1.0 - W0 - W1);
		return true;
	}

	/** Clamps barycentric noise of a ray hit into the triangle and renormalizes. */
	FVector ClampBarycentric(const FVector& InBarycentric)
	{
		FVector Result(FMath::Max(0.0, InBarycentric.X), FMath::Max(0.0, InBarycentric.Y), FMath::Max(0.0, InBarycentric.Z));
		const double Sum = Result.X + Result.Y + Result.Z;
		return Sum > 0.0 ? Result / Sum : FVector(1.0 / 3.0);
	}
}

/** UV0 -> authoring UV of a Transfer surface (prototype inverse lookup; a triangle tree over the transfer target triangles). Immutable. */
struct FCharacterTattooBuilderTransferPointIndex
{
	explicit FCharacterTattooBuilderTransferPointIndex(TNotNull<const UCharacterTattooBuilderSurfaceData*> InData)
	{
		const int32 NumTriangles = FMath::Min(InData->TransferSourceUVs.Num(), InData->TransferTargetUVs.Num()) / 3;
		Source.Reserve(NumTriangles * 3);
		Target.Reserve(NumTriangles * 3);
		for (int32 Corner = 0; Corner < NumTriangles * 3; ++Corner)
		{
			Target.Add(FVector2d(InData->TransferTargetUVs[Corner]));
			Source.Add(FVector2d(InData->TransferSourceUVs[Corner]));
		}
		Index.Build(Target, /*InIndices*/ {});
	}

	/** The authoring UV of InUV0 (first containing transfer triangle in index order), or false when the transfer doesn't cover it. */
	bool Map(const FVector2D& InUV0, FVector2D& OutAuthoring) const
	{
		TArray<int32> Candidates;
		Index.Query(FVector2d(InUV0) - FVector2d(1e-9), FVector2d(InUV0) + FVector2d(1e-9), Candidates);
		for (const int32 Triangle : Candidates)
		{
			FVector3d W;
			if (UE::CharacterEditTools::Tattoo::Private::Barycentric2D(FVector2d(InUV0), Target[Triangle * 3], Target[Triangle * 3 + 1], Target[Triangle * 3 + 2], W)
				&& W.X >= -1e-9 && W.Y >= -1e-9 && W.Z >= -1e-9)
			{
				OutAuthoring = Source[Triangle * 3] * W.X + Source[Triangle * 3 + 1] * W.Y + Source[Triangle * 3 + 2] * W.Z;
				return true;
			}
		}
		return false;
	}

	TArray<FVector2d> Source;
	TArray<FVector2d> Target;
	FCharacterTattooBuilderTriangleTree Index;
};

namespace UE::CharacterEditTools::Tattoo::Private
{
	/**
	 * Compositor completions arrive as game-thread tasks, and FlushRenderingCommands pumps game-thread tasks, so a completion can
	 * run inside the tool's own flush. Its outward broadcasts (OnOutputsUpdated) wait until the outermost tool flush returns, so a handler that
	 * calls WaitForIdle or GenerateOutputs never flushes recursively; WaitForIdle reached inside a tool flush returns at once.
	 */
	static int32 GTattooToolFlushDepth = 0;
	static TArray<TFunction<void()>> GTattooToolDeferredBroadcasts;

	bool IsInTattooToolFlush()
	{
		return GTattooToolFlushDepth > 0;
	}

	void DeferTattooToolBroadcast(TFunction<void()>&& InBroadcast)
	{
		check(IsInGameThread());
		GTattooToolDeferredBroadcasts.Add(MoveTemp(InBroadcast));
	}

	/** InCompositor.Flush(), then (outermost only) the broadcasts its completions deferred. */
	void FlushTattooCompositor(ICharacterTattooBuilderCompositor& InCompositor)
	{
		check(IsInGameThread());
		++GTattooToolFlushDepth;
		InCompositor.Flush();
		--GTattooToolFlushDepth;
		while (GTattooToolFlushDepth == 0 && !GTattooToolDeferredBroadcasts.IsEmpty())
		{
			TArray<TFunction<void()>> Pending = MoveTemp(GTattooToolDeferredBroadcasts);
			GTattooToolDeferredBroadcasts.Reset();
			for (TFunction<void()>& Broadcast : Pending)
			{
				Broadcast();
			}
		}
	}

	/** The transfer inverse of InData (cached per surface data and mapping revision). */
	TSharedPtr<const FCharacterTattooBuilderTransferInverse> FindOrCreateInverse(FCharacterTattooBuilderViewportRuntime& InOutRuntime,
		TNotNull<const UCharacterTattooBuilderSurfaceData*> InData)
	{
		const FString Key = MakeTransferKey(InData);
		if (const TSharedPtr<const FCharacterTattooBuilderTransferInverse>* Found = InOutRuntime.Inverses.Find(Key))
		{
			return *Found;
		}
		return InOutRuntime.Inverses.Add(Key, MakeShared<FCharacterTattooBuilderTransferInverse>(InData));
	}

	TSharedPtr<const FCharacterTattooBuilderTransferPointIndex> FindOrCreatePointIndex(FCharacterTattooBuilderViewportRuntime& InOutRuntime,
		TNotNull<const UCharacterTattooBuilderSurfaceData*> InData)
	{
		const FString Key = MakeTransferKey(InData);
		if (const TSharedPtr<const FCharacterTattooBuilderTransferPointIndex>* Found = InOutRuntime.PointIndices.Find(Key))
		{
			return *Found;
		}
		return InOutRuntime.PointIndices.Add(Key, MakeShared<FCharacterTattooBuilderTransferPointIndex>(InData));
	}

	/** Cancels every running viewport projection (results of cancelled jobs are dropped). */
	void CancelViewportJobs(FCharacterTattooBuilderViewportRuntime& InOutRuntime)
	{
		for (TPair<uint64, FCharacterTattooBuilderViewportRuntime::FJob>& Pair : InOutRuntime.Running)
		{
			Pair.Value.bCancel->store(true);
		}
		InOutRuntime.Running.Reset();
		for (TPair<FName, FCharacterTattooBuilderViewportRuntime::FSlot>& Pair : InOutRuntime.Slots)
		{
			Pair.Value.PendingKey.Reset();
			Pair.Value.PendingJob = 0;
		}
	}

	/** Launches the CPU projection of InLayer (patches per surface) off the game thread under InSlot (NAME_None = footprint job). */
	uint64 LaunchViewportProjection(FCharacterTattooBuilderViewportRuntime& InOutRuntime, FName InSlot, const FString& InKey, uint64 InSnapshotRevision,
		const TSharedPtr<const FCharacterTattooBuilderSkinSnapshot>& InSnapshot, const FCharacterTattooBuilderLayer& InLayer, int32 InMaxTriangles)
	{
		const uint64 JobId = InOutRuntime.NextJobId++;
		FCharacterTattooBuilderViewportRuntime::FJob& Job = InOutRuntime.Running.Add(JobId);
		Job.Slot = InSlot;
		Job.Key = InKey;
		Job.SnapshotRevision = InSnapshotRevision;
		Job.bCancel = MakeShared<std::atomic<bool>>(false);

		const TSharedPtr<FCharacterTattooBuilderViewportRuntime::FResults> Results = InOutRuntime.Results;
		const TSharedPtr<std::atomic<bool>> bCancel = Job.bCancel;
		const TSharedPtr<const FCharacterTattooBuilderSkinSnapshot> Snapshot = InSnapshot;
		Job.Task = UE::Tasks::Launch(UE_SOURCE_LOCATION, [Results, bCancel, Snapshot, Layer = InLayer, JobId, InMaxTriangles]()
		{
			FCharacterTattooBuilderViewportRuntime::FResult Result;
			Result.JobId = JobId;
			TSharedPtr<FCharacterTattooBuilderProjectedPatch> Patch = MakeShared<FCharacterTattooBuilderProjectedPatch>();
			Result.bSucceeded = FCharacterTattooBuilderStampProjection::Project(*Snapshot, Layer, InMaxTriangles, /*bInBuildPatches*/ true, /*bInExactOcclusion*/ true,
				[&bCancel]() { return bCancel->load(); }, *Patch, Result.Error);
			Result.bCancelled = bCancel->load();
			if (Result.bSucceeded)
			{
				Result.Patch = MoveTemp(Patch);
			}
			Results->Push(MoveTemp(Result));
		});
		return JobId;
	}

	/**
	 * Applies the finished viewport projections: footprint patches go to InOutCache (CPU key) or the failures, preview patches to their slot
	 * when they are still its newest request (stale results are dropped). Broadcasts InOnReady per slot that changed ("Footprints" for
	 * footprint patches). Game thread.
	 */
	void DrainViewportJobs(FCharacterTattooBuilderViewportRuntime& InOutRuntime, FCharacterTattooBuilderProjectionCache* InOutCache, uint64 InSnapshotRevision,
		const TMulticastDelegate<void(FName)>& InOnReady)
	{
		TSet<FName> Ready;
		for (FCharacterTattooBuilderViewportRuntime::FResult& Result : InOutRuntime.Results->Take())
		{
			FCharacterTattooBuilderViewportRuntime::FJob Job;
			if (!InOutRuntime.Running.RemoveAndCopyValue(Result.JobId, Job) || Result.bCancelled || Job.SnapshotRevision != InSnapshotRevision)
			{
				continue;
			}
			if (Job.Slot.IsNone())
			{
				if (Result.bSucceeded && InOutCache)
				{
					InOutCache->Add(Job.Key, Result.Patch);
				}
				else if (!Result.bSucceeded)
				{
					InOutRuntime.FootprintFailures.Add(Job.Key, Result.Error);
				}
				Ready.Add(FootprintsSlot);
				continue;
			}
			FCharacterTattooBuilderViewportRuntime::FSlot& Slot = InOutRuntime.Slots.FindOrAdd(Job.Slot);
			if (Slot.PendingJob != Result.JobId)
			{
				// test_stamp_hover: a result of an older request never replaces the newest one.
				continue;
			}
			Slot.PendingJob = 0;
			Slot.PendingKey.Reset();
			if (Result.bSucceeded)
			{
				Slot.PatchKey = Job.Key;
				Slot.Patch = Result.Patch;
				Slot.Error = FText::GetEmpty();
			}
			else
			{
				Slot.PatchKey.Reset();
				Slot.Patch.Reset();
				Slot.Error = Result.Error;
			}
			Ready.Add(Job.Slot);
		}
		for (const FName Slot : Ready)
		{
			InOnReady.Broadcast(Slot);
		}
	}

	/**
	 * Posed preview mesh of a projected stamp: per patch triangle the surface triangle it was cut from, the barycentric of each corner in
	 * that triangle's UV0, then the picker's posed point and normal (reference/bind pose of the snapshot when the picker has none) plus
	 * normal * InOffsetCm. False when the patch does not map onto its surfaces.
	 */
	bool BuildPreviewMesh(const FCharacterTattooBuilderProjectedPatch& InPatch, const FCharacterTattooBuilderSkinSnapshot& InSnapshot, const ICharacterTattooBuilderPicker* InPicker,
		float InOffsetCm, const FString& InKey, UCharacterEditTattooBuilderTool::FStampPreviewMesh& OutMesh)
	{
		OutMesh = UCharacterEditTattooBuilderTool::FStampPreviewMesh();
		OutMesh.Key = InKey;
		OutMesh.PoseKey = InPicker ? InPicker->GetPoseKey() : 0;
		for (int32 SurfaceIndex = 0; SurfaceIndex < InPatch.PerSurface.Num() && SurfaceIndex < InSnapshot.Surfaces.Num(); ++SurfaceIndex)
		{
			const TSharedPtr<const FCharacterTattooBuilderStampPatch>& Patch = InPatch.PerSurface[SurfaceIndex];
			if (!Patch)
			{
				continue;
			}
			const FCharacterTattooBuilderSkinSurface& Surface = *InSnapshot.Surfaces[SurfaceIndex];
			const UCharacterTattooBuilderSurfaceData& Data = *Surface.Data;
			const int32 NumTriangles = Patch->TargetUVs.Num() / 3;
			if (Patch->SurfaceTriangles.Num() != NumTriangles || Patch->ProjectorCorners.Num() != Patch->TargetUVs.Num())
			{
				return false;
			}
			for (int32 Triangle = 0; Triangle < NumTriangles; ++Triangle)
			{
				const int32 Source = Patch->SurfaceTriangles[Triangle];
				if (Source < 0 || Source >= Data.GetNumTriangles())
				{
					return false;
				}
				const FVector2d A(Data.UV0s[Data.Indices[Source * 3]]);
				const FVector2d B(Data.UV0s[Data.Indices[Source * 3 + 1]]);
				const FVector2d C(Data.UV0s[Data.Indices[Source * 3 + 2]]);
				for (int32 Corner = 0; Corner < 3; ++Corner)
				{
					FVector3d Weights;
					if (!Barycentric2D(FVector2d(Patch->TargetUVs[Triangle * 3 + Corner]), A, B, C, Weights))
					{
						return false;
					}
					const FVector Barycentric = ClampBarycentric(FVector(Weights));
					ICharacterTattooBuilderPicker::FPosedPoint PosedPoint;
					if (!InPicker || !InPicker->GetPosedPoint({ Surface.Surface, Source, Barycentric }, PosedPoint))
					{
						PosedPoint.Position = Surface.PointAt(Source, FVector3d(Barycentric));
						PosedPoint.Normal = FVector::ZeroVector;
						for (int32 Vertex = 0; Vertex < 3; ++Vertex)
						{
							PosedPoint.Normal += Surface.UnitNormals[Data.Indices[Source * 3 + Vertex]] * Barycentric[Vertex];
						}
						PosedPoint.Normal = PosedPoint.Normal.GetSafeNormal();
					}
					const FVector4f& Projector = Patch->ProjectorCorners[Triangle * 3 + Corner];
					OutMesh.Positions.Add(FVector3f(PosedPoint.Position + PosedPoint.Normal * InOffsetCm));
					OutMesh.Normals.Add(FVector3f(PosedPoint.Normal));
					OutMesh.ArtworkUVs.Add(FVector2f(Projector.X, Projector.Y));
					OutMesh.Facing.Add(Projector.W);
				}
			}
		}
		return true;
	}
}

// ---------------- Lifecycle ----------------

void UCharacterEditTattooBuilderTool::Initialize(const FCharacterTattooBuilderToolInitParams& InParams)
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	Config = InParams.Config;
	ToolName = InParams.ToolName;
	BodyId = InParams.BodyId;
	TransactionSessionName = InParams.TransactionSessionName;
	bShutdown = false;
	bOfflineGeneration = InParams.bOfflineGeneration;
	SetFlags(RF_Transactional);

	if (!Config)
	{
		UE_LOGF(LogCharacterEditTools, Error, "Tattoo builder '%ls': initialized without a config; every edit is refused", *ToolName.ToString());
		return;
	}

	State = InParams.InitialState;
	WorkingState = State;
	bAutoUpdate = Config->Quality.bAutoUpdate;
	StampRuntime = MakeShared<FCharacterTattooBuilderStampRuntime>();
	ProjectionCache = MakeShared<FCharacterTattooBuilderProjectionCache>(Config->Quality.ProjectionCacheEntries, Config->Quality.ProjectionCacheTriangles);
	// Viewport model (upright-frame history, footprints, preview slots, picker). The footprint LRU keeps at least one entry per possible
	// stamp and surface (and at least 16), so both canvases of a full stack don't rebuild every paint.
	ViewportRuntime = MakeShared<FCharacterTattooBuilderViewportRuntime>();
	UprightFrames = MakeUnique<FCharacterTattooBuilderUprightFrames>();
	FootprintCache = MakeShared<FCharacterTattooBuilderFootprintCache>(FMath::Max(16, Config->Limits.MaxLayers * FMath::Max(1, Config->Surfaces.Num())));
	// Before the layer issues and the maps, which both depend on the surfaces' resolutions.
	SurfaceOutputSettings.Reset();
	for (const TPair<FName, FCharacterTattooBuilderOutputSettings>& Pair : InParams.SurfaceOutputSettings)
	{
		if (!Config->FindSurface(Pair.Key))
		{
			UE_LOGF(LogCharacterEditTools, Warning, "Tattoo builder '%ls': output settings for unknown surface '%ls' ignored", *ToolName.ToString(), *Pair.Key.ToString());
			continue;
		}
		SurfaceOutputSettings.Add(Pair.Key, Pair.Value);
	}
	for (const TPair<FName, TObjectPtr<USkeletalMesh>>& Pair : InParams.SurfaceMeshes)
	{
		if (!Config->FindSurface(Pair.Key) || !Pair.Value)
		{
			UE_LOGF(LogCharacterEditTools, Warning, "Tattoo builder '%ls': initial surface mesh for '%ls' ignored (%ls)", *ToolName.ToString(), *Pair.Key.ToString(),
				Pair.Value ? TEXT("unknown surface") : TEXT("no mesh"));
			continue;
		}
		SurfaceMeshes.Add(Pair.Key, Pair.Value.Get());
	}
	// Also refreshes the layer issues (stamps resolve against the snapshot).
	RebuildSkinSnapshot();
	for (const TPair<FName, TObjectPtr<USkeletalMesh>>& Pair : InParams.SurfaceMeshes)
	{
		// As SetSurfaceMesh: a remapped render order is information, a topology mismatch a warning (the reference geometry is used).
		for (const TMap<FName, FText>* Messages : { &StampRuntime->LiveInfos, &StampRuntime->LiveWarnings })
		{
			if (const FText* Message = Messages->Find(Pair.Key))
			{
				UE_LOGF(LogCharacterEditTools, Display, "Tattoo builder '%ls': %ls", *ToolName.ToString(), *Message->ToString());
			}
		}
	}

	// Invalid layers are kept (and not rendered when they can't be), never dropped silently.
	FText Error;
	if (!ValidateAgainstConfig(State, Error))
	{
		UE_LOGF(LogCharacterEditTools, Warning, "Tattoo builder '%ls': the character's tattoo state has a problem, kept as is: %ls",
			*ToolName.ToString(), *Error.ToString());
	}

	Outputs.Reset();
	if (!bOfflineGeneration)
	{
		for (const FCharacterTattooBuilderSurfaceConfig& Surface : Config->Surfaces)
		{
			const int32 Resolution = UE::CharacterEditTools::Tattoo::GetResolutionPixels(GetOutputTextureResolution(Surface));
			const ECharacterTattooBuilderOutputFormat Format = ResolveOutputFormat(GetOutputFormat(Surface));
			FCharacterTattooBuilderSurfaceOutput& Output = Outputs.AddDefaulted_GetRef();
			Output.Surface = Surface.Name;
			Output.Color = MakeOutputTarget(this, Resolution, /*bInColor*/ true, Format);
			Output.Alpha = MakeOutputTarget(this, Resolution, /*bInColor*/ false, Format);
		}
	}
	++TargetGeneration;

	// Offline: SetCompositorBackend makes the compositor when maps are generated (validation needs none).
	Compositor.Reset();
	if (!bOfflineGeneration)
	{
		Compositor = MakeTattooBuilderCompositor(Config->Quality.CompositorBackend);
	}
	ActiveSurface = Config->Surfaces.IsEmpty() ? NAME_None : Config->Surfaces[0].Name;
	SelectedLayer.Invalidate();

	UE_LOGF(LogCharacterEditTools, Verbose, "Tattoo builder '%ls': initialized on body '%ls' with %ls (%ls compositor%ls)",
		*ToolName.ToString(), *BodyId.ToString(), *State.ToString(), Compositor ? *UEnum::GetValueAsString(Compositor->GetBackend()) : TEXT("no"),
		bOfflineGeneration ? TEXT(", offline") : TEXT(""));
	RequestUpdate();
}

void UCharacterEditTattooBuilderTool::SetSurfaceMaterials(FName InSurface, const TArray<UMaterialInstanceDynamic*>& InMaterials, const FCharacterTattooBuilderMaterialBinding& InBinding)
{
	if (!Config || bShutdown)
	{
		return;
	}
	if (!Config->FindSurface(InSurface))
	{
		UE_LOGF(LogCharacterEditTools, Warning, "Tattoo builder '%ls': SetSurfaceMaterials for unknown surface '%ls' ignored",
			*ToolName.ToString(), *InSurface.ToString());
		return;
	}

	// MIDs that are no longer the surface's, or that get other parameters, get their own parameters back so they don't keep the outputs alive.
	if (const FCharacterTattooBuilderSurfaceMaterials* Previous = SurfaceMaterials.Find(InSurface))
	{
		const bool bBindingChanged = !FCharacterTattooBuilderMaterialBinding::StaticStruct()->CompareScriptStruct(&Previous->Binding, &InBinding, PPF_None);
		TArray<UMaterialInstanceDynamic*> Dropped;
		for (const TWeakObjectPtr<UMaterialInstanceDynamic>& Material : Previous->Materials)
		{
			if (UMaterialInstanceDynamic* MID = Material.Get(); MID && (bBindingChanged || !InMaterials.Contains(MID)))
			{
				Dropped.Add(MID);
			}
		}
		UE::CharacterEditTools::Tattoo::UnbindSurface(Dropped, Previous->Binding);
	}

	FCharacterTattooBuilderSurfaceMaterials& SurfaceMaterialSet = SurfaceMaterials.FindOrAdd(InSurface);
	SurfaceMaterialSet.Binding = InBinding;
	TArray<TWeakObjectPtr<UMaterialInstanceDynamic>>& Materials = SurfaceMaterialSet.Materials;
	Materials.Reset();
	for (UMaterialInstanceDynamic* Material : InMaterials)
	{
		if (IsValid(Material))
		{
			Materials.Add(Material);
		}
	}
	BindSurfaceMaterials(InSurface);
}

void UCharacterEditTattooBuilderTool::SetSurfaceOutputSettings(FName InSurface, const FCharacterTattooBuilderOutputSettings& InSettings)
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	if (!Config || bShutdown)
	{
		return;
	}
	const FCharacterTattooBuilderSurfaceConfig* Surface = Config->FindSurface(InSurface);
	if (!Surface)
	{
		UE_LOGF(LogCharacterEditTools, Warning, "Tattoo builder '%ls': SetSurfaceOutputSettings for unknown surface '%ls' ignored",
			*ToolName.ToString(), *InSurface.ToString());
		return;
	}

	const ECharacterTattooBuilderResolution PreviousResolution = GetOutputTextureResolution(*Surface);
	const ECharacterTattooBuilderOutputFormat PreviousFormat = GetOutputFormat(*Surface);
	SurfaceOutputSettings.Add(InSurface, InSettings);
	const ECharacterTattooBuilderResolution Resolution = GetOutputTextureResolution(*Surface);
	const ECharacterTattooBuilderOutputFormat Format = GetOutputFormat(*Surface);
	if (Resolution == PreviousResolution && Format == PreviousFormat)
	{
		return;
	}

	UE_LOGF(LogCharacterEditTools, Display, "Tattoo builder '%ls': surface '%ls' maps now %d px, %ls", *ToolName.ToString(), *InSurface.ToString(),
		UE::CharacterEditTools::Tattoo::GetResolutionPixels(Resolution), *UEnum::GetValueAsString(Format));
	// The UV guard samples at the surface's resolution.
	RefreshLayerIssues();

	const auto FindOutput = [this, InSurface]()
	{
		return Outputs.FindByPredicate([InSurface](const FCharacterTattooBuilderSurfaceOutput& InOutput)
		{
			return InOutput.Surface == InSurface;
		});
	};
	if (!FindOutput())
	{
		// Offline tools have no live maps; GenerateOutputs reads the settings.
		return;
	}

	// Finish the composites that write the old maps before they are dropped; the GPU histories reference them. No CancelBefore:
	// the compositor is kept, and its watermark would drop the completions of the next revisions too.
	if (Compositor)
	{
		FlushTattooCompositor(*Compositor);
		Compositor->ResetCaches();
	}
	// The flush delivers completions (OnOutputsUpdated), whose listeners can shut the tool down and reset Outputs.
	FCharacterTattooBuilderSurfaceOutput* Output = bShutdown ? nullptr : FindOutput();
	if (!Output)
	{
		return;
	}
	const int32 Pixels = UE::CharacterEditTools::Tattoo::GetResolutionPixels(Resolution);
	const ECharacterTattooBuilderOutputFormat TargetFormat = ResolveOutputFormat(Format);
	Output->Color = MakeOutputTarget(this, Pixels, /*bInColor*/ true, TargetFormat);
	Output->Alpha = MakeOutputTarget(this, Pixels, /*bInColor*/ false, TargetFormat);

	// The new maps are empty: the surface is submitted again, in full (as after SetCompositorBackend).
	SubmittedSurfaceKeys.Remove(InSurface);
	++TargetGeneration;
	if (ViewportRuntime)
	{
		ViewportRuntime->InteractiveSurfaces.Reset();
	}
	CompletedRevision = SubmittedRevision;
	BindSurfaceMaterials(InSurface);
	RequestUpdate();
}

int32 UCharacterEditTattooBuilderTool::GetSurfaceOutputResolution(FName InSurface) const
{
	const FCharacterTattooBuilderSurfaceConfig* Surface = Config ? Config->FindSurface(InSurface) : nullptr;
	return Surface ? UE::CharacterEditTools::Tattoo::GetResolutionPixels(GetOutputTextureResolution(*Surface)) : 0;
}

ECharacterTattooBuilderOutputFormat UCharacterEditTattooBuilderTool::GetSurfaceOutputFormat(FName InSurface) const
{
	const FCharacterTattooBuilderSurfaceConfig* Surface = Config ? Config->FindSurface(InSurface) : nullptr;
	return Surface ? GetOutputFormat(*Surface) : ECharacterTattooBuilderOutputFormat::Compact8;
}

ECharacterTattooBuilderResolution UCharacterEditTattooBuilderTool::GetOutputTextureResolution(const FCharacterTattooBuilderSurfaceConfig& InSurface) const
{
	const FCharacterTattooBuilderOutputSettings* Settings = SurfaceOutputSettings.Find(InSurface.Name);
	return Settings ? Settings->GetOutputTextureResolution(InSurface) : InSurface.OutputTextureResolution;
}

ECharacterTattooBuilderOutputFormat UCharacterEditTattooBuilderTool::GetOutputFormat(const FCharacterTattooBuilderSurfaceConfig& InSurface) const
{
	const FCharacterTattooBuilderOutputSettings* Settings = SurfaceOutputSettings.Find(InSurface.Name);
	return Settings ? Settings->GetOutputFormat(InSurface) : InSurface.OutputFormat;
}

bool UCharacterEditTattooBuilderTool::SetSurfaceMesh(FName InSurface, USkeletalMesh* InMesh, FText& OutError)
{
	// GetLastError() is the scripts' refusal channel; every exit of this call records its OutError (empty on success).
	OutError = FText::GetEmpty();
	ON_SCOPE_EXIT
	{
		SetLastError(OutError);
	};
	OutError = FText::GetEmpty();
	if (!Config || bShutdown)
	{
		OutError = LOCTEXT("NotInitializedSurfaceMesh", "The tattoo tool is not initialized or has been shut down.");
		return false;
	}
	if (!Config->FindSurface(InSurface))
	{
		OutError = FText::Format(LOCTEXT("SurfaceMeshUnknownSurface", "There is no tattoo surface '{0}'."), FText::FromName(InSurface));
		return false;
	}

	// The render bindings of a mesh that is swapped out are dropped (a new mesh resolves its own render order).
	if (const TWeakObjectPtr<USkeletalMesh>* Previous = SurfaceMeshes.Find(InSurface); Previous && Previous->Get() != InMesh)
	{
		UE::CharacterEditTools::Tattoo::ForgetRenderBindings(Previous->Get());
	}
	if (InMesh)
	{
		SurfaceMeshes.Add(InSurface, InMesh);
	}
	else
	{
		SurfaceMeshes.Remove(InSurface);
	}
	// Captures the live bind pose of every attached mesh against the current body's surface data, then rebuilds seams and anchors.
	RebuildSkinSnapshot();
	// The stack shows the stamp issues of the new geometry.
	NotifyChanged();

	// A remapped render order is information only (the live geometry is used).
	if (const FText* Info = StampRuntime->LiveInfos.Find(InSurface))
	{
		UE_LOGF(LogCharacterEditTools, Display, "Tattoo builder '%ls': %ls", *ToolName.ToString(), *Info->ToString());
	}
	// A topology mismatch is a warning: the reference geometry is used.
	if (const FText* Warning = StampRuntime->LiveWarnings.Find(InSurface))
	{
		OutError = *Warning;
		UE_LOGF(LogCharacterEditTools, Display, "Tattoo builder '%ls': %ls", *ToolName.ToString(), *Warning->ToString());
	}
	SetLastError(OutError);
	return true;
}

TWeakObjectPtr<USkeletalMesh> UCharacterEditTattooBuilderTool::GetSurfaceMesh(FName InSurface) const
{
	const TWeakObjectPtr<USkeletalMesh>* Mesh = SurfaceMeshes.Find(InSurface);
	return Mesh ? *Mesh : TWeakObjectPtr<USkeletalMesh>();
}

bool UCharacterEditTattooBuilderTool::GetSurfaceBindingInfo(FName InSurface, bool& bOutIdentity, int32& OutRemappedVertices, int32& OutTriangles, FText& OutInfo) const
{
	bOutIdentity = false;
	OutRemappedVertices = 0;
	OutTriangles = 0;
	OutInfo = FText::GetEmpty();
	if (!Config || bShutdown || !StampRuntime)
	{
		OutInfo = LOCTEXT("NotInitializedBindingInfo", "The tattoo tool is not initialized or has been shut down.");
		return false;
	}
	if (const TSharedPtr<const FCharacterTattooBuilderRenderBinding>* Binding = StampRuntime->RenderBindings.Find(InSurface))
	{
		bOutIdentity = (*Binding)->bIdentity;
		OutRemappedVertices = (*Binding)->NumRemappedVertices;
		OutTriangles = (*Binding)->RenderTriangleOfTriangle.Num();
		const FText* Info = StampRuntime->LiveInfos.Find(InSurface);
		OutInfo = Info ? *Info : FText::Format(LOCTEXT("BindingIdentity", "{0}: render order equals the surface data ({1} vertices, {2} triangles)"),
			FText::FromName(InSurface), (*Binding)->RenderVertexOfVertex.Num(), OutTriangles);
		return true;
	}
	const FText* Warning = StampRuntime->LiveWarnings.Find(InSurface);
	OutInfo = Warning ? *Warning : FText::Format(LOCTEXT("NoBinding", "{0} has no live mesh bound (SetSurfaceMesh)."), FText::FromName(InSurface));
	return false;
}

bool UCharacterEditTattooBuilderTool::GetSurfaceRenderVertices(FName InSurface, TArray<int32>& OutRenderVertexOfVertex, FText& OutInfo) const
{
	OutRenderVertexOfVertex.Reset();
	bool bIdentity = false;
	int32 Remapped = 0;
	int32 Triangles = 0;
	if (!GetSurfaceBindingInfo(InSurface, bIdentity, Remapped, Triangles, OutInfo))
	{
		return false;
	}
	OutRenderVertexOfVertex = StampRuntime->RenderBindings.FindChecked(InSurface)->RenderVertexOfVertex;
	return true;
}

bool UCharacterEditTattooBuilderTool::SetBody(FName InBodyId, FText& OutError)
{
	// GetLastError() is the scripts' refusal channel; every exit of this call records its OutError (empty on success).
	OutError = FText::GetEmpty();
	ON_SCOPE_EXIT
	{
		SetLastError(OutError);
	};
	if (!Config || bShutdown)
	{
		OutError = LOCTEXT("NotInitializedBody", "The tattoo tool is not initialized or has been shut down.");
		return false;
	}

	BodyId = InBodyId;
	// Another body has other skin geometry: new snapshot (live capture, seams); anchors on another topology become unresolved.
	// Also refreshes the layer issues (ambiguous UV overlaps depend on the body's surface data).
	RebuildSkinSnapshot();
	// The layer issues changed with the body; the views (stack issue icons) refresh on OnChanged.
	NotifyChanged();
	// The maps of a new body differ even though the state doesn't: recomposite (cleared when unsupported).
	RequestUpdate();

	FText Reason;
	const bool bSupported = IsSupported(Reason);
	OutError = Reason;
	if (!Reason.IsEmpty())
	{
		UE_LOGF(LogCharacterEditTools, Display, "Tattoo builder '%ls': body '%ls': %ls", *ToolName.ToString(), *BodyId.ToString(), *Reason.ToString());
	}
	return bSupported;
}

bool UCharacterEditTattooBuilderTool::IsSupported(FText& OutReason) const
{
	OutReason = FText::GetEmpty();
	if (!Config || bShutdown)
	{
		OutReason = LOCTEXT("NotInitializedSupport", "The tattoo tool is not initialized or has been shut down.");
		return false;
	}

	// Any body is supported; individual surfaces may still be unavailable (e.g. Body transfer data exists for m_med only).
	TArray<FText> Unavailable;
	for (const FCharacterTattooBuilderSurfaceConfig& Surface : Config->Surfaces)
	{
		const FText Reason = GetSurfaceUnavailableReason(Surface);
		if (!Reason.IsEmpty())
		{
			Unavailable.Add(Reason);
		}
	}
	// Stamps: live geometry that could not be used, seams that could not be matched.
	if (StampRuntime)
	{
		for (const FCharacterTattooBuilderSurfaceConfig& Surface : Config->Surfaces)
		{
			if (const FText* Warning = StampRuntime->LiveWarnings.Find(Surface.Name))
			{
				Unavailable.Add(*Warning);
			}
		}
		Unavailable.Append(StampRuntime->SnapshotWarnings);
	}
	OutReason = FText::Join(FText::FromString(TEXT(" ")), Unavailable);
	return true;
}

void UCharacterEditTattooBuilderTool::Shutdown()
{
	if (bShutdown)
	{
		Super::Shutdown();
		return;
	}

	// An open batch is committed, as if EndEdit had been called.
	CommitOpenEdit();

	if (Compositor)
	{
		Compositor->CancelBefore(MAX_int64);
		// Flush() drains the compositor's own completions; no unrelated game-thread tasks run here.
		UE::CharacterEditTools::Tattoo::Private::FlushTattooCompositor(*Compositor);
	}
	bShutdown = true;

	// Running projections are cancelled; their results go nowhere (the tasks hold the runtime, not the tool).
	if (StampRuntime)
	{
		for (TPair<uint64, FCharacterTattooBuilderStampRuntime::FJob>& Pair : StampRuntime->Running)
		{
			Pair.Value.bCancel->store(true);
		}
		StampRuntime->Running.Reset();
		StampRuntime->LatestJobByLayer.Reset();
		StampRuntime->ActivePatches.Reset();
		++StampRuntime->PinGeneration;
	}
	PendingProjections = 0;
	SkinSnapshot.Reset();
	if (ProjectionCache)
	{
		ProjectionCache->Reset();
	}
	SubmittedSurfaceKeys.Reset();

	if (Config)
	{
		for (TPair<FName, FCharacterTattooBuilderSurfaceMaterials>& Pair : SurfaceMaterials)
		{
			TArray<UMaterialInstanceDynamic*> Materials;
			for (const TWeakObjectPtr<UMaterialInstanceDynamic>& Material : Pair.Value.Materials)
			{
				if (UMaterialInstanceDynamic* MID = Material.Get())
				{
					Materials.Add(MID);
				}
			}
			UE::CharacterEditTools::Tattoo::UnbindSurface(Materials, Pair.Value.Binding);
		}
	}
	SurfaceMaterials.Reset();

	// The tool's outfit hide request ends with the tool.
	if (bWardrobeHiddenByTool)
	{
		if (ICharacterEditWardrobeVisibility* Service = WardrobeVisibility.Get())
		{
			Service->SetWardrobeHidden(ToolName, false);
		}
		bWardrobeHiddenByTool = false;
	}
	WardrobeVisibility.Reset();
	Picker.Reset();
	PreviewMeshes.Reset();
	PendingPreviewKeys.Reset();
	PreviewErrors.Reset();
	if (ViewportRuntime)
	{
		UE::CharacterEditTools::Tattoo::Private::CancelViewportJobs(*ViewportRuntime);
		ViewportRuntime->Slots.Reset();
		// The tool stays referenced by the undo buffer after the session; drop the MB-sized session caches.
		ViewportRuntime->FootprintFailures.Reset();
		ViewportRuntime->Inverses.Reset();
		ViewportRuntime->PointIndices.Reset();
		ViewportRuntime->InteractiveSurfaces.Reset();
	}
	if (StampRuntime)
	{
		StampRuntime->Arrived.Reset();
		StampRuntime->Failures.Reset();
		StampRuntime->LiveWarnings.Reset();
		StampRuntime->LiveInfos.Reset();
		StampRuntime->RenderBindings.Reset();
		StampRuntime->SnapshotWarnings.Reset();
		StampRuntime->SkinMasks.Reset();
		StampRuntime->ResetStampInputs();
	}
	LayerIssues.Reset();
	if (FootprintCache)
	{
		FootprintCache->Reset();
	}
	if (UprightFrames)
	{
		UprightFrames->Reset();
	}

	// The compositor's dirty-rect history references the targets: dropped first, so they are freed with their resources.
	if (Compositor)
	{
		Compositor->ResetCaches();
	}
	for (FCharacterTattooBuilderSurfaceOutput& Output : Outputs)
	{
		for (UTextureRenderTarget2D* Target : { Output.Color.Get(), Output.Alpha.Get() })
		{
			if (Target)
			{
				Target->ReleaseResource();
			}
		}
	}
	Outputs.Reset();
	Compositor.Reset();
	LoggedMissingParameterMaterials.Reset();
	bUpdateRequested = false;

	Super::Shutdown();
}

// ---------------- Config / presets / artwork ----------------

UCharacterTattooBuilderConfig* UCharacterEditTattooBuilderTool::GetConfig() const
{
	return Config;
}

TArray<FCharacterTattooBuilderSurfaceConfig> UCharacterEditTattooBuilderTool::GetSurfaces() const
{
	return Config ? Config->Surfaces : TArray<FCharacterTattooBuilderSurfaceConfig>();
}

TArray<FCharacterTattooBuilderTag> UCharacterEditTattooBuilderTool::GetTags() const
{
	return Config ? Config->Tags : TArray<FCharacterTattooBuilderTag>();
}

TArray<FCharacterTattooBuilderPreset> UCharacterEditTattooBuilderTool::GetPresets(FName InTag) const
{
	TArray<FCharacterTattooBuilderPreset> Result;
	if (Config)
	{
		for (const FCharacterTattooBuilderPreset& Preset : Config->Presets)
		{
			if (InTag.IsNone() || Preset.Tags.Contains(InTag))
			{
				Result.Add(Preset);
			}
		}
	}
	return Result;
}

// ---------------- Layers: queries ----------------

TArray<FCharacterTattooBuilderLayer> UCharacterEditTattooBuilderTool::GetLayers() const
{
	return WorkingState.Layers;
}

bool UCharacterEditTattooBuilderTool::GetLayer(const FGuid& InLayerId, FCharacterTattooBuilderLayer& OutLayer) const
{
	if (const FCharacterTattooBuilderLayer* Layer = WorkingState.FindLayer(InLayerId))
	{
		OutLayer = *Layer;
		return true;
	}
	return false;
}

int32 UCharacterEditTattooBuilderTool::GetLayerIndex(const FGuid& InLayerId) const
{
	return WorkingState.IndexOfLayer(InLayerId);
}

TArray<FCharacterTattooBuilderLayerIssue> UCharacterEditTattooBuilderTool::GetLayerIssues() const
{
	// Stack order (bottom to top), so scripts and the UI see a stable list.
	TArray<FCharacterTattooBuilderLayerIssue> Issues;
	for (const FCharacterTattooBuilderLayer& Layer : WorkingState.Layers)
	{
		if (const FCharacterTattooBuilderLayerIssue* Issue = LayerIssues.Find(Layer.Id))
		{
			Issues.Add(*Issue);
		}
	}
	return Issues;
}

FCharacterTattooBuilderLayerIssue UCharacterEditTattooBuilderTool::GetLayerIssue(const FGuid& InLayerId) const
{
	if (const FCharacterTattooBuilderLayerIssue* Issue = LayerIssues.Find(InLayerId))
	{
		return *Issue;
	}
	FCharacterTattooBuilderLayerIssue None;
	None.LayerId = InLayerId;
	return None;
}

// ---------------- Layers: structural edits ----------------

FGuid UCharacterEditTattooBuilderTool::AddUVLayer(UTexture2D* InArtwork, const FCharacterTattooBuilderUVPlacement& InPlacement, bool bInMatchTextureAspect, FText& OutError)
{
	// GetLastError() is the scripts' refusal channel; every exit of this call records its OutError (empty on success).
	OutError = FText::GetEmpty();
	ON_SCOPE_EXIT
	{
		SetLastError(OutError);
	};
	using namespace UE::CharacterEditTools::Tattoo::Private;

	if (!InArtwork)
	{
		OutError = LOCTEXT("AddNoArtwork", "AddUVLayer needs an artwork texture.");
		return FGuid();
	}

	const FCharacterTattooBuilderLayer NewLayer = MakeUVLayer(InArtwork, InPlacement, bInMatchTextureAspect);
	const bool bAdded = ApplyEdit(TEXT("AddUVLayer"), LOCTEXT("AddTattooLayer", "Add Tattoo Layer"),
		[this, &NewLayer](FCharacterTattooBuilderState& InOutState, FText& OutEditError)
		{
			if (InOutState.Layers.Num() >= Config->Limits.MaxLayers)
			{
				OutEditError = FText::Format(LOCTEXT("TooManyLayers", "The tattoo stack already has the maximum of {0} layers."), FText::AsNumber(Config->Limits.MaxLayers));
				return false;
			}
			if (!ValidateLayer(NewLayer, OutEditError))
			{
				return false;
			}
			// On top of the stack (prototype TattooUVView::Append).
			InOutState.Layers.Add(NewLayer);
			return true;
		}, OutError);

	if (!bAdded)
	{
		return FGuid();
	}
	SelectLayerInternal(NewLayer.Id);
	return NewLayer.Id;
}

FGuid UCharacterEditTattooBuilderTool::AddPresetLayer(FName InPresetId, FName InSurface, FVector2D InCenter, FText& OutError)
{
	// GetLastError() is the scripts' refusal channel; every exit of this call records its OutError (empty on success).
	OutError = FText::GetEmpty();
	ON_SCOPE_EXIT
	{
		SetLastError(OutError);
	};
	using namespace UE::CharacterEditTools::Tattoo::Private;

	if (!Config || bShutdown)
	{
		OutError = LOCTEXT("NotInitializedPreset", "The tattoo tool is not initialized or has been shut down.");
		return FGuid();
	}

	const FCharacterTattooBuilderPreset* Preset = Config->FindPreset(InPresetId);
	if (!Preset)
	{
		OutError = FText::Format(LOCTEXT("UnknownPreset", "There is no tattoo preset '{0}'; presets: {1}."), FText::FromName(InPresetId),
			FText::FromString(FString::JoinBy(Config->Presets, TEXT(", "), [](const FCharacterTattooBuilderPreset& InPreset) { return InPreset.Name.ToString(); })));
		return FGuid();
	}

	UTexture2D* Texture = Preset->Texture.LoadSynchronous();
	if (!Texture)
	{
		OutError = FText::Format(LOCTEXT("PresetTexture", "The texture '{1}' of tattoo preset '{0}' could not be loaded."), FText::FromName(InPresetId),
			FText::FromString(Preset->Texture.ToString()));
		return FGuid();
	}

	FCharacterTattooBuilderUVPlacement Placement;
	Placement.Surface = InSurface;
	Placement.Center = InCenter;
	Placement.Size = FVector2D(Preset->DefaultUVWidth, Preset->DefaultUVWidth);
	Placement.RotationDegrees = Preset->DefaultRotationDegrees;

	FCharacterTattooBuilderLayer NewLayer = MakeUVLayer(Texture, Placement, /*bInMatchTextureAspect*/ true);
	NewLayer.Opacity = Preset->DefaultOpacity;
	if (!Preset->DisplayName.IsEmpty())
	{
		NewLayer.Name = Preset->DisplayName.ToString();
	}

	const bool bAdded = ApplyEdit(TEXT("AddPresetLayer"), LOCTEXT("AddTattooPreset", "Add Tattoo"),
		[this, &NewLayer](FCharacterTattooBuilderState& InOutState, FText& OutEditError)
		{
			if (InOutState.Layers.Num() >= Config->Limits.MaxLayers)
			{
				OutEditError = FText::Format(LOCTEXT("TooManyLayersPreset", "The tattoo stack already has the maximum of {0} layers."), FText::AsNumber(Config->Limits.MaxLayers));
				return false;
			}
			if (!ValidateLayer(NewLayer, OutEditError))
			{
				return false;
			}
			InOutState.Layers.Add(NewLayer);
			return true;
		}, OutError);

	if (!bAdded)
	{
		return FGuid();
	}
	SelectLayerInternal(NewLayer.Id);
	return NewLayer.Id;
}

FGuid UCharacterEditTattooBuilderTool::AddStamp(UTexture2D* InArtwork, const FCharacterTattooBuilderSurfaceAnchor& InAnchor, FVector2D InSizeCm, float InRotationDegrees, float InDepthCm, FText& OutError)
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	if (!Config || bShutdown)
	{
		OutError = SetLastError(LOCTEXT("NotInitializedStamp", "The tattoo tool is not initialized or has been shut down."));
		return FGuid();
	}
	if (!InArtwork)
	{
		OutError = SetLastError(LOCTEXT("AddStampNoArtwork", "AddStamp needs an artwork texture."));
		return FGuid();
	}
	if (!SkinSnapshot)
	{
		OutError = SetLastError(FText::Format(LOCTEXT("AddStampNoGeometry", "Stamps need skin geometry, and no surface has any on body '{0}'."), FText::FromName(BodyId)));
		return FGuid();
	}
	FText AnchorError;
	if (!UE::CharacterEditTools::Tattoo::Anchors::Resolve(*SkinSnapshot, InAnchor, AnchorError))
	{
		OutError = SetLastError(AnchorError);
		return FGuid();
	}

	FCharacterTattooBuilderLayer NewLayer;
	NewLayer.Id = FGuid::NewGuid();
	// The artwork asset name; the prototype's default only without one.
	NewLayer.Name = InArtwork->GetName().IsEmpty() ? TEXT("Surface tattoo") : InArtwork->GetName();
	NewLayer.Kind = ECharacterTattooBuilderLayerKind::Stamp;
	NewLayer.Artwork = InArtwork;
	NewLayer.Stamp.Anchor = InAnchor;
	NewLayer.Stamp.SizeCm = InSizeCm;
	NewLayer.Stamp.RotationDegrees = InRotationDegrees;
	NewLayer.Stamp.MinFacing = Config->Limits.DefaultMinFacing;
	NewLayer.Stamp.Scope = ECharacterTattooBuilderStampScope::Skin;
	if (InDepthCm > 0.f)
	{
		NewLayer.Stamp.DepthCm = InDepthCm;
	}
	else
	{
		// Prototype default depth: clamp(max(w, h) * DepthRatio, DepthClamp), rounded to 1e-10.
		NewLayer.Stamp.DepthCm = StampDepthForSize(InSizeCm, Config->Limits);
	}

	const bool bAdded = ApplyEdit(TEXT("AddStamp"), LOCTEXT("AddTattooStamp", "Add Tattoo Stamp"),
		[this, &NewLayer](FCharacterTattooBuilderState& InOutState, FText& OutEditError)
		{
			if (InOutState.Layers.Num() >= Config->Limits.MaxLayers)
			{
				OutEditError = FText::Format(LOCTEXT("TooManyLayersStamp", "The tattoo stack already has the maximum of {0} layers."), FText::AsNumber(Config->Limits.MaxLayers));
				return false;
			}
			if (!ValidateLayer(NewLayer, OutEditError))
			{
				return false;
			}
			InOutState.Layers.Add(NewLayer);
			return true;
		}, OutError);

	if (!bAdded)
	{
		return FGuid();
	}
	SelectLayerInternal(NewLayer.Id);
	return NewLayer.Id;
}

bool UCharacterEditTattooBuilderTool::RemoveLayer(const FGuid& InLayerId, FText& OutError)
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	return ApplyEdit(TEXT("RemoveLayer"), LOCTEXT("RemoveTattooLayer", "Remove Tattoo Layer"),
		[&InLayerId](FCharacterTattooBuilderState& InOutState, FText& OutEditError)
		{
			const int32 Index = InOutState.IndexOfLayer(InLayerId);
			if (Index == INDEX_NONE)
			{
				OutEditError = NoSuchLayer(InLayerId);
				return false;
			}
			InOutState.Layers.RemoveAt(Index);
			return true;
		}, OutError);
}

FGuid UCharacterEditTattooBuilderTool::DuplicateLayer(const FGuid& InLayerId, FText& OutError)
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	FGuid NewId;
	const bool bDuplicated = ApplyEdit(TEXT("DuplicateLayer"), LOCTEXT("DuplicateTattooLayer", "Duplicate Tattoo Layer"),
		[this, &InLayerId, &NewId](FCharacterTattooBuilderState& InOutState, FText& OutEditError)
		{
			const int32 Index = InOutState.IndexOfLayer(InLayerId);
			if (Index == INDEX_NONE)
			{
				OutEditError = NoSuchLayer(InLayerId);
				return false;
			}
			if (InOutState.Layers.Num() >= Config->Limits.MaxLayers)
			{
				OutEditError = FText::Format(LOCTEXT("TooManyLayersDuplicate", "The tattoo stack already has the maximum of {0} layers."), FText::AsNumber(Config->Limits.MaxLayers));
				return false;
			}

			// Prototype mixed_recipe.duplicated: new id, " copy", UV offset; stamp copies keep their anchor.
			FCharacterTattooBuilderLayer Copy = InOutState.Layers[Index];
			Copy.Id = FGuid::NewGuid();
			Copy.Name += TEXT(" copy");
			if (Copy.Kind == ECharacterTattooBuilderLayerKind::UV)
			{
				Copy.UV.Center += FVector2D(Config->Limits.DuplicateUVOffset);
			}
			if (!ValidateLayer(Copy, OutEditError))
			{
				return false;
			}
			NewId = Copy.Id;
			InOutState.Layers.Insert(MoveTemp(Copy), Index + 1);
			return true;
		}, OutError);

	if (!bDuplicated)
	{
		return FGuid();
	}
	SelectLayerInternal(NewId);
	return NewId;
}

bool UCharacterEditTattooBuilderTool::MoveLayer(const FGuid& InLayerId, int32 InNewIndex, FText& OutError)
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	FText Note;
	const bool bMoved = ApplyEdit(TEXT("MoveLayer"), LOCTEXT("MoveTattooLayer", "Reorder Tattoo Layer"),
		[&InLayerId, InNewIndex, &Note](FCharacterTattooBuilderState& InOutState, FText& OutEditError)
		{
			const int32 Index = InOutState.IndexOfLayer(InLayerId);
			if (Index == INDEX_NONE)
			{
				OutEditError = NoSuchLayer(InLayerId);
				return false;
			}
			const int32 LastIndex = InOutState.Layers.Num() - 1;
			const int32 NewIndex = FMath::Clamp(InNewIndex, 0, LastIndex);
			if (NewIndex != InNewIndex)
			{
				// The prototype refused indices outside 0 <= index < Num; the native tool clamps and says so.
				Note = FText::Format(LOCTEXT("MoveClamped", "Index {0} is outside 0..{1}; the layer was moved to {2}."),
					FText::AsNumber(InNewIndex), FText::AsNumber(LastIndex), FText::AsNumber(NewIndex));
			}
			FCharacterTattooBuilderLayer Layer = InOutState.Layers[Index];
			InOutState.Layers.RemoveAt(Index);
			InOutState.Layers.Insert(MoveTemp(Layer), NewIndex);
			return true;
		}, OutError);

	if (bMoved)
	{
		OutError = MoveTemp(Note);
	}
	return bMoved;
}

bool UCharacterEditTattooBuilderTool::RenameLayer(const FGuid& InLayerId, const FString& InName, FText& OutError)
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	const FString Name = InName.TrimStartAndEnd();
	return ApplyEdit(TEXT("RenameLayer"), LOCTEXT("RenameTattooLayer", "Rename Tattoo Layer"),
		[&InLayerId, &Name](FCharacterTattooBuilderState& InOutState, FText& OutEditError)
		{
			FCharacterTattooBuilderLayer* Layer = InOutState.FindLayer(InLayerId);
			if (!Layer)
			{
				OutEditError = NoSuchLayer(InLayerId);
				return false;
			}
			if (Name.IsEmpty())
			{
				OutEditError = FText::Format(LOCTEXT("EmptyName", "Layer {0} can't get an empty name."), Layer->Describe());
				return false;
			}
			Layer->Name = Name;
			return true;
		}, OutError);
}

// ---------------- Layer properties ----------------

bool UCharacterEditTattooBuilderTool::SetUVPlacement(const FGuid& InLayerId, const FCharacterTattooBuilderUVPlacement& InPlacement, FText& OutError)
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	return ApplyEdit(TEXT("SetUVPlacement"), LOCTEXT("TransformTattoo", "Transform Tattoo"),
		[this, &InLayerId, &InPlacement](FCharacterTattooBuilderState& InOutState, FText& OutEditError)
		{
			FCharacterTattooBuilderLayer* Layer = InOutState.FindLayer(InLayerId);
			if (!Layer)
			{
				OutEditError = NoSuchLayer(InLayerId);
				return false;
			}
			if (Layer->Kind != ECharacterTattooBuilderLayerKind::UV)
			{
				OutEditError = FText::Format(LOCTEXT("NotUVLayer", "Layer {0} is a stamp, not a UV layer."), Layer->Describe());
				return false;
			}
			FCharacterTattooBuilderLayer Edited = *Layer;
			Edited.UV = InPlacement;
			if (!ValidateLayer(Edited, OutEditError))
			{
				return false;
			}
			*Layer = MoveTemp(Edited);
			return true;
		}, OutError);
}

bool UCharacterEditTattooBuilderTool::SetStampTransform(const FGuid& InLayerId, FVector2D InSizeCm, float InRotationDegrees, float InDepthCm, FText& OutError)
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	return ApplyEdit(TEXT("SetStampTransform"), LOCTEXT("TransformStamp", "Transform Tattoo Stamp"),
		[this, &InLayerId, InSizeCm, InRotationDegrees, InDepthCm](FCharacterTattooBuilderState& InOutState, FText& OutEditError)
		{
			FCharacterTattooBuilderLayer* Layer = InOutState.FindLayer(InLayerId);
			if (!Layer)
			{
				OutEditError = NoSuchLayer(InLayerId);
				return false;
			}
			if (Layer->Kind != ECharacterTattooBuilderLayerKind::Stamp)
			{
				OutEditError = FText::Format(LOCTEXT("NotStampLayer", "Layer {0} is a UV layer, not a stamp."), Layer->Describe());
				return false;
			}
			// Size, rotation and depth; the anchor (and so the frame) is unchanged (prototype draft_transform).
			FCharacterTattooBuilderLayer Edited = *Layer;
			Edited.Stamp.SizeCm = InSizeCm;
			Edited.Stamp.RotationDegrees = InRotationDegrees;
			Edited.Stamp.DepthCm = InDepthCm;
			if (!ValidateLayer(Edited, OutEditError))
			{
				return false;
			}
			*Layer = MoveTemp(Edited);
			return true;
		}, OutError);
}

bool UCharacterEditTattooBuilderTool::SetStampAnchor(const FGuid& InLayerId, const FCharacterTattooBuilderSurfaceAnchor& InAnchor, FText& OutError)
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	const bool bMoved = ApplyEdit(TEXT("SetStampAnchor"), LOCTEXT("MoveStamp", "Move Tattoo Stamp"),
		[this, &InLayerId, &InAnchor](FCharacterTattooBuilderState& InOutState, FText& OutEditError)
		{
			FCharacterTattooBuilderLayer* Layer = InOutState.FindLayer(InLayerId);
			if (!Layer)
			{
				OutEditError = NoSuchLayer(InLayerId);
				return false;
			}
			if (Layer->Kind != ECharacterTattooBuilderLayerKind::Stamp)
			{
				OutEditError = FText::Format(LOCTEXT("NotStampLayerAnchor", "Layer {0} is a UV layer, not a stamp."), Layer->Describe());
				return false;
			}
			if (!SkinSnapshot)
			{
				OutEditError = FText::Format(LOCTEXT("AnchorNoGeometry", "Stamps need skin geometry, and no surface has any on body '{0}'."), FText::FromName(BodyId));
				return false;
			}
			if (!UE::CharacterEditTools::Tattoo::Anchors::Resolve(*SkinSnapshot, InAnchor, OutEditError))
			{
				return false;
			}
			// Re-anchoring keeps the id, size, rotation and the other row properties (prototype cross-region move).
			Layer->Stamp.Anchor = InAnchor;
			return true;
		}, OutError);

	if (bMoved && SelectedLayer == InLayerId && Config->FindSurface(InAnchor.Surface))
	{
		SelectLayerInternal(InLayerId);
	}
	return bMoved;
}

bool UCharacterEditTattooBuilderTool::SetLayerOpacity(const FGuid& InLayerId, float InOpacity, FText& OutError)
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	return ApplyEdit(TEXT("SetLayerOpacity"), LOCTEXT("SetTattooOpacity", "Set Tattoo Opacity"),
		[this, &InLayerId, InOpacity](FCharacterTattooBuilderState& InOutState, FText& OutEditError)
		{
			FCharacterTattooBuilderLayer* Layer = InOutState.FindLayer(InLayerId);
			if (!Layer)
			{
				OutEditError = NoSuchLayer(InLayerId);
				return false;
			}
			FCharacterTattooBuilderLayer Edited = *Layer;
			Edited.Opacity = InOpacity;
			if (!ValidateLayer(Edited, OutEditError))
			{
				return false;
			}
			*Layer = MoveTemp(Edited);
			return true;
		}, OutError);
}

bool UCharacterEditTattooBuilderTool::SetLayerVisible(const FGuid& InLayerId, bool bInVisible, FText& OutError)
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	return ApplyEdit(TEXT("SetLayerVisible"), bInVisible ? LOCTEXT("ShowTattoo", "Show Tattoo Layer") : LOCTEXT("HideTattoo", "Hide Tattoo Layer"),
		[&InLayerId, bInVisible](FCharacterTattooBuilderState& InOutState, FText& OutEditError)
		{
			FCharacterTattooBuilderLayer* Layer = InOutState.FindLayer(InLayerId);
			if (!Layer)
			{
				OutEditError = NoSuchLayer(InLayerId);
				return false;
			}
			Layer->bVisible = bInVisible;
			return true;
		}, OutError);
}

bool UCharacterEditTattooBuilderTool::SetAspectLocked(const FGuid& InLayerId, bool bInLocked, FText& OutError)
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	return ApplyEdit(TEXT("SetAspectLocked"), LOCTEXT("LockTattooRatio", "Set Tattoo Ratio Lock"),
		[&InLayerId, bInLocked](FCharacterTattooBuilderState& InOutState, FText& OutEditError)
		{
			FCharacterTattooBuilderLayer* Layer = InOutState.FindLayer(InLayerId);
			if (!Layer)
			{
				OutEditError = NoSuchLayer(InLayerId);
				return false;
			}
			Layer->bAspectLocked = bInLocked;
			return true;
		}, OutError);
}

bool UCharacterEditTattooBuilderTool::SetLayerTexture(const FGuid& InLayerId, UTexture2D* InArtwork, FText& OutError)
{
	// GetLastError() is the scripts' refusal channel; every exit of this call records its OutError (empty on success).
	OutError = FText::GetEmpty();
	ON_SCOPE_EXIT
	{
		SetLastError(OutError);
	};
	using namespace UE::CharacterEditTools::Tattoo::Private;

	if (!InArtwork)
	{
		OutError = LOCTEXT("SetNoArtwork", "SetLayerTexture needs an artwork texture.");
		return false;
	}

	return ApplyEdit(TEXT("SetLayerTexture"), LOCTEXT("SetTattooTexture", "Set Tattoo Texture"),
		[this, &InLayerId, InArtwork](FCharacterTattooBuilderState& InOutState, FText& OutEditError)
		{
			FCharacterTattooBuilderLayer* Layer = InOutState.FindLayer(InLayerId);
			if (!Layer)
			{
				OutEditError = NoSuchLayer(InLayerId);
				return false;
			}
			FCharacterTattooBuilderLayer Edited = *Layer;
			Edited.Artwork = InArtwork;
			if (Edited.Kind == ECharacterTattooBuilderLayerKind::UV && Edited.bAspectLocked)
			{
				// Keeps the width; the height follows the new artwork's aspect.
				Edited.UV.Size.Y = Edited.UV.Size.X * GetArtworkAspect(InArtwork);
			}
			if (!ValidateLayer(Edited, OutEditError))
			{
				return false;
			}
			*Layer = MoveTemp(Edited);
			return true;
		}, OutError);
}

bool UCharacterEditTattooBuilderTool::SetLayer(const FCharacterTattooBuilderLayer& InLayer, FText& OutError)
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	return ApplyEdit(TEXT("SetLayer"), LOCTEXT("EditTattooLayer", "Edit Tattoo Layer"),
		[this, &InLayer](FCharacterTattooBuilderState& InOutState, FText& OutEditError)
		{
			FCharacterTattooBuilderLayer* Layer = InOutState.FindLayer(InLayer.Id);
			if (!Layer)
			{
				OutEditError = NoSuchLayer(InLayer.Id);
				return false;
			}
			if (Layer->Kind != InLayer.Kind)
			{
				OutEditError = FText::Format(LOCTEXT("KindChange", "Layer {0} can't change its kind through SetLayer; use ConvertLayer."), Layer->Describe());
				return false;
			}
			if (!ValidateLayer(InLayer, OutEditError))
			{
				return false;
			}
			if (InLayer.Kind == ECharacterTattooBuilderLayerKind::Stamp && InLayer.Stamp.Anchor != Layer->Stamp.Anchor)
			{
				if (!SkinSnapshot)
				{
					OutEditError = LOCTEXT("LayerAnchorNoGeometry", "Stamps need skin geometry before their anchor can be changed.");
					return false;
				}
				if (!UE::CharacterEditTools::Tattoo::Anchors::Resolve(*SkinSnapshot, InLayer.Stamp.Anchor, OutEditError))
				{
					return false;
				}
			}
			*Layer = InLayer;
			return true;
		}, OutError);
}

bool UCharacterEditTattooBuilderTool::ConvertLayer(const FGuid& InLayerId, ECharacterTattooBuilderLayerKind InKind, FText& OutError)
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	if (!Config || bShutdown)
	{
		OutError = SetLastError(LOCTEXT("NotInitializedConvert", "The tattoo tool is not initialized or has been shut down."));
		return false;
	}
	FCharacterTattooBuilderLayer Layer;
	if (!GetLayer(InLayerId, Layer))
	{
		OutError = SetLastError(NoSuchLayer(InLayerId));
		return false;
	}
	if (Layer.Kind == InKind)
	{
		OutError = SetLastError(FText::GetEmpty());
		return true;
	}

	FCharacterTattooBuilderLayer Converted;
	const bool bMade = InKind == ECharacterTattooBuilderLayerKind::Stamp
		? MakeStampFromUVLayer(Layer, Converted, OutError)
		: MakeUVLayerFromStamp(Layer, Converted, OutError);
	if (!bMade)
	{
		SetLastError(OutError);
		return false;
	}

	const ECharacterTattooBuilderLayerKind SourceKind = Layer.Kind;
	const bool bConverted = ApplyEdit(TEXT("ConvertLayer"), LOCTEXT("ConvertTattooLayer", "Convert Tattoo Layer"),
		[this, &Converted, SourceKind](FCharacterTattooBuilderState& InOutState, FText& OutEditError)
		{
			FCharacterTattooBuilderLayer* Target = InOutState.FindLayer(Converted.Id);
			if (!Target)
			{
				OutEditError = NoSuchLayer(Converted.Id);
				return false;
			}
			if (Target->Kind != SourceKind)
			{
				OutEditError = FText::Format(LOCTEXT("ConvertKindChanged", "Layer {0} changed kind while it was being converted."), Target->Describe());
				return false;
			}
			if (!ValidateLayer(Converted, OutEditError))
			{
				return false;
			}
			*Target = Converted;
			return true;
		}, OutError);
	if (bConverted)
	{
		// The active surface follows the layer (stamp -> UV can land on another surface).
		SelectLayerInternal(Converted.Id);
	}
	return bConverted;
}

bool UCharacterEditTattooBuilderTool::MakeStampFromUVLayer(const FCharacterTattooBuilderLayer& InLayer, FCharacterTattooBuilderLayer& OutLayer, FText& OutError)
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	const FName SurfaceId = InLayer.UV.Surface;
	const FCharacterTattooBuilderSurfaceConfig* Surface = Config->FindSurface(SurfaceId);
	if (!SkinSnapshot || !Surface || SkinSnapshot->FindSurface(SurfaceId) == INDEX_NONE)
	{
		OutError = FText::Format(LOCTEXT("ConvertToStampNoGeometry", "Layer {0} can't become a stamp: surface '{1}' has no skin geometry on body '{2}'."),
			InLayer.Describe(), FText::FromName(SurfaceId), FText::FromName(BodyId));
		return false;
	}
	const UCharacterTattooBuilderSurfaceData* TransferData = Surface->UVMode == ECharacterTattooBuilderUVMode::Transfer ? FindSurfaceData(*Surface, BodyId) : nullptr;
	FCharacterTattooBuilderSurfaceAnchor Anchor;
	FText AnchorError;
	FUVSurfaceFrame Frame;
	if (!UE::CharacterEditTools::Tattoo::Anchors::MakeFromUV(*SkinSnapshot, TransferData, SurfaceId, InLayer.UV.Center, Anchor, AnchorError)
		|| !MakeUVSurfaceFrame(*SkinSnapshot, TransferData, SurfaceId, InLayer.UV.Center, Frame))
	{
		OutError = FText::Format(LOCTEXT("ConvertToStampOffSkin", "Layer {0} can't become a stamp: its centre is not on the skin. Move it onto the surface first."),
			InLayer.Describe());
		return false;
	}

	// The artwork axes on the skin: x = (cos, sin) and y (down) = (-sin, cos) in UV (clockwise canvas rotation), carried by the UV derivatives
	// and flattened onto the anchor's tangent plane. The stamp draws x along its rotated Right and y along its rotated -Up.
	const FVector3d Normal = FVector3d(Anchor.Normal).GetSafeNormal();
	const FVector3d AnchorRight = FVector3d(Anchor.Right).GetSafeNormal();
	const FVector3d AnchorUp = FVector3d(Anchor.Up).GetSafeNormal();
	const double Angle = FMath::DegreesToRadians(double(InLayer.UV.RotationDegrees));
	const double C = FMath::Cos(Angle);
	const double S = FMath::Sin(Angle);
	const FVector3d AxisX = ProjectOnPlane(Frame.DU * C + Frame.DV * S, Normal);
	const FVector3d AxisY = ProjectOnPlane(Frame.DU * -S + Frame.DV * C, Normal);
	if (AxisX.IsNearlyZero() || AxisY.IsNearlyZero())
	{
		OutError = FText::Format(LOCTEXT("ConvertToStampDegenerate", "Layer {0} can't become a stamp: the UV mapping is degenerate at its centre."), InLayer.Describe());
		return false;
	}

	OutLayer = InLayer;
	OutLayer.Kind = ECharacterTattooBuilderLayerKind::Stamp;
	OutLayer.UV = FCharacterTattooBuilderUVPlacement();
	OutLayer.Stamp = FCharacterTattooBuilderStamp();
	OutLayer.Stamp.Anchor = Anchor;
	const FVector2D SizeCm(InLayer.UV.Size.X * AxisX.Size(), InLayer.UV.Size.Y * AxisY.Size());
	OutLayer.Stamp.SizeCm = ClampRatio(SizeCm, 1.0, Config->Limits.HandleStampSizeRangeCm);
	OutLayer.Stamp.RotationDegrees = static_cast<float>(FMath::RadiansToDegrees(FMath::Atan2(AxisX.Dot(AnchorUp), AxisX.Dot(AnchorRight))));
	OutLayer.Stamp.DepthCm = StampDepthForSize(OutLayer.Stamp.SizeCm, Config->Limits);
	OutLayer.Stamp.MinFacing = Config->Limits.DefaultMinFacing;
	OutLayer.Stamp.Scope = ECharacterTattooBuilderStampScope::Skin;
	return true;
}

bool UCharacterEditTattooBuilderTool::MakeUVLayerFromStamp(const FCharacterTattooBuilderLayer& InLayer, FCharacterTattooBuilderLayer& OutLayer, FText& OutError)
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	const FCharacterTattooBuilderSurfaceAnchor& Anchor = InLayer.Stamp.Anchor;
	const FName SurfaceId = Anchor.Surface;
	const FCharacterTattooBuilderSurfaceConfig* Surface = Config->FindSurface(SurfaceId);
	const int32 SurfaceIndex = SkinSnapshot ? SkinSnapshot->FindSurface(SurfaceId) : INDEX_NONE;
	FText AnchorError;
	if (!Surface || SurfaceIndex == INDEX_NONE || !ViewportRuntime || !UE::CharacterEditTools::Tattoo::Anchors::Resolve(*SkinSnapshot, Anchor, AnchorError))
	{
		OutError = FText::Format(LOCTEXT("ConvertToUVNoAnchor", "Layer {0} can't become a UV layer: its anchor is not on the current skin."), InLayer.Describe());
		return false;
	}

	// The authoring UV of the anchor: UV0 at the barycentric (Native), mapped through the transfer triangles (Transfer), as ResolveSkinHit.
	const UCharacterTattooBuilderSurfaceData& Data = *SkinSnapshot->Surfaces[SurfaceIndex]->Data;
	const FVector Barycentric = ClampBarycentric(FVector(Anchor.Barycentric));
	FVector2D UV0 = FVector2D::ZeroVector;
	for (int32 Corner = 0; Corner < 3; ++Corner)
	{
		UV0 += FVector2D(Data.UV0s[Data.Indices[Anchor.Triangle * 3 + Corner]]) * Barycentric[Corner];
	}
	const bool bTransfer = Surface->UVMode == ECharacterTattooBuilderUVMode::Transfer;
	const UCharacterTattooBuilderSurfaceData* TransferData = bTransfer ? FindSurfaceData(*Surface, BodyId) : nullptr;
	FVector2D Center = UV0;
	FUVSurfaceFrame Frame;
	if ((bTransfer && !FindOrCreatePointIndex(*ViewportRuntime, &Data)->Map(UV0, Center))
		|| !MakeUVSurfaceFrame(*SkinSnapshot, TransferData, SurfaceId, Center, Frame))
	{
		OutError = FText::Format(LOCTEXT("ConvertToUVNoUV", "Layer {0} can't become a UV layer: its anchor has no authoring UV on '{1}'."),
			InLayer.Describe(), FText::FromName(SurfaceId));
		return false;
	}

	// The stamp's artwork axes on the skin (x along the rotated Right, y down along the rotated -Up) as UV vectors per cm: the least-squares
	// solve of DU * a + DV * b = Axis. The UV rotation follows the x axis; the y axis gives the height.
	const double Angle = FMath::DegreesToRadians(double(InLayer.Stamp.RotationDegrees));
	const double C = FMath::Cos(Angle);
	const double S = FMath::Sin(Angle);
	const FVector3d AnchorRight(Anchor.Right);
	const FVector3d AnchorUp(Anchor.Up);
	const FVector3d Right = AnchorRight * C + AnchorUp * S;
	const FVector3d Up = AnchorRight * -S + AnchorUp * C;
	const double UU = Frame.DU.Dot(Frame.DU);
	const double UVDot = Frame.DU.Dot(Frame.DV);
	const double VV = Frame.DV.Dot(Frame.DV);
	const double Determinant = UU * VV - UVDot * UVDot;
	if (FMath::Abs(Determinant) <= UE_DOUBLE_SMALL_NUMBER)
	{
		OutError = FText::Format(LOCTEXT("ConvertToUVDegenerate", "Layer {0} can't become a UV layer: the UV mapping is degenerate at its anchor."), InLayer.Describe());
		return false;
	}
	const auto SolveUV = [&Frame, UU, UVDot, VV, Determinant](const FVector3d& InAxis)
	{
		const double AxisU = Frame.DU.Dot(InAxis);
		const double AxisV = Frame.DV.Dot(InAxis);
		return FVector2D((VV * AxisU - UVDot * AxisV) / Determinant, (UU * AxisV - UVDot * AxisU) / Determinant);
	};
	const FVector2D UVAxisX = SolveUV(Right);
	const FVector2D UVAxisY = SolveUV(-Up);

	OutLayer = InLayer;
	OutLayer.Kind = ECharacterTattooBuilderLayerKind::UV;
	OutLayer.Stamp = FCharacterTattooBuilderStamp();
	OutLayer.UV = FCharacterTattooBuilderUVPlacement();
	OutLayer.UV.Surface = SurfaceId;
	OutLayer.UV.Center = Center;
	const FVector2D Size(InLayer.Stamp.SizeCm.X * UVAxisX.Size(), InLayer.Stamp.SizeCm.Y * UVAxisY.Size());
	OutLayer.UV.Size = ClampRatio(Size, 1.0, Config->Limits.HandleUVSizeRange);
	OutLayer.UV.RotationDegrees = static_cast<float>(FMath::RadiansToDegrees(FMath::Atan2(UVAxisX.Y, UVAxisX.X)));
	return true;
}

// ---------------- Live (gesture) edits ----------------

bool UCharacterEditTattooBuilderTool::PreviewLayer(const FCharacterTattooBuilderLayer& InLayer, FText& OutError)
{
	// GetLastError() is the scripts' refusal channel; every exit of this call records its OutError (empty on success).
	OutError = FText::GetEmpty();
	ON_SCOPE_EXIT
	{
		SetLastError(OutError);
	};
	using namespace UE::CharacterEditTools::Tattoo::Private;

	FCharacterEditOperation Operation;
	if (!BeginToolOperation(TEXT("PreviewLayer"), Operation, OutError))
	{
		return false;
	}

	const FCharacterTattooBuilderLayer* Layer = WorkingState.FindLayer(InLayer.Id);
	if (!Layer)
	{
		OutError = NoSuchLayer(InLayer.Id);
		return false;
	}
	if (Layer->Kind != InLayer.Kind)
	{
		OutError = FText::Format(LOCTEXT("PreviewKindChange", "Layer {0} can't change its kind."), Layer->Describe());
		return false;
	}
	if (!ValidateLayer(InLayer, OutError))
	{
		return false;
	}
	if (*Layer == InLayer)
	{
		OutError = FText::GetEmpty();
		return true;
	}

	FCharacterTattooBuilderState Next = WorkingState;
	*Next.FindLayer(InLayer.Id) = InLayer;
	ApplyWorking(MoveTemp(Next));
	OutError = FText::GetEmpty();
	return true;
}

void UCharacterEditTattooBuilderTool::Commit(const FText& InDescription)
{
	// Inside a batch the commit happens at EndEdit.
	if (!Config || bShutdown || EditDepth > 0 || WorkingState == State)
	{
		return;
	}

	{
#if WITH_EDITOR
		const FText& Label = !InDescription.IsEmpty() ? InDescription
			: (!TransactionSessionName.IsEmpty() ? TransactionSessionName : LOCTEXT("EditTattoos", "Edit Tattoos"));
		FScopedTransaction Transaction(Label, !bSuppressCommit);
		Modify();
#endif
		State = WorkingState;
	}
	NotifyCommitted();

	// Only maps the live edit actually composited at InteractiveResolution are rendered again, at full resolution.
	if (ViewportRuntime && !ViewportRuntime->InteractiveSurfaces.IsEmpty())
	{
		RequestUpdate();
	}
}

void UCharacterEditTattooBuilderTool::CancelPreview()
{
	if (!Config || bShutdown || WorkingState == State)
	{
		return;
	}
	ApplyWorking(CopyTemp(State));
}

bool UCharacterEditTattooBuilderTool::HasUncommittedChanges() const
{
	return WorkingState != State;
}

// ---------------- Batching ----------------

void UCharacterEditTattooBuilderTool::BeginEdit(const FText& InDescription)
{
	if (!Config || bShutdown)
	{
		return;
	}
	if (EditDepth++ > 0)
	{
		return;
	}

	BatchDescription = !InDescription.IsEmpty() ? InDescription
		: (!TransactionSessionName.IsEmpty() ? TransactionSessionName : LOCTEXT("EditTattoosBatch", "Edit Tattoos"));
	BatchFrame = GFrameCounter;
#if WITH_EDITOR
	BatchTransaction = MakeShared<FScopedTransaction>(BatchDescription, !bSuppressCommit);
	Modify();
#endif
}

bool UCharacterEditTattooBuilderTool::IsEditing() const
{
	return EditDepth > 0;
}

void UCharacterEditTattooBuilderTool::CommitOpenEdit()
{
	if (EditDepth > 0)
	{
		EditDepth = 1;
		EndEdit();
	}
}

void UCharacterEditTattooBuilderTool::EndEdit()
{
	if (EditDepth <= 0)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("EndEdit: tattoo tool '%s' has no open BeginEdit."), *ToolName.ToString()));
		return;
	}
	if (--EditDepth > 0)
	{
		return;
	}

	const bool bChanged = WorkingState != State;
	State = WorkingState;
#if WITH_EDITOR
	if (BatchTransaction && !bChanged)
	{
		// Nothing changed: no empty undo entry.
		BatchTransaction->Cancel();
	}
#endif
	if (bChanged)
	{
		NotifyCommitted();
		// Commit the working map at full resolution after an interactive-resolution batch.
		if (ViewportRuntime && !ViewportRuntime->InteractiveSurfaces.IsEmpty())
		{
			RequestUpdate();
		}
	}
#if WITH_EDITOR
	BatchTransaction.Reset();
#endif
	BatchDescription = FText::GetEmpty();
}

// ---------------- Selection / view ----------------

FGuid UCharacterEditTattooBuilderTool::GetSelectedLayer() const
{
	return SelectedLayer;
}

bool UCharacterEditTattooBuilderTool::SetSelectedLayer(const FGuid& InLayerId, FText& OutError)
{
	// GetLastError() is the scripts' refusal channel; every exit of this call records its OutError (empty on success).
	OutError = FText::GetEmpty();
	ON_SCOPE_EXIT
	{
		SetLastError(OutError);
	};
	OutError = FText::GetEmpty();
	if (InLayerId.IsValid() && !WorkingState.FindLayer(InLayerId))
	{
		OutError = UE::CharacterEditTools::Tattoo::Private::NoSuchLayer(InLayerId);
		return false;
	}
	SelectLayerInternal(InLayerId);
	return true;
}

FName UCharacterEditTattooBuilderTool::GetActiveSurface() const
{
	return ActiveSurface;
}

bool UCharacterEditTattooBuilderTool::SetActiveSurface(FName InSurface, FText& OutError)
{
	// GetLastError() is the scripts' refusal channel; every exit of this call records its OutError (empty on success).
	OutError = FText::GetEmpty();
	ON_SCOPE_EXIT
	{
		SetLastError(OutError);
	};
	OutError = FText::GetEmpty();
	if (!Config || !Config->FindSurface(InSurface))
	{
		OutError = FText::Format(LOCTEXT("UnknownActiveSurface", "There is no tattoo surface '{0}'; surfaces: {1}."), FText::FromName(InSurface),
			FText::FromString(Config ? FString::JoinBy(Config->Surfaces, TEXT(", "), [](const FCharacterTattooBuilderSurfaceConfig& InSurfaceConfig) { return InSurfaceConfig.Name.ToString(); }) : FString()));
		return false;
	}
	if (InSurface == ActiveSurface)
	{
		return true;
	}

	// A UV layer of another surface can't stay selected on this surface's canvas.
	const FCharacterTattooBuilderLayer* Selected = WorkingState.FindLayer(SelectedLayer);
	if (Selected && Selected->Kind == ECharacterTattooBuilderLayerKind::UV && Selected->UV.Surface != InSurface)
	{
		SelectedLayer.Invalidate();
	}
	ActiveSurface = InSurface;
	OnSelectionChanged.Broadcast(SelectedLayer, ActiveSurface);
	OnSelectionChangedNative.Broadcast(SelectedLayer, ActiveSurface);
	return true;
}

FGuid UCharacterEditTattooBuilderTool::FindUVLayerAt(FName InSurface, FVector2D InUV) const
{
	return UE::CharacterEditTools::Tattoo::UVUtils::FindTopmostUVLayer(WorkingState, InSurface, InUV);
}

// ---------------- Placement helpers: tracing and anchors ----------------

FCharacterTattooBuilderSurfaceHit UCharacterEditTattooBuilderTool::TraceSkin(FVector InWorldOrigin, FVector InWorldDirection) const
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	FCharacterTattooBuilderSurfaceHit Miss;
	if (!Config || bShutdown || !Picker || !SkinSnapshot || !ViewportRuntime)
	{
		return Miss;
	}
	const FVector Direction = InWorldDirection.GetSafeNormal();
	if (Direction.IsZero() || InWorldOrigin.ContainsNaN())
	{
		return Miss;
	}

	// Nearest hit over every surface of the snapshot (posed with host components, reference pose without). Blocking (scripts, tests).
	return ResolveSkinHit(Picker->PickNow(FRay(InWorldOrigin, Direction, /*bDirectionIsNormalized*/ true)));
}

bool UCharacterEditTattooBuilderTool::TraceSkinLatest(FVector InWorldOrigin, FVector InWorldDirection, FCharacterTattooBuilderSurfaceHit& OutHit) const
{
	OutHit = FCharacterTattooBuilderSurfaceHit();
	if (!Config || bShutdown || !Picker || !SkinSnapshot || !ViewportRuntime)
	{
		return false;
	}
	const FVector Direction = InWorldDirection.GetSafeNormal();
	if (Direction.IsZero() || InWorldOrigin.ContainsNaN())
	{
		return true;
	}
	// Interactive: the newest published posed positions, no GPU wait.
	FCharacterTattooBuilderSurfaceHit PickerHit;
	if (!Picker->PickLatestPose(FRay(InWorldOrigin, Direction, /*bDirectionIsNormalized*/ true), PickerHit))
	{
		return false;
	}
	OutHit = ResolveSkinHit(PickerHit);
	return true;
}

FCharacterTattooBuilderSurfaceHit UCharacterEditTattooBuilderTool::ResolveSkinHit(const FCharacterTattooBuilderSurfaceHit& InPickerHit) const
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	FCharacterTattooBuilderSurfaceHit Miss;
	if (!Config || bShutdown || !SkinSnapshot || !ViewportRuntime)
	{
		return Miss;
	}
	FCharacterTattooBuilderSurfaceHit Hit = InPickerHit;
	const int32 SurfaceIndex = Hit.bHit ? SkinSnapshot->FindSurface(Hit.Surface) : INDEX_NONE;
	const FCharacterTattooBuilderSurfaceConfig* SurfaceConfig = Hit.bHit ? Config->FindSurface(Hit.Surface) : nullptr;
	if (SurfaceIndex == INDEX_NONE || !SurfaceConfig)
	{
		return Miss;
	}
	const FCharacterTattooBuilderSkinSurface& Surface = *SkinSnapshot->Surfaces[SurfaceIndex];
	const UCharacterTattooBuilderSurfaceData& Data = *Surface.Data;
	if (Hit.Triangle < 0 || Hit.Triangle >= Data.GetNumTriangles())
	{
		return Miss;
	}

	// The authoring UV: UV0 at the barycentric (Native), mapped through the transfer triangles (Transfer); none = (-1, -1).
	const FVector Barycentric = ClampBarycentric(Hit.Barycentric);
	FVector2D UV0 = FVector2D::ZeroVector;
	for (int32 Corner = 0; Corner < 3; ++Corner)
	{
		UV0 += FVector2D(Data.UV0s[Data.Indices[Hit.Triangle * 3 + Corner]]) * Barycentric[Corner];
	}
	Hit.UV = FVector2D(-1.0, -1.0);
	if (SurfaceConfig->UVMode == ECharacterTattooBuilderUVMode::Transfer)
	{
		FVector2D Authoring;
		if (FindOrCreatePointIndex(*ViewportRuntime, &Data)->Map(UV0, Authoring))
		{
			Hit.UV = Authoring;
		}
	}
	else
	{
		Hit.UV = UV0;
	}

	// The layer under the hit: the topmost contributing stamp whose cached patch covers the hit point, else the topmost UV layer at the UV.
	Hit.LayerId.Invalidate();
	if (ProjectionCache && StampRuntime)
	{
		for (int32 Index = WorkingState.Layers.Num() - 1; Index >= 0 && !Hit.LayerId.IsValid(); --Index)
		{
			const FCharacterTattooBuilderLayer& Layer = WorkingState.Layers[Index];
			if (Layer.Kind != ECharacterTattooBuilderLayerKind::Stamp || !Layer.Contributes())
			{
				continue;
			}
			const FCharacterTattooBuilderStampRuntime::FPatchPtr Patch = StampRuntime->FindProjection(ProjectionCache.Get(), MakeCPUProjectionKey(Layer.Stamp, *SkinSnapshot));
			if (Patch && Patch->PerSurface.IsValidIndex(SurfaceIndex) && Patch->PerSurface[SurfaceIndex])
			{
				const FCharacterTattooBuilderStampPatch& SurfacePatch = *Patch->PerSurface[SurfaceIndex];
				for (int32 Triangle = 0; Triangle < SurfacePatch.SurfaceTriangles.Num() && Triangle * 3 + 2 < SurfacePatch.TargetUVs.Num(); ++Triangle)
				{
					FVector3d Weights;
					if (SurfacePatch.SurfaceTriangles[Triangle] == Hit.Triangle
						&& Barycentric2D(FVector2d(UV0), FVector2d(SurfacePatch.TargetUVs[Triangle * 3]), FVector2d(SurfacePatch.TargetUVs[Triangle * 3 + 1]),
							FVector2d(SurfacePatch.TargetUVs[Triangle * 3 + 2]), Weights)
						&& Weights.GetMin() >= -1e-9)
					{
						Hit.LayerId = Layer.Id;
						break;
					}
				}
			}
			else if (const FCharacterTattooBuilderStampRuntime::FPatchPtr GPUPatch = IsGPUStampMode(Config)
				? StampRuntime->FindProjection(ProjectionCache.Get(), MakeProjectionKey(Layer.Stamp, *SkinSnapshot, Config)) : nullptr)
			{
				// GPU stamp mode keeps no patches: the connected triangles decide (triangle granularity).
				if (GPUPatch->ConnectedTriangles.IsValidIndex(SurfaceIndex) && GPUPatch->ConnectedTriangles[SurfaceIndex].Contains(Hit.Triangle))
				{
					Hit.LayerId = Layer.Id;
				}
			}
		}
	}
	if (!Hit.LayerId.IsValid() && Hit.UV.X >= -0.5)
	{
		Hit.LayerId = FindUVLayerAt(Hit.Surface, Hit.UV);
	}
	return Hit;
}

bool UCharacterEditTattooBuilderTool::MakeAnchorFromUV(FName InSurface, FVector2D InUV, FCharacterTattooBuilderSurfaceAnchor& OutAnchor, FText& OutError) const
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	const FCharacterTattooBuilderSurfaceConfig* Surface = Config && !bShutdown ? Config->FindSurface(InSurface) : nullptr;
	if (!Surface)
	{
		OutError = SetLastError(FText::Format(LOCTEXT("AnchorUnknownSurface", "There is no tattoo surface '{0}'."), FText::FromName(InSurface)));
		return false;
	}
	if (!SkinSnapshot)
	{
		OutError = SetLastError(FText::Format(LOCTEXT("AnchorUVNoGeometry", "Stamps need skin geometry, and no surface has any on body '{0}'."), FText::FromName(BodyId)));
		return false;
	}
	// Transfer surfaces: the UV is authoring UV (TattooUV), mapped to the body's UV0 through its transfer triangles.
	const UCharacterTattooBuilderSurfaceData* TransferData = Surface->UVMode == ECharacterTattooBuilderUVMode::Transfer ? FindSurfaceData(*Surface, BodyId) : nullptr;
	const bool bMade = UE::CharacterEditTools::Tattoo::Anchors::MakeFromUV(*SkinSnapshot, TransferData, InSurface, InUV, OutAnchor, OutError);
	SetLastError(bMade ? FText::GetEmpty() : OutError);
	return bMade;
}

bool UCharacterEditTattooBuilderTool::MakeAnchorFromSurfacePoint(FName InSurface, int32 InTriangle, FVector InBarycentric, FCharacterTattooBuilderSurfaceAnchor& OutAnchor, FText& OutError) const
{
	if (!Config || bShutdown || !Config->FindSurface(InSurface))
	{
		OutError = SetLastError(FText::Format(LOCTEXT("AnchorPointUnknownSurface", "There is no tattoo surface '{0}'."), FText::FromName(InSurface)));
		return false;
	}
	if (!SkinSnapshot)
	{
		OutError = SetLastError(FText::Format(LOCTEXT("AnchorPointNoGeometry", "Stamps need skin geometry, and no surface has any on body '{0}'."), FText::FromName(BodyId)));
		return false;
	}
	const bool bMade = UE::CharacterEditTools::Tattoo::Anchors::MakeFromSurfacePoint(*SkinSnapshot, InSurface, InTriangle, InBarycentric, OutAnchor, OutError);
	SetLastError(bMade ? FText::GetEmpty() : OutError);
	return bMade;
}

void UCharacterEditTattooBuilderTool::SetSkinComponents(const TMap<FName, TWeakObjectPtr<USkinnedMeshComponent>>& InComponentsBySurface)
{
	if (!Config || bShutdown)
	{
		return;
	}
	SkinComponents.Reset();
	for (const TPair<FName, TWeakObjectPtr<USkinnedMeshComponent>>& Pair : InComponentsBySurface)
	{
		if (!Config->FindSurface(Pair.Key))
		{
			UE_LOGF(LogCharacterEditTools, Warning, "Tattoo builder '%ls': SetSkinComponents for unknown surface '%ls' ignored", *ToolName.ToString(), *Pair.Key.ToString());
			continue;
		}
		if (Pair.Value.IsValid())
		{
			SkinComponents.Add(Pair.Key, Pair.Value);
		}
	}
	RebuildPicker();
}

// ---------------- Placement helpers: frames, footprints, previews ----------------

bool UCharacterEditTattooBuilderTool::MakeAnchorFromHit(const FCharacterTattooBuilderSurfaceHit& InHit, bool bInContinueFrame, FCharacterTattooBuilderSurfaceAnchor& OutAnchor, FText& OutError)
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	if (!Config || bShutdown || !UprightFrames)
	{
		OutError = SetLastError(LOCTEXT("NotInitializedAnchorHit", "The tattoo tool is not initialized or has been shut down."));
		return false;
	}
	if (!InHit.bHit)
	{
		OutError = SetLastError(LOCTEXT("AnchorHitMiss", "The trace did not hit the skin, so there is no point to anchor a stamp at."));
		return false;
	}
	if (!Config->FindSurface(InHit.Surface))
	{
		OutError = SetLastError(FText::Format(LOCTEXT("AnchorHitUnknownSurface", "There is no tattoo surface '{0}'."), FText::FromName(InHit.Surface)));
		return false;
	}
	if (!SkinSnapshot)
	{
		OutError = SetLastError(FText::Format(LOCTEXT("AnchorHitNoGeometry", "Stamps need skin geometry, and no surface has any on body '{0}'."), FText::FromName(BodyId)));
		return false;
	}
	if (InHit.Barycentric.ContainsNaN())
	{
		OutError = SetLastError(LOCTEXT("AnchorHitBarycentric", "The trace hit has an invalid barycentric."));
		return false;
	}
	// Frames are made in reference (bind) space on the snapshot: the posed WorldPosition/WorldNormal only chose the triangle.
	const bool bMade = UprightFrames->Make(*SkinSnapshot, InHit.Surface, InHit.Triangle, ClampBarycentric(InHit.Barycentric), bInContinueFrame, OutAnchor, OutError);
	SetLastError(bMade ? FText::GetEmpty() : OutError);
	return bMade;
}

void UCharacterEditTattooBuilderTool::ResetAnchorFrame(const FCharacterTattooBuilderSurfaceAnchor& InSeed)
{
	if (!UprightFrames)
	{
		return;
	}
	if (SkinSnapshot && !InSeed.Surface.IsNone())
	{
		// Seed() resets first and keeps the history empty when the anchor does not resolve.
		UprightFrames->Seed(*SkinSnapshot, InSeed);
	}
	else
	{
		UprightFrames->Reset();
	}
}

bool UCharacterEditTattooBuilderTool::ScaleLayer(const FGuid& InLayerId, float InFactor, FText& OutError)
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	if (!FMath::IsFinite(InFactor) || InFactor <= 0.f)
	{
		OutError = SetLastError(FText::Format(LOCTEXT("ScaleFactor", "The scale factor {0} must be finite and above 0."), FText::AsNumber(InFactor)));
		return false;
	}
	return ApplyEdit(TEXT("ScaleLayer"), LOCTEXT("ScaleTattoo", "Scale Tattoo"),
		[this, &InLayerId, InFactor](FCharacterTattooBuilderState& InOutState, FText& OutEditError)
		{
			FCharacterTattooBuilderLayer* Layer = InOutState.FindLayer(InLayerId);
			if (!Layer)
			{
				OutEditError = NoSuchLayer(InLayerId);
				return false;
			}
			FCharacterTattooBuilderLayer Edited = *Layer;
			if (Edited.Kind == ECharacterTattooBuilderLayerKind::UV)
			{
				// About the centre, ratio kept even when unlocked, clamped to the handle range (prototype TattooBodyHandle::Shortcut).
				Edited.UV.Size = ClampRatio(Edited.UV.Size, InFactor, Config->Limits.HandleUVSizeRange);
			}
			else
			{
				// Prototype TattooStampTransform::Shortcut: ClampRatio, then the depth rule.
				Edited.Stamp.SizeCm = ClampRatio(Edited.Stamp.SizeCm, InFactor, Config->Limits.HandleStampSizeRangeCm);
				Edited.Stamp.DepthCm = StampDepthForSize(Edited.Stamp.SizeCm, Config->Limits);
			}
			if (!ValidateLayer(Edited, OutEditError))
			{
				return false;
			}
			*Layer = MoveTemp(Edited);
			return true;
		}, OutError);
}

bool UCharacterEditTattooBuilderTool::RotateLayer(const FGuid& InLayerId, float InDeltaDegrees, FText& OutError)
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	if (!FMath::IsFinite(InDeltaDegrees))
	{
		OutError = SetLastError(LOCTEXT("RotateDelta", "The rotation step must be finite."));
		return false;
	}
	return ApplyEdit(TEXT("RotateLayer"), LOCTEXT("RotateTattoo", "Rotate Tattoo"),
		[this, &InLayerId, InDeltaDegrees](FCharacterTattooBuilderState& InOutState, FText& OutEditError)
		{
			FCharacterTattooBuilderLayer* Layer = InOutState.FindLayer(InLayerId);
			if (!Layer)
			{
				OutEditError = NoSuchLayer(InLayerId);
				return false;
			}
			FCharacterTattooBuilderLayer Edited = *Layer;
			// The contract: the step is added to the layer's rotation (UV degrees are clockwise on the canvas, stamp degrees counter-clockwise
			// in the projector frame). No snapping, fractional angles are kept.
			if (Edited.Kind == ECharacterTattooBuilderLayerKind::UV)
			{
				Edited.UV.RotationDegrees += InDeltaDegrees;
			}
			else
			{
				Edited.Stamp.RotationDegrees += InDeltaDegrees;
			}
			if (!ValidateLayer(Edited, OutEditError))
			{
				return false;
			}
			*Layer = MoveTemp(Edited);
			return true;
		}, OutError);
}

bool UCharacterEditTattooBuilderTool::NudgeLayer(const FGuid& InLayerId, FVector2D InOffset, FText& OutError)
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	if (InOffset.ContainsNaN() || !FMath::IsFinite(InOffset.X) || !FMath::IsFinite(InOffset.Y))
	{
		OutError = SetLastError(LOCTEXT("MoveOffset", "The move step must be finite."));
		return false;
	}
	FCharacterTattooBuilderLayer Layer;
	if (!GetLayer(InLayerId, Layer))
	{
		OutError = SetLastError(NoSuchLayer(InLayerId));
		return false;
	}
	if (Layer.Kind == ECharacterTattooBuilderLayerKind::UV)
	{
		return ApplyEdit(TEXT("NudgeLayer"), LOCTEXT("NudgeTattoo", "Move Tattoo"),
			[this, &InLayerId, InOffset](FCharacterTattooBuilderState& InOutState, FText& OutEditError)
			{
				FCharacterTattooBuilderLayer* EditedLayer = InOutState.FindLayer(InLayerId);
				if (!EditedLayer)
				{
					OutEditError = NoSuchLayer(InLayerId);
					return false;
				}
				FCharacterTattooBuilderLayer Edited = *EditedLayer;
				// V grows downwards on the canvas, so up as seen is -V.
				Edited.UV.Center += FVector2D(InOffset.X, -InOffset.Y);
				if (!ValidateLayer(Edited, OutEditError))
				{
					return false;
				}
				*EditedLayer = MoveTemp(Edited);
				return true;
			}, OutError);
	}

	const FCharacterTattooBuilderSurfaceAnchor& Anchor = Layer.Stamp.Anchor;
	const int32 AnchorSurfaceIndex = SkinSnapshot ? SkinSnapshot->FindSurface(Anchor.Surface) : INDEX_NONE;
	if (AnchorSurfaceIndex == INDEX_NONE || !UprightFrames || !UE::CharacterEditTools::Tattoo::Anchors::Resolve(*SkinSnapshot, Anchor, OutError))
	{
		OutError = SetLastError(OutError.IsEmpty()
			? FText::Format(LOCTEXT("MoveNoGeometry", "Stamps need skin geometry, and no surface has any on body '{0}'."), FText::FromName(BodyId))
			: OutError);
		return false;
	}

	// Right as seen from outside the skin (looking along -Normal with Up up) is Up x Normal, whatever the frame's handedness.
	const FVector3d Normal = Anchor.Normal.GetSafeNormal();
	const FVector3d Up = Anchor.Up.GetSafeNormal();
	const FVector3d SeenRight = FVector3d::CrossProduct(Up, Normal).GetSafeNormal();
	const FVector3d Start = SkinSnapshot->Surfaces[AnchorSurfaceIndex]->PointAt(Anchor.Triangle, Anchor.Barycentric);
	const FVector3d Target = Start + SeenRight * InOffset.X + Up * InOffset.Y;

	// Project the moved point back onto the skin along the anchor normal: a ray from above the target, keeping the outward-facing hit
	// nearest to the target (never the far side of a thin part).
	const double Reach = FMath::Max(2.0 * InOffset.Size(), 1.0);
	const FVector3d Origin = Target + Normal * Reach;
	const FVector3d Direction = -Normal;
	FName BestSurface;
	int32 BestTriangle = INDEX_NONE;
	FVector3d BestBarycentric = FVector3d::ZeroVector;
	double BestDistance = TNumericLimits<double>::Max();
	TArray<int32> Candidates;
	for (const TSharedPtr<const FCharacterTattooBuilderSkinSurface>& Surface : SkinSnapshot->Surfaces)
	{
		if (!Surface || !Surface->Data)
		{
			continue;
		}
		const TArray<int32>& Indices = Surface->Data->Indices;
		Surface->TriangleIndex.QueryRay(Origin, Direction, Candidates);
		for (const int32 Triangle : Candidates)
		{
			const int32 I0 = Indices[Triangle * 3];
			const int32 I1 = Indices[Triangle * 3 + 1];
			const int32 I2 = Indices[Triangle * 3 + 2];
			double RayDistance = 0.0;
			FVector3d Barycentric;
			if (!FCharacterTattooBuilderCPUPicker::IntersectTriangle(Origin, Direction, Surface->Positions[I0], Surface->Positions[I1], Surface->Positions[I2],
				RayDistance, Barycentric) || RayDistance > 2.0 * Reach)
			{
				continue;
			}
			const FVector3d HitNormal = Surface->UnitNormals[I0] * Barycentric.X + Surface->UnitNormals[I1] * Barycentric.Y + Surface->UnitNormals[I2] * Barycentric.Z;
			const double TargetDistance = FMath::Abs(RayDistance - Reach);
			if (FVector3d::DotProduct(HitNormal, Normal) > 0.0 && TargetDistance < BestDistance)
			{
				BestSurface = Surface->Surface;
				BestTriangle = Triangle;
				BestBarycentric = Barycentric;
				BestDistance = TargetDistance;
			}
		}
	}
	if (BestTriangle == INDEX_NONE)
	{
		OutError = SetLastError(LOCTEXT("MoveOffSkin", "The stamp cannot move further that way: there is no skin there."));
		return false;
	}

	// The frame is transported from the current anchor, as a viewport drag does, so the stamp keeps its orientation.
	FCharacterTattooBuilderSurfaceAnchor NewAnchor;
	UprightFrames->Seed(*SkinSnapshot, Anchor);
	if (!UprightFrames->Make(*SkinSnapshot, BestSurface, BestTriangle, FVector(BestBarycentric), /*bInContinue*/ true, NewAnchor, OutError))
	{
		SetLastError(OutError);
		return false;
	}
	return SetStampAnchor(InLayerId, NewAnchor, OutError);
}

bool UCharacterEditTattooBuilderTool::GetStampFootprints(FName InSurface, TArray<FCharacterTattooBuilderStampFootprint>& OutFootprints) const
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	OutFootprints.Reset();
	const FCharacterTattooBuilderSurfaceConfig* SurfaceConfig = Config && !bShutdown ? Config->FindSurface(InSurface) : nullptr;
	if (!SurfaceConfig || !SkinSnapshot || !ViewportRuntime || !ProjectionCache || !FootprintCache || !StampRuntime)
	{
		return true;
	}
	const int32 SurfaceIndex = SkinSnapshot->FindSurface(InSurface);
	if (SurfaceIndex == INDEX_NONE)
	{
		return true;
	}
	DrainViewportJobs(*ViewportRuntime, ProjectionCache.Get(), SnapshotRevision, OnStampPreviewReadyNative);

	const UCharacterTattooBuilderSurfaceData& Data = *SkinSnapshot->Surfaces[SurfaceIndex]->Data;
	const bool bTransfer = SurfaceConfig->UVMode == ECharacterTattooBuilderUVMode::Transfer;
	const TSharedPtr<const FCharacterTattooBuilderTransferInverse> Inverse = bTransfer ? FindOrCreateInverse(*ViewportRuntime, &Data) : nullptr;
	const FString MappingRevision = bTransfer ? Data.MappingRevision : FString();

	bool bReady = true;
	int32 NumTriangles = 0;
	for (const FCharacterTattooBuilderLayer& Layer : WorkingState.Layers)
	{
		FText Unused;
		// Hidden and zero-opacity stamps have no coverage (prototype); unresolved anchors have none either.
		if (Layer.Kind != ECharacterTattooBuilderLayerKind::Stamp || !Layer.Contributes() || !UE::CharacterEditTools::Tattoo::Anchors::Resolve(*SkinSnapshot, Layer.Stamp.Anchor, Unused))
		{
			continue;
		}
		const FString ProjectionKey = MakeCPUProjectionKey(Layer.Stamp, *SkinSnapshot);
		const FString Key = FCharacterTattooBuilderFootprintCache::MakeKey(SkinSnapshot->Revision, MappingRevision, ProjectionKey, InSurface);
		if (ViewportRuntime->FootprintFailures.Contains(Key) || ViewportRuntime->FootprintFailures.Contains(ProjectionKey) || StampRuntime->Failures.Contains(ProjectionKey))
		{
			continue;
		}

		TSharedPtr<const FCharacterTattooBuilderStampFootprint> Footprint = FootprintCache->Find(Key);
		if (!Footprint)
		{
			const FCharacterTattooBuilderStampRuntime::FPatchPtr Patch = StampRuntime->FindProjection(ProjectionCache.Get(), ProjectionKey);
			if (!Patch)
			{
				// The compositor's projection of this key may be running (CPU stamp mode); otherwise a footprint projection is launched.
				bReady = false;
				const bool bRunning = Algo::AnyOf(StampRuntime->Running, [&ProjectionKey](const TPair<uint64, FCharacterTattooBuilderStampRuntime::FJob>& InPair) { return InPair.Value.Key == ProjectionKey; })
					|| Algo::AnyOf(ViewportRuntime->Running, [&ProjectionKey](const TPair<uint64, FCharacterTattooBuilderViewportRuntime::FJob>& InPair) { return InPair.Value.Key == ProjectionKey; });
				if (!bRunning)
				{
					LaunchViewportProjection(*ViewportRuntime, NAME_None, ProjectionKey, SnapshotRevision, SkinSnapshot, Layer, Config->Limits.MaxStampTriangles);
				}
				continue;
			}
			TSharedPtr<FCharacterTattooBuilderStampFootprint> Built = MakeShared<FCharacterTattooBuilderStampFootprint>();
			Built->Surface = InSurface;
			if (Patch->PerSurface.IsValidIndex(SurfaceIndex) && Patch->PerSurface[SurfaceIndex])
			{
				FText Error;
				if (!UE::CharacterEditTools::Tattoo::Footprint::Build(*Patch->PerSurface[SurfaceIndex], Inverse.Get(), Layer.Stamp.MinFacing, Config->Limits.MaxFootprintTriangles, *Built, Error))
				{
					UE_LOGF(LogCharacterEditTools, Log, "Tattoo builder '%ls': no %ls footprint for stamp %ls: %ls", *ToolName.ToString(), *InSurface.ToString(),
						*Layer.Describe().ToString(), *Error.ToString());
					ViewportRuntime->FootprintFailures.Add(Key, Error);
					continue;
				}
			}
			FootprintCache->Add(Key, Built);
			Footprint = MoveTemp(Built);
		}
		if (Footprint->CanvasUVs.IsEmpty())
		{
			continue;
		}
		// The canvas budget is per surface (prototype MAX_TRIANGLES): stamps above it are left out.
		const int32 Triangles = Footprint->CanvasUVs.Num() / 3;
		if (NumTriangles + Triangles > Config->Limits.MaxFootprintTriangles)
		{
			UE_LOGF(LogCharacterEditTools, Log, "Tattoo builder '%ls': the %ls footprints exceed %d triangles; stamp %ls is not drawn", *ToolName.ToString(),
				*InSurface.ToString(), Config->Limits.MaxFootprintTriangles, *Layer.Describe().ToString());
			continue;
		}
		NumTriangles += Triangles;
		FCharacterTattooBuilderStampFootprint& Out = OutFootprints.Add_GetRef(*Footprint);
		Out.LayerId = Layer.Id;
		Out.Surface = InSurface;
	}
	return bReady;
}

bool UCharacterEditTattooBuilderTool::GetStampPreviewMesh(FName InPreviewSlot, const FCharacterTattooBuilderLayer& InStampLayer, FStampPreviewMesh& OutMesh)
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	if (!Config || bShutdown || !ViewportRuntime || !ProjectionCache)
	{
		return false;
	}
	DrainViewportJobs(*ViewportRuntime, ProjectionCache.Get(), SnapshotRevision, OnStampPreviewReadyNative);
	FCharacterTattooBuilderViewportRuntime::FSlot& Slot = ViewportRuntime->Slots.FindOrAdd(InPreviewSlot);
	const auto Fail = [this, InPreviewSlot, &Slot](const FText& InError)
	{
		// The ghost hides: no mesh for the slot, and the reason for GetLastPreviewError.
		Slot.Error = InError;
		Slot.Patch.Reset();
		Slot.PatchKey.Reset();
		PreviewMeshes.Remove(InPreviewSlot);
		PendingPreviewKeys.Remove(InPreviewSlot);
		PreviewErrors.Add(InPreviewSlot, InError);
		return false;
	};

	FText Error;
	if (!SkinSnapshot)
	{
		return Fail(FText::Format(LOCTEXT("PreviewNoGeometry", "Stamps need skin geometry, and no surface has any on body '{0}'."), FText::FromName(BodyId)));
	}
	if (InStampLayer.Kind != ECharacterTattooBuilderLayerKind::Stamp)
	{
		return Fail(LOCTEXT("PreviewNotStamp", "Only stamp layers have a preview mesh."));
	}
	if (!UE::CharacterEditTools::Tattoo::Anchors::Resolve(*SkinSnapshot, InStampLayer.Stamp.Anchor, Error))
	{
		return Fail(Error);
	}

	const FString Key = MakeCPUProjectionKey(InStampLayer.Stamp, *SkinSnapshot);
	FCharacterTattooBuilderStampRuntime::FPatchPtr Patch = Slot.PatchKey == Key ? Slot.Patch : nullptr;
	if (!Patch)
	{
		// A stamp of the state (drag of a placed stamp) may already be projected.
		Patch = StampRuntime ? StampRuntime->FindProjection(ProjectionCache.Get(), Key) : ProjectionCache->Find(Key);
	}
	if (Patch)
	{
		const uint64 PoseKey = Picker ? Picker->GetPoseKey() : 0;
		FStampPreviewMesh* Mesh = PreviewMeshes.Find(InPreviewSlot);
		if (!Mesh || Mesh->Key != Key || Mesh->PoseKey != PoseKey)
		{
			FStampPreviewMesh Built;
			if (!BuildPreviewMesh(*Patch, *SkinSnapshot, Picker.Get(), Config->Viewport.GhostSurfaceOffsetCm, Key, Built))
			{
				return Fail(LOCTEXT("PreviewMapping", "The stamp preview does not map onto the skin triangles it was projected from."));
			}
			Mesh = &PreviewMeshes.Add(InPreviewSlot, MoveTemp(Built));
		}
		if (Slot.PendingJob != 0)
		{
			// The newest request is ready: an older one still running is stale.
			if (FCharacterTattooBuilderViewportRuntime::FJob* Job = ViewportRuntime->Running.Find(Slot.PendingJob))
			{
				Job->bCancel->store(true);
			}
			Slot.PendingJob = 0;
			Slot.PendingKey.Reset();
		}
		Slot.PatchKey = Key;
		Slot.Patch = Patch;
		Slot.Error = FText::GetEmpty();
		PreviewErrors.Remove(InPreviewSlot);
		PendingPreviewKeys.Remove(InPreviewSlot);
		OutMesh = *Mesh;
		return true;
	}

	if (Slot.PendingKey != Key)
	{
		// Latest wins per slot: the previous request of the slot is cancelled.
		if (FCharacterTattooBuilderViewportRuntime::FJob* Job = Slot.PendingJob != 0 ? ViewportRuntime->Running.Find(Slot.PendingJob) : nullptr)
		{
			Job->bCancel->store(true);
		}
		Slot.PendingKey = Key;
		Slot.PendingJob = LaunchViewportProjection(*ViewportRuntime, InPreviewSlot, Key, SnapshotRevision, SkinSnapshot, InStampLayer, Config->Limits.MaxStampTriangles);
		PendingPreviewKeys.Add(InPreviewSlot, Key);
	}
	if (!Slot.Error.IsEmpty())
	{
		// An asynchronous projection failed; never return the preceding request's mesh for this failed placement.
		PreviewMeshes.Remove(InPreviewSlot);
		return false;
	}
	// The newest ready mesh of the slot stays visible while the new projection computes.
	if (const FStampPreviewMesh* Last = PreviewMeshes.Find(InPreviewSlot))
	{
		OutMesh = *Last;
		return true;
	}
	return false;
}

FText UCharacterEditTattooBuilderTool::GetLastPreviewError(FName InPreviewSlot) const
{
	if (const FCharacterTattooBuilderViewportRuntime::FSlot* Slot = ViewportRuntime ? ViewportRuntime->Slots.Find(InPreviewSlot) : nullptr)
	{
		return Slot->Error;
	}
	const FText* Error = PreviewErrors.Find(InPreviewSlot);
	return Error ? *Error : FText::GetEmpty();
}

void UCharacterEditTattooBuilderTool::RebuildPicker()
{
	if (!Config || bShutdown || bOfflineGeneration || !ViewportRuntime)
	{
		Picker.Reset();
		return;
	}
	const ECharacterTattooBuilderBackend Backend = ViewportRuntime->PickerBackendOverride.Get(Config->Quality.PickerBackend);
	if (!Picker || !ViewportRuntime->PickerBackend.IsSet() || ViewportRuntime->PickerBackend.GetValue() != Backend)
	{
		Picker = MakeTattooBuilderPicker(Backend);
		ViewportRuntime->PickerBackend = Backend;
	}

	// Config order (the snapshot keeps it): a tie goes to the earlier surface.
	TArray<FCharacterTattooBuilderPickSurface> Surfaces;
	if (SkinSnapshot)
	{
		for (const TSharedPtr<const FCharacterTattooBuilderSkinSurface>& Surface : SkinSnapshot->Surfaces)
		{
			FCharacterTattooBuilderPickSurface& PickSurface = Surfaces.AddDefaulted_GetRef();
			PickSurface.Surface = Surface->Surface;
			PickSurface.Data.Reset(Surface->Data.Get());
			if (const TWeakObjectPtr<USkinnedMeshComponent>* Component = SkinComponents.Find(Surface->Surface))
			{
				PickSurface.Component = *Component;
			}
			PickSurface.BindPose = Surface;
		}
	}
	Picker->SetSurfaces(Surfaces);
}

// ---------------- Output ----------------

void UCharacterEditTattooBuilderTool::RequestUpdate()
{
	if (!Config || bShutdown || (!Compositor && !bOfflineGeneration))
	{
		return;
	}
	if (WorkingRevision <= SubmittedRevision)
	{
		++WorkingRevision;
	}
	bUpdateRequested = true;
	SubmitUpdate();
}

bool UCharacterEditTattooBuilderTool::IsBusy() const
{
	if (bShutdown)
	{
		return false;
	}
	// Offline tools never composite on their own: only their projections can be pending.
	if (bOfflineGeneration)
	{
		return PendingProjections > 0;
	}
	if (!Compositor)
	{
		return false;
	}
	const bool bInFlight = SubmittedRevision > CompletedRevision;
	const bool bPending = WorkingRevision > SubmittedRevision && (bAutoUpdate || bUpdateRequested);
	return bInFlight || bPending || PendingProjections > 0;
}

bool UCharacterEditTattooBuilderTool::WaitForIdle(float InTimeoutSeconds)
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	const double EndSeconds = FPlatformTime::Seconds() + FMath::Max(0.f, InTimeoutSeconds);
	if (IsInTattooToolFlush())
	{
		// Called from inside a tool flush (a game-thread task it pumped): waiting would flush recursively. Report the state now.
		UE_LOGF(LogCharacterEditTools, Verbose, "Tattoo builder '%ls': WaitForIdle inside a tool flush returns at once (busy %d)", *ToolName.ToString(), IsBusy());
		return !IsBusy() && !(ViewportRuntime && !ViewportRuntime->Running.IsEmpty());
	}
	// Scripts also wait for the viewport projections (GetStampFootprints / GetStampPreviewMesh pending), which IsBusy() leaves out.
	const auto ViewportBusy = [this]()
	{
		return ViewportRuntime && !ViewportRuntime->Running.IsEmpty();
	};
	// A composite made with resident mips (or the compiler's placeholder) is not the result the caller waits for.
	while (IsBusy() || ViewportBusy() || bSubmittedPartialArtwork)
	{
		// Nothing ticks while this blocks: the texture compiler and the streamer only finish the artwork when pumped.
		PumpArtworkStreaming();
		RequestFullQualityArtworkUpdate();

		if (ViewportBusy())
		{
			for (const TPair<uint64, FCharacterTattooBuilderViewportRuntime::FJob>& Pair : ViewportRuntime->Running)
			{
				const double Remaining = FMath::Max(0.0, EndSeconds - FPlatformTime::Seconds());
				Pair.Value.Task.Wait(FTimespan::FromSeconds(FMath::Min(Remaining, 0.25)));
			}
			DrainViewportJobs(*ViewportRuntime, ProjectionCache.Get(), SnapshotRevision, OnStampPreviewReadyNative);
		}
		// Projections: wait for the running tasks (bounded by the timeout), then apply them.
		if (StampRuntime && !StampRuntime->Running.IsEmpty())
		{
			for (const TPair<uint64, FCharacterTattooBuilderStampRuntime::FJob>& Pair : StampRuntime->Running)
			{
				const double Remaining = FMath::Max(0.0, EndSeconds - FPlatformTime::Seconds());
				Pair.Value.Task.Wait(FTimespan::FromSeconds(FMath::Min(Remaining, 0.25)));
			}
		}
		DrainProjections();

		// Only an edit IsBusy() counts as pending: without auto update, an edit nobody requested an update for stays unsubmitted.
		if (!bOfflineGeneration && WorkingRevision > SubmittedRevision && (bAutoUpdate || bUpdateRequested) && PendingProjections == 0)
		{
			// Scripts wait for the artwork instead of retrying on later ticks.
			for (const FCharacterTattooBuilderLayer& Layer : WorkingState.Layers)
			{
				if (Layer.Contributes())
				{
					// Request residency without blocking here; the outer loop enforces InTimeoutSeconds.
					PrepareArtwork(Layer.Artwork, /*bInWait*/ false);
				}
			}
			SubmitUpdate();
		}
		if (Compositor)
		{
			// Flush() delivers the compositor's own completions; no other game-thread task runs inside tool code.
			FlushTattooCompositor(*Compositor);
		}

		if ((IsBusy() || ViewportBusy() || bSubmittedPartialArtwork) && FPlatformTime::Seconds() > EndSeconds)
		{
			UE_LOGF(LogCharacterEditTools, Warning, "Tattoo builder '%ls': WaitForIdle timed out after %.1f s (revision %lld, submitted %lld, completed %lld)",
				*ToolName.ToString(), InTimeoutSeconds, WorkingRevision, SubmittedRevision, CompletedRevision);
			return false;
		}
	}
	return true;
}

bool UCharacterEditTattooBuilderTool::IsAutoUpdate() const
{
	return bAutoUpdate;
}

void UCharacterEditTattooBuilderTool::SetAutoUpdate(bool bInAutoUpdate)
{
	bAutoUpdate = bInAutoUpdate;
}

TArray<FCharacterTattooBuilderSurfaceOutput> UCharacterEditTattooBuilderTool::GetOutputs() const
{
	return Outputs;
}

bool UCharacterEditTattooBuilderTool::GenerateOutputs(int32 InResolution, UObject* InOuter, TArray<FCharacterTattooBuilderSurfaceOutput>& OutOutputs, FText& OutError)
{
	// GetLastError() is the scripts' refusal channel; every exit of this call records its OutError (empty on success).
	OutError = FText::GetEmpty();
	ON_SCOPE_EXIT
	{
		SetLastError(OutError);
	};
	using namespace UE::CharacterEditTools::Tattoo::Private;

	OutOutputs.Reset();
	if (!Config || bShutdown || !Compositor)
	{
		OutError = LOCTEXT("NotInitializedGenerate", "The tattoo tool is not initialized or has been shut down.");
		return false;
	}
	FText Reason;
	if (!IsSupported(Reason))
	{
		OutError = MoveTemp(Reason);
		return false;
	}
	if (!ValidateAgainstConfig(State, OutError))
	{
		return false;
	}
	for (const FCharacterTattooBuilderLayer& Layer : State.Layers)
	{
		if (!Layer.Artwork)
		{
			OutError = FText::Format(LOCTEXT("MissingArtwork", "Layer {0} has no artwork."), Layer.Describe());
			return false;
		}
	}

	UObject* Outer = InOuter ? InOuter : GetTransientPackage();
	// New targets per call: the caller owns them (InOuter; saved with it when it is a real object) and may keep earlier bakes, so
	// they are never recycled here. Compact8 keeps them at 5 B/texel (80 MiB per surface at 4K).
	TArray<FCharacterTattooBuilderSurfaceOutput> Targets;
	// A bake at another size than the live maps leaves no coverage maps of that size resident (4K: 64 MB each).
	bool bCacheCoverage = true;
	for (const FCharacterTattooBuilderSurfaceConfig& Surface : Config->Surfaces)
	{
		const int32 SurfaceResolution = UE::CharacterEditTools::Tattoo::GetResolutionPixels(GetOutputTextureResolution(Surface));
		const int32 Resolution = FMath::Clamp(InResolution > 0 ? InResolution : SurfaceResolution, 1, 8192);
		const ECharacterTattooBuilderOutputFormat Format = ResolveOutputFormat(GetOutputFormat(Surface));
		const FCharacterTattooBuilderSurfaceOutput* LiveOutput = Outputs.FindByPredicate([&Surface](const FCharacterTattooBuilderSurfaceOutput& InOutput) { return InOutput.Surface == Surface.Name; });
		const int32 LiveResolution = LiveOutput && LiveOutput->Color ? static_cast<int32>(LiveOutput->Color->SizeX) : SurfaceResolution;
		bCacheCoverage &= Resolution == LiveResolution;
		FCharacterTattooBuilderSurfaceOutput& Target = Targets.AddDefaulted_GetRef();
		Target.Surface = Surface.Name;
		Target.Color = MakeOutputTarget(Outer, Resolution, /*bInColor*/ true, Format);
		Target.Alpha = MakeOutputTarget(Outer, Resolution, /*bInColor*/ false, Format);
		Target.Revision = WorkingRevision;
	}

	// Stamps of the committed state are projected now (cache hits are free), so the maps are complete. The synchronous pass pins its
	// projections next to the live stack's; the ones only this bake needed are released when it returns, instead of staying pinned
	// until the next live pass (never, without auto update). ResolveStamps can drain completions that start a live pass; when the
	// live pins changed meanwhile they are current and the bake leaves them alone (the next live pass drops stale bake pins).
	TSet<FString> LivePinnedKeys;
	if (StampRuntime)
	{
		StampRuntime->ActivePatches.GetKeys(LivePinnedKeys);
	}
	const uint64 PinGenerationBeforeBake = StampRuntime ? StampRuntime->PinGeneration : 0;
	ResolveStamps(State, /*bInSynchronous*/ true);
	ON_SCOPE_EXIT
	{
		if (StampRuntime && StampRuntime->PinGeneration == PinGenerationBeforeBake)
		{
			for (auto It = StampRuntime->ActivePatches.CreateIterator(); It; ++It)
			{
				if (!LivePinnedKeys.Contains(It.Key()))
				{
					It.RemoveCurrent();
				}
			}
		}
	};

	FCharacterTattooBuilderCompositeRequest Request;
	Request.Revision = WorkingRevision;
	Request.bCacheCoverage = bCacheCoverage;
	// The bake targets are written once.
	Request.bKeepTargetHistory = false;
	TArray<bool> HasContent;
	TArray<uint64> SurfaceKeys;
	const bool bForceResident = true;
	if (!BuildRequest(State, Targets, Request, HasContent, SurfaceKeys, bForceResident) && FApp::CanEverRender())
	{
		OutError = SetLastError(LOCTEXT("ArtworkNotResident", "The tattoo artwork could not be streamed in."));
		return false;
	}

#if WITH_DEV_AUTOMATION_TESTS
	UE::CharacterEditTools::Tattoo::ToolTestHooks::FObserver* const BakeObserver = GetTestObserver();
	TOptional<FCharacterTattooBuilderCompositeRequest> ObservedRequest;
	if (BakeObserver && BakeObserver->OnGenerateOutputs)
	{
		ObservedRequest = Request;
	}
#endif
	struct FCompositeResult
	{
		bool bCompleted = false;
		FCharacterTattooBuilderCompositeStats Stats;
	};
	const TSharedRef<FCompositeResult> CompositeResult = MakeShared<FCompositeResult>();
	Compositor->Submit(MoveTemp(Request), FOnCharacterTattooBuilderCompositeDone::CreateLambda(
		[CompositeResult](int64, const FCharacterTattooBuilderCompositeStats& InStats)
		{
			CompositeResult->bCompleted = true;
			CompositeResult->Stats = InStats;
		}));
	FlushTattooCompositor(*Compositor);
	if (!CompositeResult->bCompleted || !CompositeResult->Stats.bSucceeded)
	{
		OutError = LOCTEXT("GenerateCompositeFailed", "The tattoo compositor could not write all output maps.");
		return false;
	}
#if WITH_DEV_AUTOMATION_TESTS
	if (BakeObserver && ObservedRequest.IsSet())
	{
		BakeObserver->OnGenerateOutputs(this, *ObservedRequest, *Compositor);
	}
#endif

	for (int32 Index = 0; Index < Targets.Num(); ++Index)
	{
		Targets[Index].bHasContent = HasContent[Index];
	}
	OutOutputs = MoveTemp(Targets);
	OutError = FText::GetEmpty();
	return true;
}

bool UCharacterEditTattooBuilderTool::ValidateForAssembly(FText& OutReason) const
{
	return ValidateForAssemblyAt(/*InResolution*/ 0, OutReason);
}

bool UCharacterEditTattooBuilderTool::ValidateForAssemblyAt(int32 InResolution, FText& OutReason) const
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	OutReason = FText::GetEmpty();
	if (!IsSupported(OutReason))
	{
		return false;
	}
	OutReason = FText::GetEmpty();
	if (!ValidateAgainstConfig(State, OutReason))
	{
		return false;
	}
	// Tattoos never vanish silently: a contributing layer authored or anchored on a surface that has no data
	// for this body would be cleared from the assembled maps. Refuse with the surface's reason.
	for (const FCharacterTattooBuilderLayer& Layer : State.Layers)
	{
		if (!Layer.Contributes())
		{
			continue;
		}
		const FName SurfaceName = Layer.Kind == ECharacterTattooBuilderLayerKind::Stamp ? Layer.Stamp.Anchor.Surface : Layer.UV.Surface;
		const FCharacterTattooBuilderSurfaceConfig* Surface = Config->FindSurface(SurfaceName);
		const FText Unavailable = Surface ? GetSurfaceUnavailableReason(*Surface) : FText::GetEmpty();
		if (!Unavailable.IsEmpty())
		{
			OutReason = FText::Format(LOCTEXT("AssemblySurfaceUnavailable", "Layer {0}: {1}"), Layer.Describe(), Unavailable);
			return false;
		}
	}
	// Layers kept but not rendered on this body (ambiguous UV overlaps, stamp issues) would bake wrong: refuse on the first one.
	// Contributing stamps without a projection yet are projected here (not cached: this is a query), so a failure is caught.
	TMap<FString, FText> Failures = StampRuntime ? StampRuntime->Failures : TMap<FString, FText>();
	if (SkinSnapshot)
	{
		for (const FCharacterTattooBuilderLayer& Layer : State.Layers)
		{
			FText Unused;
			if (Layer.Kind != ECharacterTattooBuilderLayerKind::Stamp || !Layer.Contributes()
				|| !UE::CharacterEditTools::Tattoo::Anchors::Resolve(*SkinSnapshot, Layer.Stamp.Anchor, Unused))
			{
				continue;
			}
			const FString Key = MakeProjectionKey(Layer.Stamp, *SkinSnapshot, Config);
			if (Failures.Contains(Key) || (StampRuntime && StampRuntime->FindProjection(ProjectionCache.Get(), Key)))
			{
				continue;
			}
			FCharacterTattooBuilderProjectedPatch Patch;
			FText Error;
			if (!RunProjection(*SkinSnapshot, Layer, Config, []() { return false; }, Patch, Error))
			{
				Failures.Add(Key, Error);
			}
		}
	}
	// A bake at another size samples the UV guard at that size (GenerateOutputs' clamp).
	TMap<FName, int32> SamplingResolutions;
	if (InResolution > 0)
	{
		for (const FCharacterTattooBuilderSurfaceConfig& Surface : Config->Surfaces)
		{
			SamplingResolutions.Add(Surface.Name, FMath::Clamp(InResolution, 1, 8192));
		}
	}
	TMap<FGuid, FCharacterTattooBuilderLayerIssue> Issues;
	ComputeLayerIssues(State, Config, BodyId, SkinSnapshot.Get(), &Failures, SurfaceOutputSettings, Issues, &SamplingResolutions);
	for (const FCharacterTattooBuilderLayer& Layer : State.Layers)
	{
		if (const FCharacterTattooBuilderLayerIssue* Issue = Issues.Find(Layer.Id); Issue && Issue->Issue != ECharacterTattooBuilderLayerIssueReason::None)
		{
			OutReason = Issue->Message;
			return false;
		}
	}
	for (const FCharacterTattooBuilderLayer& Layer : State.Layers)
	{
		if (!Layer.Artwork)
		{
			OutReason = FText::Format(LOCTEXT("AssemblyMissingArtwork", "Layer {0} has no artwork."), Layer.Describe());
			return false;
		}
	}
	return true;
}

// ---------------- State I/O ----------------

FCharacterTattooBuilderState UCharacterEditTattooBuilderTool::GetState() const
{
	return State;
}

FCharacterTattooBuilderState UCharacterEditTattooBuilderTool::GetWorkingState() const
{
	return WorkingState;
}

int64 UCharacterEditTattooBuilderTool::GetRevision() const
{
	return WorkingRevision;
}

void UCharacterEditTattooBuilderTool::RestoreState(const FCharacterTattooBuilderState& InState)
{
	TGuardValue<bool> SuppressCommitGuard(bSuppressCommit, true);
	State = InState;
	ApplyWorking(CopyTemp(State));
	++TargetGeneration;
	RequestUpdate();
}

bool UCharacterEditTattooBuilderTool::SetState(const FCharacterTattooBuilderState& InState, FText& OutError)
{
	return ApplyEdit(TEXT("SetState"), LOCTEXT("SetTattooState", "Set Tattoos"),
		[this, &InState](FCharacterTattooBuilderState& InOutState, FText& OutEditError)
		{
			if (!ValidateAgainstConfig(InState, OutEditError))
			{
				return false;
			}
			InOutState = InState;
			return true;
		}, OutError);
}

// ---------------- Viewport conveniences ----------------

bool UCharacterEditTattooBuilderTool::SetWardrobeHidden(bool bInHidden, FText& OutError)
{
	if (!Config || bShutdown)
	{
		OutError = SetLastError(LOCTEXT("NotInitializedWardrobe", "The tattoo tool is not initialized or has been shut down."));
		return false;
	}
	// Showing the outfit again is always allowed: only hiding is subject to the config.
	if (bInHidden && !Config->Viewport.bAllowHideOutfit)
	{
		OutError = SetLastError(LOCTEXT("WardrobeNotAllowed", "Hiding the outfit is turned off in this tattoo config (Viewport.bAllowHideOutfit)."));
		return false;
	}
	ICharacterEditWardrobeVisibility* Service = WardrobeVisibility.Get();
	if (!Service)
	{
		OutError = SetLastError(LOCTEXT("WardrobeNoService", "This host has no outfit visibility service, so the outfit can't be hidden."));
		return false;
	}
	// One request per tool (requester = the tool name); the service counts the requesters and restores its baseline.
	Service->SetWardrobeHidden(ToolName, bInHidden);
	bWardrobeHiddenByTool = bInHidden;
	OutError = SetLastError(FText::GetEmpty());
	return true;
}

bool UCharacterEditTattooBuilderTool::IsWardrobeHidden() const
{
	const ICharacterEditWardrobeVisibility* Service = WardrobeVisibility.Get();
	return Service && Service->IsWardrobeHidden();
}

void UCharacterEditTattooBuilderTool::SetWardrobeVisibility(TScriptInterface<ICharacterEditWardrobeVisibility> InService)
{
	ICharacterEditWardrobeVisibility* Previous = WardrobeVisibility.Get();
	ICharacterEditWardrobeVisibility* Next = InService.GetInterface();
	if (Previous == Next)
	{
		return;
	}
	// The tool's hide request moves with it: released on the old service, made again on the new one (host recreated its actor).
	if (bWardrobeHiddenByTool && Previous)
	{
		Previous->SetWardrobeHidden(ToolName, false);
	}
	WardrobeVisibility = Next ? TWeakInterfacePtr<ICharacterEditWardrobeVisibility>(InService) : TWeakInterfacePtr<ICharacterEditWardrobeVisibility>();
	if (bWardrobeHiddenByTool)
	{
		if (Next && Config && !bShutdown && Config->Viewport.bAllowHideOutfit)
		{
			Next->SetWardrobeHidden(ToolName, true);
		}
		else
		{
			bWardrobeHiddenByTool = false;
		}
	}
}

bool UCharacterEditTattooBuilderTool::IsWardrobeHiddenByTool() const
{
	return bWardrobeHiddenByTool && WardrobeVisibility.Get() != nullptr;
}

bool UCharacterEditTattooBuilderTool::CanHideWardrobe() const
{
	const ICharacterEditWardrobeVisibility* Service = WardrobeVisibility.Get();
	return Config && !bShutdown && Config->Viewport.bAllowHideOutfit && Service && Service->HasHideableWardrobe();
}

bool UCharacterEditTattooBuilderTool::SetPickerBackend(ECharacterTattooBuilderBackend InBackend, FText& OutError)
{
	if (!Config || bShutdown || !ViewportRuntime)
	{
		OutError = SetLastError(LOCTEXT("NotInitializedPicker", "The tattoo tool is not initialized or has been shut down."));
		return false;
	}
	ViewportRuntime->PickerBackendOverride = InBackend;
	RebuildPicker();
	OutError = FText::GetEmpty();
	if (Picker && Picker->GetBackend() != InBackend)
	{
		// The factory falls back to CPU when the GPU picker is unavailable (no RHI): not a refusal, but said.
		OutError = FText::Format(LOCTEXT("PickerFallback", "The {0} picker is not available here; using {1}."), UEnum::GetDisplayValueAsText(InBackend), UEnum::GetDisplayValueAsText(Picker->GetBackend()));
	}
	SetLastError(FText::GetEmpty());
	return true;
}

ICharacterTattooBuilderPicker* UCharacterEditTattooBuilderTool::GetPicker() const
{
	return Picker.Get();
}

FCharacterTattooBuilderResourceCounters UCharacterEditTattooBuilderTool::GetResourceCounters() const
{
	FCharacterTattooBuilderResourceCounters Counters;
	FlushRenderingCommands();
	if (Picker && Picker->GetBackend() == ECharacterTattooBuilderBackend::GPU)
	{
		const FCharacterTattooBuilderGPUPicker& GPUPicker = static_cast<const FCharacterTattooBuilderGPUPicker&>(*Picker);
		Counters.PickReadbacksCreated = GPUPicker.GetNumReadbacksCreated();
		Counters.PickQueriesCreated = GPUPicker.GetNumQueriesCreated();
	}
	if (Compositor && Compositor->GetBackend() == ECharacterTattooBuilderBackend::GPU)
	{
		const FCharacterTattooBuilderGPUCompositor::FCacheStats Stats = static_cast<const FCharacterTattooBuilderGPUCompositor&>(*Compositor).GetCacheStats();
		Counters.BufferUploads = Stats.BufferUploads;
		Counters.BufferUploadBytes = Stats.BufferUploadBytes;
	}
	Counters.OccludersShared = StampRuntime ? StampRuntime->NumOccludersShared : 0;
	return Counters;
}

bool UCharacterEditTattooBuilderTool::SetCompositorBackend(ECharacterTattooBuilderBackend InBackend, FText& OutError)
{
	// GetLastError() is the scripts' refusal channel; every exit of this call records its OutError (empty on success).
	OutError = FText::GetEmpty();
	ON_SCOPE_EXIT
	{
		SetLastError(OutError);
	};
	if (!Config || bShutdown)
	{
		OutError = LOCTEXT("NotInitializedBackend", "The tattoo tool is not initialized or has been shut down.");
		return false;
	}

	if (Compositor)
	{
		Compositor->CancelBefore(MAX_int64);
		UE::CharacterEditTools::Tattoo::Private::FlushTattooCompositor(*Compositor);
		Compositor->ResetCaches();
	}
	Compositor = MakeTattooBuilderCompositor(InBackend);
	// The new backend's targets content is unknown to it: every surface is submitted again, in full.
	SubmittedSurfaceKeys.Reset();
	++TargetGeneration;
	if (ViewportRuntime)
	{
		ViewportRuntime->InteractiveSurfaces.Reset();
	}
	// Completions of the old backend were dropped: everything submitted counts as landed, then recomposite.
	CompletedRevision = SubmittedRevision;
	RequestUpdate();
	OutError = FText::GetEmpty();
	return true;
}

// ---------------- FTickableGameObject ----------------

void UCharacterEditTattooBuilderTool::Tick(float DeltaTime)
{
	if (bShutdown || !Config)
	{
		return;
	}

	// A batch must not stay open across frames (a script that raised between BeginEdit and EndEdit): commit it and say so.
	if (EditDepth > 0 && GFrameCounter > BatchFrame)
	{
		const FString Message = FString::Printf(TEXT("Tattoo tool '%s': BeginEdit('%s') was not closed by EndEdit in the same frame; the batch was committed."),
			*ToolName.ToString(), *BatchDescription.ToString());
		UE_LOGF(LogCharacterEditTools, Warning, "%ls", *Message);
		CommitOpenEdit();
		UKismetSystemLibrary::RaiseScriptError(Message);
	}

	if (Picker)
	{
		Picker->Tick();
	}
	DrainProjections();
	if (ViewportRuntime)
	{
		// Preview and footprint projections that landed (OnStampPreviewReadyNative).
		UE::CharacterEditTools::Tattoo::Private::DrainViewportJobs(*ViewportRuntime, ProjectionCache.Get(), SnapshotRevision, OnStampPreviewReadyNative);
	}

	RequestFullQualityArtworkUpdate();

	if (!Compositor || WorkingRevision <= SubmittedRevision)
	{
		return;
	}
	if (!bAutoUpdate && !bUpdateRequested)
	{
		return;
	}
	if (!bUpdateRequested && FPlatformTime::Seconds() - LastChangeSeconds < Config->Quality.AutoUpdateDebounceSeconds)
	{
		return;
	}
	SubmitUpdate();
}

void UCharacterEditTattooBuilderTool::RequestFullQualityArtworkUpdate()
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	// Artwork composited with its resident mips gets a full-quality update once it has streamed in.
	if (!bSubmittedPartialArtwork)
	{
		return;
	}
	const bool bAllResident = !Algo::AnyOf(WorkingState.Layers, [this](const FCharacterTattooBuilderLayer& InLayer)
	{
		return IsWaitingForArtwork(InLayer);
	});
	if (bAllResident)
	{
		bSubmittedPartialArtwork = false;
		SubmittedSurfaceKeys.Reset();
		RequestUpdate();
	}
}

void UCharacterEditTattooBuilderTool::PumpArtworkStreaming() const
{
	const bool bWaitsForArtwork = Algo::AnyOf(WorkingState.Layers, [this](const FCharacterTattooBuilderLayer& InLayer)
	{
		return IsWaitingForArtwork(InLayer);
	});
	if (!bWaitsForArtwork)
	{
		return;
	}
#if WITH_EDITOR
	FAssetCompilingManager::Get().ProcessAsyncTasks(/*bLimitExecutionTime*/ true);
#endif
	IStreamingManager::Get().UpdateResourceStreaming(0.f, /*bProcessEverything*/ true);
}

bool UCharacterEditTattooBuilderTool::IsWaitingForArtwork(const FCharacterTattooBuilderLayer& InLayer) const
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	// BuildRequest leaves the layers with an issue out, so their artwork is never sampled and is not waited for.
	return InLayer.Contributes() && !IsLeftOutByIssue(InLayer, LayerIssues) && !InLayer.Artwork->IsCurrentlyVirtualTextured()
		&& !IsArtworkReady(InLayer.Artwork);
}

ETickableTickType UCharacterEditTattooBuilderTool::GetTickableTickType() const
{
	return HasAnyFlags(RF_ClassDefaultObject) ? ETickableTickType::Never : ETickableTickType::Conditional;
}

bool UCharacterEditTattooBuilderTool::IsTickable() const
{
	// Nothing ticks once GC began destroying the tool (BeginDestroy to FinishDestroy may span frames with incremental purge).
	return !bShutdown && (Compositor.IsValid() || Picker.IsValid()) && !HasAnyFlags(RF_BeginDestroyed)
		&& (Picker.IsValid() || (WorkingRevision > SubmittedRevision && (bAutoUpdate || bUpdateRequested)) || PendingProjections > 0 || EditDepth > 0 || bSubmittedPartialArtwork
			|| (ViewportRuntime && !ViewportRuntime->Running.IsEmpty()));
}

bool UCharacterEditTattooBuilderTool::IsTickableInEditor() const
{
	return true;
}

TStatId UCharacterEditTattooBuilderTool::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UCharacterEditTattooBuilderTool, STATGROUP_Tickables);
}

// ---------------- UCharacterEditToolBase ----------------

void UCharacterEditTattooBuilderTool::ReconcileAfterUndo()
{
	if (!Config || bShutdown)
	{
		return;
	}

	// ApplyWorking prunes a selection the restored state no longer has (OnSelectionChanged).
	ApplyWorking(CopyTemp(State));
	if (!Config->FindSurface(ActiveSurface) && !Config->Surfaces.IsEmpty())
	{
		ActiveSurface = Config->Surfaces[0].Name;
		OnSelectionChanged.Broadcast(SelectedLayer, ActiveSurface);
		OnSelectionChangedNative.Broadcast(SelectedLayer, ActiveSurface);
	}
	RequestUpdate();
}

// ---------------- Private ----------------

bool UCharacterEditTattooBuilderTool::ValidateAgainstConfig(const FCharacterTattooBuilderState& InState, FText& OutError) const
{
	if (!Config)
	{
		OutError = LOCTEXT("NoConfig", "The tattoo tool has no config.");
		return false;
	}
	if (!InState.Validate(OutError))
	{
		return false;
	}
	if (InState.Layers.Num() > Config->Limits.MaxLayers)
	{
		OutError = FText::Format(LOCTEXT("StateTooManyLayers", "The tattoo state has {0} layers; the config allows at most {1}."),
			FText::AsNumber(InState.Layers.Num()), FText::AsNumber(Config->Limits.MaxLayers));
		return false;
	}
	for (const FCharacterTattooBuilderLayer& Layer : InState.Layers)
	{
		if (!ValidateLayer(Layer, OutError))
		{
			return false;
		}
	}
	OutError = FText::GetEmpty();
	return true;
}

bool UCharacterEditTattooBuilderTool::ValidateLayer(const FCharacterTattooBuilderLayer& InLayer, FText& OutError) const
{

	if (!InLayer.Validate(OutError))
	{
		return false;
	}
	if (!Config)
	{
		OutError = LOCTEXT("NoConfigLayer", "The tattoo tool has no config.");
		return false;
	}

	const FCharacterTattooBuilderLimits& Limits = Config->Limits;
	if (InLayer.Kind == ECharacterTattooBuilderLayerKind::UV)
	{
		if (!Config->FindSurface(InLayer.UV.Surface))
		{
			OutError = FText::Format(LOCTEXT("UnknownSurface", "Layer {0} uses surface '{1}', which this tattoo config does not have; surfaces: {2}."),
				InLayer.Describe(), FText::FromName(InLayer.UV.Surface),
				FText::FromString(FString::JoinBy(Config->Surfaces, TEXT(", "), [](const FCharacterTattooBuilderSurfaceConfig& InSurfaceConfig) { return InSurfaceConfig.Name.ToString(); })));
			return false;
		}
		const FVector2D& Size = InLayer.UV.Size;
		if (Size.X < Limits.MinUVSize || Size.Y < Limits.MinUVSize || Size.X > Limits.MaxUVSize || Size.Y > Limits.MaxUVSize)
		{
			OutError = FText::Format(LOCTEXT("UVSizeLimits", "Size ({1}, {2}) of layer {0} must be between {3} and {4} on each axis."),
				InLayer.Describe(), FText::AsNumber(Size.X), FText::AsNumber(Size.Y), FText::AsNumber(Limits.MinUVSize), FText::AsNumber(Limits.MaxUVSize));
			return false;
		}
	}
	else
	{
		const FCharacterTattooBuilderStamp& Stamp = InLayer.Stamp;
		const bool bSizeOk = Stamp.SizeCm.X >= Limits.StampSizeRangeCm.X && Stamp.SizeCm.X <= Limits.StampSizeRangeCm.Y
			&& Stamp.SizeCm.Y >= Limits.StampSizeRangeCm.X && Stamp.SizeCm.Y <= Limits.StampSizeRangeCm.Y;
		const bool bDepthOk = Stamp.DepthCm >= Limits.StampDepthRangeCm.X && Stamp.DepthCm <= Limits.StampDepthRangeCm.Y;
		const bool bFacingOk = Stamp.MinFacing >= Limits.MinFacingRange.X && Stamp.MinFacing <= Limits.MinFacingRange.Y;
		if (!bSizeOk || !bDepthOk || !bFacingOk)
		{
			OutError = FText::Format(LOCTEXT("StampLimits", "Stamp size, depth or minimum facing of layer {0} is outside the config limits."), InLayer.Describe());
			return false;
		}
	}

	// Prototype baker.py: virtual-texture artwork can't be sampled by the composite.
	if (InLayer.Artwork && InLayer.Artwork->IsCurrentlyVirtualTextured())
	{
		OutError = FText::Format(LOCTEXT("VirtualTexture", "Artwork '{1}' of layer {0} is a virtual texture; tattoo artwork must be a regular texture."),
			InLayer.Describe(), FText::FromString(InLayer.Artwork->GetPathName()));
		return false;
	}
	return true;
}

bool UCharacterEditTattooBuilderTool::BeginToolOperation(const TCHAR* InOperationName, FCharacterEditOperation& OutOperation, FText& OutError) const
{
	if (!Config || bShutdown)
	{
		OutError = FText::Format(LOCTEXT("NotInitializedOperation", "{0}: the tattoo tool is not initialized or has been shut down."), FText::FromString(InOperationName));
		return false;
	}

	// Attached tools serialize with the other operations on the character; a detached tool (tests, runtime) edits freely.
	if (GetEditedAsset())
	{
		OutOperation = BeginScriptOperation(InOperationName);
		if (!OutOperation.IsAcquired())
		{
			OutError = FText::Format(LOCTEXT("Busy", "{0}: the character is busy with another operation."), FText::FromString(InOperationName));
			return false;
		}
	}
	return true;
}

bool UCharacterEditTattooBuilderTool::ApplyEdit(const TCHAR* InOperationName, const FText& InDescription,
	TFunctionRef<bool(FCharacterTattooBuilderState&, FText&)> InEdit, FText& OutError)
{
	FCharacterEditOperation Operation;
	if (!BeginToolOperation(InOperationName, Operation, OutError))
	{
		SetLastError(OutError);
		return false;
	}

	// Outside a batch a committing setter edits the committed state, so live previews of other layers are not committed with it.
	// Inside a batch the working state holds the batch's edits (committed at EndEdit).
	const bool bBatching = EditDepth > 0;
	FCharacterTattooBuilderState Next = bBatching ? WorkingState : State;
	FText Error;
	if (!InEdit(Next, Error))
	{
		OutError = Error;
		SetLastError(Error);
		UE_LOGF(LogCharacterEditTools, Log, "Tattoo builder '%ls': %ls refused: %ls", *ToolName.ToString(), InOperationName, *Error.ToString());
		return false;
	}
	OutError = FText::GetEmpty();
	SetLastError(FText::GetEmpty());

	if (bBatching)
	{
		if (Next != WorkingState)
		{
			ApplyWorking(MoveTemp(Next));
		}
		return true;
	}

	// The live previews in flight stay on top: every layer the edit left as committed keeps its working (previewed) value.
	FCharacterTattooBuilderState NextWorking = Next;
	if (WorkingState != State)
	{
		for (FCharacterTattooBuilderLayer& Layer : NextWorking.Layers)
		{
			const FCharacterTattooBuilderLayer* Committed = State.FindLayer(Layer.Id);
			const FCharacterTattooBuilderLayer* Previewed = WorkingState.FindLayer(Layer.Id);
			if (Committed && Previewed && Layer == *Committed && *Previewed != *Committed)
			{
				Layer = *Previewed;
			}
		}
	}

	const bool bCommittedChanged = Next != State;
	if (bCommittedChanged)
	{
#if WITH_EDITOR
		const FText& Label = !InDescription.IsEmpty() ? InDescription
			: (!TransactionSessionName.IsEmpty() ? TransactionSessionName : LOCTEXT("EditTattoosCommit", "Edit Tattoos"));
		FScopedTransaction Transaction(Label, !bSuppressCommit);
		Modify();
#endif
		State = MoveTemp(Next);
	}
	if (NextWorking != WorkingState)
	{
		ApplyWorking(MoveTemp(NextWorking));
	}
	// ApplyWorking already fired OnChanged for this edit. A setter that changed nothing commits nothing (the host would otherwise
	// dirty its asset with no undo entry).
	if (!bSuppressCommit && bCommittedChanged)
	{
		OnCommitted.Broadcast(FConstStructView());
	}
	return true;
}

void UCharacterEditTattooBuilderTool::ApplyWorking(FCharacterTattooBuilderState&& InState)
{
	WorkingState = MoveTemp(InState);
	++WorkingRevision;
	LastChangeSeconds = FPlatformTime::Seconds();

	if (SelectedLayer.IsValid() && !WorkingState.FindLayer(SelectedLayer))
	{
		SelectLayerInternal(FGuid());
	}
	// Covers edits, previews, RestoreState and ReconcileAfterUndo (undo/redo), which all land here.
	RefreshLayerIssues();
	NotifyChanged();
}

void UCharacterEditTattooBuilderTool::RefreshLayerIssues()
{
	if (!Config || bShutdown)
	{
		LayerIssues.Reset();
		return;
	}
	UE::CharacterEditTools::Tattoo::Private::ComputeLayerIssues(WorkingState, Config, BodyId, SkinSnapshot.Get(), StampRuntime ? &StampRuntime->Failures : nullptr, SurfaceOutputSettings, LayerIssues);
}

void UCharacterEditTattooBuilderTool::RebuildSkinSnapshot()
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	++SnapshotRevision;
	++TargetGeneration;
	if (!Config || bShutdown || !StampRuntime)
	{
		SkinSnapshot.Reset();
		return;
	}

	// Projections of the previous snapshot are cancelled; their results are dropped by the revision check.
	for (TPair<uint64, FCharacterTattooBuilderStampRuntime::FJob>& Pair : StampRuntime->Running)
	{
		Pair.Value.bCancel->store(true);
	}
	StampRuntime->Failures.Reset();
	StampRuntime->LiveWarnings.Reset();
	StampRuntime->LiveInfos.Reset();
	StampRuntime->RenderBindings.Reset();
	StampRuntime->SnapshotWarnings.Reset();
	StampRuntime->SkinMasks.Reset();
	StampRuntime->ResetStampInputs();
	// Viewport projections, previews and footprints of the previous snapshot are dropped (their keys carry the old revision).
	if (ViewportRuntime)
	{
		CancelViewportJobs(*ViewportRuntime);
		ViewportRuntime->Slots.Reset();
		ViewportRuntime->FootprintFailures.Reset();
	}
	PreviewMeshes.Reset();
	PendingPreviewKeys.Reset();
	PreviewErrors.Reset();

	TArray<TSharedPtr<const FCharacterTattooBuilderSkinSurface>> Surfaces;
	for (const FCharacterTattooBuilderSurfaceConfig& SurfaceConfig : Config->Surfaces)
	{
		const UCharacterTattooBuilderSurfaceData* Data = FindSurfaceData(SurfaceConfig, BodyId);
		if (!Data || !Data->HasGeometry())
		{
			continue;
		}
		const FText SurfaceName = SurfaceConfig.DisplayName.IsEmpty() ? FText::FromName(SurfaceConfig.Name) : SurfaceConfig.DisplayName;

		// The host's generated mesh supplies live bind-pose positions when its topology matches the surface data.
		TArray<FVector3f> LivePositions;
		TArray<FVector3f> LiveNormals;
		const TWeakObjectPtr<USkeletalMesh>* WeakMesh = SurfaceMeshes.Find(SurfaceConfig.Name);
		if (const USkeletalMesh* Mesh = WeakMesh ? WeakMesh->Get() : nullptr)
		{
			FText CaptureError;
			bool bCaptured = false;
#if WITH_DEV_AUTOMATION_TESTS
			UE::CharacterEditTools::Tattoo::ToolTestHooks::FObserver* Observer = GetTestObserver();
			if (Observer && Observer->CaptureLiveGeometry)
			{
				bCaptured = Observer->CaptureLiveGeometry(Mesh, Data, LivePositions, LiveNormals, CaptureError);
			}
			else
#endif
			if (const TSharedPtr<const FCharacterTattooBuilderRenderBinding> Binding =
				UE::CharacterEditTools::Tattoo::FindOrResolveRenderBinding(Mesh, Data, CaptureError))
			{
				// Gathered through the render order resolved from UV0 + topology (cached per mesh, render data and topology).
				bCaptured = UE::CharacterEditTools::Tattoo::CaptureLiveGeometry(Mesh, Data, *Binding, LivePositions, LiveNormals, CaptureError);
				if (bCaptured)
				{
					StampRuntime->RenderBindings.Add(SurfaceConfig.Name, Binding);
				}
				if (bCaptured && !Binding->bIdentity)
				{
					StampRuntime->LiveInfos.Add(SurfaceConfig.Name, FText::Format(LOCTEXT("LiveRemapped", "{0}: render order differs from the surface data (DDC producer); remapped {1} vertices"),
						SurfaceName, Binding->NumRemappedVertices));
				}
			}
			if (!bCaptured)
			{
				LivePositions.Reset();
				LiveNormals.Reset();
				StampRuntime->LiveWarnings.Add(SurfaceConfig.Name, FText::Format(LOCTEXT("LiveFallback", "{0} stamps use the reference skin: {1}"), SurfaceName, CaptureError));
			}
		}

		FText Error;
		TSharedPtr<FCharacterTattooBuilderSkinSurface> Surface = FCharacterTattooBuilderSkinSurface::Create(SurfaceConfig.Name, Data, LivePositions, LiveNormals, Error);
		if (!Surface && !LivePositions.IsEmpty())
		{
			StampRuntime->LiveWarnings.Add(SurfaceConfig.Name, FText::Format(LOCTEXT("LiveRejected", "{0} stamps use the reference skin: {1}"), SurfaceName, Error));
			Surface = FCharacterTattooBuilderSkinSurface::Create(SurfaceConfig.Name, Data, {}, {}, Error);
		}
		if (!Surface)
		{
			StampRuntime->SnapshotWarnings.Add(Error);
			continue;
		}
		Surfaces.Add(MoveTemp(Surface));

		if (Config->Quality.bMaskToSkin)
		{
			// Skin triangles in the surface's output UV (UV0 of its mesh) for the final mask (skin_baker).
			TSharedPtr<FCharacterTattooBuilderSkinMaskGeometry> Mask = MakeShared<FCharacterTattooBuilderSkinMaskGeometry>();
			Mask->TargetUVs.Reserve(Data->Indices.Num());
			for (const int32 Index : Data->Indices)
			{
				Mask->TargetUVs.Add(Data->UV0s[Index]);
			}
			Mask->Key = Data->TopologyRevision.IsEmpty() ? Data->GetPathName() : Data->TopologyRevision;
			StampRuntime->SkinMasks.Add(SurfaceConfig.Name, MoveTemp(Mask));
		}
	}

	SkinSnapshot.Reset();
	if (!Surfaces.IsEmpty())
	{
		TArray<FText> SeamWarnings;
		SkinSnapshot = FCharacterTattooBuilderSkinSnapshot::Create(MoveTemp(Surfaces), Config->Limits.SeamEndpointToleranceCm, SeamWarnings);
		StampRuntime->SnapshotWarnings.Append(SeamWarnings);
	}
	for (const FText& Warning : StampRuntime->SnapshotWarnings)
	{
		UE_LOGF(LogCharacterEditTools, Log, "Tattoo builder '%ls': %ls", *ToolName.ToString(), *Warning.ToString());
	}
	if (ProjectionCache)
	{
		ProjectionCache->Reset();
	}
	StampRuntime->ActivePatches.Reset();
	++StampRuntime->PinGeneration;
	// The picker follows the snapshot's surfaces.
	RebuildPicker();
	RefreshLayerIssues();
	RequestUpdate();
}

bool UCharacterEditTattooBuilderTool::ResolveStamps(const FCharacterTattooBuilderState& InState, bool bInSynchronous)
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	if (!Config || bShutdown || !SkinSnapshot || !StampRuntime || !ProjectionCache)
	{
		return true;
	}
	DrainProjections();

	bool bReady = true;
	bool bFailuresChanged = false;
	// The projections InState composites with; replaces the pinned set once every stamp was looked at.
	TMap<FString, FCharacterTattooBuilderStampRuntime::FPatchPtr> Active;
	for (const FCharacterTattooBuilderLayer& Layer : InState.Layers)
	{
		FText Unused;
		// Hidden and zero-opacity stamps are never projected (and never enter the cache).
		if (Layer.Kind != ECharacterTattooBuilderLayerKind::Stamp || !Layer.Contributes()
			|| !UE::CharacterEditTools::Tattoo::Anchors::Resolve(*SkinSnapshot, Layer.Stamp.Anchor, Unused))
		{
			continue;
		}
		const FString Key = MakeProjectionKey(Layer.Stamp, *SkinSnapshot, Config);
		if (StampRuntime->Failures.Contains(Key))
		{
			continue;
		}
		if (FCharacterTattooBuilderStampRuntime::FPatchPtr Patch = StampRuntime->FindProjection(ProjectionCache.Get(), Key))
		{
			Active.Add(Key, MoveTemp(Patch));
			continue;
		}

		// Latest wins per layer: a running job of an older key is cancelled; one of this key is awaited.
		bool bAlreadyRunning = false;
		if (const uint64* LatestId = StampRuntime->LatestJobByLayer.Find(Layer.Id))
		{
			if (FCharacterTattooBuilderStampRuntime::FJob* Latest = StampRuntime->Running.Find(*LatestId))
			{
				bAlreadyRunning = Latest->Key == Key;
				if (!bAlreadyRunning)
				{
					Latest->bCancel->store(true);
				}
			}
		}
#if WITH_DEV_AUTOMATION_TESTS
		if (UE::CharacterEditTools::Tattoo::ToolTestHooks::FObserver* Observer = GetTestObserver(); Observer && Observer->OnProjectionLaunched && !bAlreadyRunning)
		{
			Observer->OnProjectionLaunched(this, Layer.Id);
		}
#endif

		if (bInSynchronous)
		{
			if (bAlreadyRunning)
			{
				StampRuntime->Running[StampRuntime->LatestJobByLayer[Layer.Id]].Task.Wait();
				DrainProjections();
				if (StampRuntime->Failures.Contains(Key))
				{
					continue;
				}
				if (FCharacterTattooBuilderStampRuntime::FPatchPtr Landed = StampRuntime->FindProjection(ProjectionCache.Get(), Key))
				{
					Active.Add(Key, MoveTemp(Landed));
					continue;
				}
			}
			TSharedPtr<FCharacterTattooBuilderProjectedPatch> Patch = MakeShared<FCharacterTattooBuilderProjectedPatch>();
			FText Error;
			if (RunProjection(*SkinSnapshot, Layer, Config, []() { return false; }, *Patch, Error))
			{
				Active.Add(Key, Patch);
				ProjectionCache->Add(Key, MoveTemp(Patch));
			}
			else
			{
				StampRuntime->Failures.Add(Key, Error);
				bFailuresChanged = true;
			}
			continue;
		}

		bReady = false;
		if (bAlreadyRunning)
		{
			continue;
		}

		// Off the game thread: the task owns copies of the snapshot pointer, the layer and the runtime (not the tool).
		const uint64 JobId = StampRuntime->NextJobId++;
		FCharacterTattooBuilderStampRuntime::FJob& Job = StampRuntime->Running.Add(JobId);
		Job.LayerId = Layer.Id;
		Job.Key = Key;
		Job.SnapshotRevision = SnapshotRevision;
		Job.bCancel = MakeShared<std::atomic<bool>>(false);
		StampRuntime->LatestJobByLayer.Add(Layer.Id, JobId);

		const TSharedPtr<const FCharacterTattooBuilderSkinSnapshot> Snapshot = SkinSnapshot;
		const TSharedPtr<FCharacterTattooBuilderStampRuntime> Runtime = StampRuntime;
		const TSharedPtr<std::atomic<bool>> bCancel = Job.bCancel;
		const bool bCPU = !IsGPUStampMode(Config);
		const int32 MaxTriangles = Config->Limits.MaxStampTriangles;
		Job.Task = UE::Tasks::Launch(UE_SOURCE_LOCATION, [Snapshot, Runtime, bCancel, Layer, JobId, bCPU, MaxTriangles]()
		{
			FCharacterTattooBuilderStampRuntime::FResult Result;
			Result.JobId = JobId;
			const double StartSeconds = FPlatformTime::Seconds();
			TSharedPtr<FCharacterTattooBuilderProjectedPatch> Patch = MakeShared<FCharacterTattooBuilderProjectedPatch>();
			Result.bSucceeded = FCharacterTattooBuilderStampProjection::Project(*Snapshot, Layer, MaxTriangles, bCPU, bCPU,
				[&bCancel]() { return bCancel->load(); }, *Patch, Result.Error);
			Result.bCancelled = bCancel->load();
			Result.Milliseconds = (FPlatformTime::Seconds() - StartSeconds) * 1000.0;
			if (Result.bSucceeded)
			{
				Result.Patch = MoveTemp(Patch);
			}
			Runtime->PushResult(MoveTemp(Result));
		});
	}
	// A synchronous pass may be for another state (GenerateOutputs of the committed state): it adds to the live stack's pins instead of
	// replacing them; GenerateOutputs releases the ones it added once its composite is done.
	if (bInSynchronous)
	{
		StampRuntime->ActivePatches.Append(MoveTemp(Active));
	}
	else
	{
		StampRuntime->ActivePatches = MoveTemp(Active);
		++StampRuntime->PinGeneration;
	}
	PendingProjections = StampRuntime->Running.Num();

	if (bFailuresChanged)
	{
		RefreshLayerIssues();
	}
	return bReady;
}

void UCharacterEditTattooBuilderTool::DrainProjections()
{
	if (!StampRuntime)
	{
		return;
	}
	TArray<uint64> JobIds;
	for (FCharacterTattooBuilderStampRuntime::FResult& Result : StampRuntime->TakeResults())
	{
		JobIds.Add(Result.JobId);
		StampRuntime->Arrived.Add(Result.JobId, MoveTemp(Result));
	}
	for (const uint64 JobId : JobIds)
	{
		HandleProjectionDone(JobId);
	}
}

void UCharacterEditTattooBuilderTool::HandleProjectionDone(uint64 InJobId)
{
	if (!StampRuntime)
	{
		return;
	}
	FCharacterTattooBuilderStampRuntime::FJob Job;
	if (!StampRuntime->Running.RemoveAndCopyValue(InJobId, Job))
	{
		StampRuntime->Arrived.Remove(InJobId);
		return;
	}
	if (const uint64* Latest = StampRuntime->LatestJobByLayer.Find(Job.LayerId); Latest && *Latest == InJobId)
	{
		StampRuntime->LatestJobByLayer.Remove(Job.LayerId);
	}
	PendingProjections = StampRuntime->Running.Num();

	FCharacterTattooBuilderStampRuntime::FResult Result;
	if (!StampRuntime->Arrived.RemoveAndCopyValue(InJobId, Result) || bShutdown)
	{
		return;
	}

	// Applied only when the snapshot is still the one the job projected on (stale results are dropped).
	if (Job.SnapshotRevision != SnapshotRevision || Result.bCancelled)
	{
		return;
	}
	UE_LOGF(LogCharacterEditTools, Verbose, "Tattoo builder '%ls': stamp %ls projected in %.2f ms (%ls)", *ToolName.ToString(),
		*Job.LayerId.ToString(EGuidFormats::DigitsWithHyphens), Result.Milliseconds, Result.bSucceeded ? TEXT("ok") : *Result.Error.ToString());
	if (Result.bSucceeded)
	{
		// Pinned until the next ResolveStamps, which keeps it while its stamp still contributes.
		StampRuntime->ActivePatches.Add(Job.Key, Result.Patch);
		++StampRuntime->PinGeneration;
		ProjectionCache->Add(Job.Key, Result.Patch);
	}
	else
	{
		StampRuntime->Failures.Add(Job.Key, Result.Error);
		RefreshLayerIssues();
		// The stack shows the new issue.
		NotifyChanged();
	}
	// The update that waited for this projection can go now.
	if (PendingProjections == 0 && WorkingRevision > SubmittedRevision && (bAutoUpdate || bUpdateRequested))
	{
		SubmitUpdate();
	}
}

const FText& UCharacterEditTattooBuilderTool::SetLastError(const FText& InError) const
{
	LastError = InError;
	return LastError;
}

FText UCharacterEditTattooBuilderTool::GetLastError() const
{
	return LastError;
}

void UCharacterEditTattooBuilderTool::BeginDestroy()
{
	if (!HasAnyFlags(RF_ClassDefaultObject))
	{
		// During GC nothing is committed and OnCommitted is not broadcast (listeners may be gone). An open batch is
		// dropped: its transaction is cancelled (no undo entry) so no transaction outlives the tool.
		if (EditDepth > 0)
		{
			EditDepth = 0;
#if WITH_EDITOR
			if (BatchTransaction)
			{
				BatchTransaction->Cancel();
				BatchTransaction.Reset();
			}
#endif
			BatchDescription = FText::GetEmpty();
		}
		if (StampRuntime)
		{
			for (TPair<uint64, FCharacterTattooBuilderStampRuntime::FJob>& Pair : StampRuntime->Running)
			{
				Pair.Value.bCancel->store(true);
			}
		}
		if (ViewportRuntime)
		{
			UE::CharacterEditTools::Tattoo::Private::CancelViewportJobs(*ViewportRuntime);
		}
	}
	Super::BeginDestroy();
}

void UCharacterEditTattooBuilderTool::CommitIfNotBatching(const FText& InDescription)
{
	if (EditDepth > 0 || WorkingState == State)
	{
		return;
	}

	{
#if WITH_EDITOR
		const FText& Label = !InDescription.IsEmpty() ? InDescription
			: (!TransactionSessionName.IsEmpty() ? TransactionSessionName : LOCTEXT("EditTattoosCommitAll", "Edit Tattoos"));
		FScopedTransaction Transaction(Label, !bSuppressCommit);
		Modify();
#endif
		State = WorkingState;
	}

	// ApplyWorking already fired OnChanged for this edit.
	if (!bSuppressCommit)
	{
		OnCommitted.Broadcast(FConstStructView());
	}
}

void UCharacterEditTattooBuilderTool::SelectLayerInternal(const FGuid& InLayerId)
{
	FName NewSurface = ActiveSurface;
	if (const FCharacterTattooBuilderLayer* Layer = WorkingState.FindLayer(InLayerId))
	{
		if (Layer->Kind == ECharacterTattooBuilderLayerKind::UV)
		{
			NewSurface = Layer->UV.Surface;
		}
		else if (Config && Config->FindSurface(Layer->Stamp.Anchor.Surface))
		{
			// The active surface follows the stamp's anchor surface.
			NewSurface = Layer->Stamp.Anchor.Surface;
		}
	}

	const FGuid NewSelection = WorkingState.FindLayer(InLayerId) ? InLayerId : FGuid();
	if (NewSelection == SelectedLayer && NewSurface == ActiveSurface)
	{
		return;
	}
	const bool bSelectionChanged = NewSelection != SelectedLayer;
	SelectedLayer = NewSelection;
	ActiveSurface = NewSurface;
	if (bSelectionChanged && UprightFrames)
	{
		// The upright-frame history restarts when the selected stamp changes, continuing from the new stamp's anchor.
		const FCharacterTattooBuilderLayer* Selected = WorkingState.FindLayer(SelectedLayer);
		if (Selected && Selected->Kind == ECharacterTattooBuilderLayerKind::Stamp && SkinSnapshot)
		{
			UprightFrames->Seed(*SkinSnapshot, Selected->Stamp.Anchor);
		}
		else
		{
			UprightFrames->Reset();
		}
	}
	OnSelectionChanged.Broadcast(SelectedLayer, ActiveSurface);
	OnSelectionChangedNative.Broadcast(SelectedLayer, ActiveSurface);
}

FText UCharacterEditTattooBuilderTool::GetSurfaceUnavailableReason(const FCharacterTattooBuilderSurfaceConfig& InSurface) const
{
	if (InSurface.UVMode != ECharacterTattooBuilderUVMode::Transfer)
	{
		return FText::GetEmpty();
	}

	const UCharacterTattooBuilderSurfaceData* SurfaceData = UE::CharacterEditTools::Tattoo::Private::FindSurfaceData(InSurface, BodyId);
	FText TransferError;
	if (SurfaceData && FCharacterTattooBuilderUVTransferBuffers::FindOrCreate(SurfaceData, &TransferError))
	{
		return FText::GetEmpty();
	}

	const FText SurfaceName = InSurface.DisplayName.IsEmpty() ? FText::FromName(InSurface.Name) : InSurface.DisplayName;
	if (SurfaceData)
	{
		return FText::Format(LOCTEXT("SurfaceTransferInvalid", "{0} tattoo transfer data for body '{1}' is unusable: {2}"),
			SurfaceName, FText::FromName(BodyId), TransferError);
	}
	return FText::Format(LOCTEXT("SurfaceUnavailable", "{0} tattoos are not available for body '{1}' yet."), SurfaceName, FText::FromName(BodyId));
}

void UCharacterEditTattooBuilderTool::BindSurfaceMaterials(FName InSurface)
{
	if (!Config || bShutdown)
	{
		return;
	}
	const FCharacterTattooBuilderSurfaceOutput* Output = Outputs.FindByPredicate([InSurface](const FCharacterTattooBuilderSurfaceOutput& InOutput) { return InOutput.Surface == InSurface; });
	const FCharacterTattooBuilderSurfaceMaterials* SurfaceMaterialSet = SurfaceMaterials.Find(InSurface);
	if (!Output || !SurfaceMaterialSet)
	{
		return;
	}

	TArray<UMaterialInstanceDynamic*> Live;
	for (const TWeakObjectPtr<UMaterialInstanceDynamic>& Material : SurfaceMaterialSet->Materials)
	{
		if (UMaterialInstanceDynamic* MID = Material.Get())
		{
			Live.Add(MID);
		}
	}
	UE::CharacterEditTools::Tattoo::BindSurface(Live, *Output, SurfaceMaterialSet->Binding, LoggedMissingParameterMaterials);
}


bool UCharacterEditTattooBuilderTool::BuildRequest(const FCharacterTattooBuilderState& InState, TConstArrayView<FCharacterTattooBuilderSurfaceOutput> InTargets,
	FCharacterTattooBuilderCompositeRequest& OutRequest, TArray<bool>& OutHasContent, TArray<uint64>& OutSurfaceKeys, bool bInForceResident) const
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	FText Unused;
	const bool bSupported = IsSupported(Unused);
	bool bReady = true;
	OutRequest.LayersPerPass = Config->Quality.LayersPerPass;
	OutRequest.StampDepthResolution = UE::CharacterEditTools::Tattoo::GetResolutionPixels(Config->Quality.StampDepthResolution);
	OutRequest.StampDepthBias = Config->Quality.StampDepthBias;

	// Layers with an issue are kept but left out of the composite (UV guard, stamp issues). LayerIssues tracks the working state at
	// the live map sizes; another state, or targets of another size (a bake), gets its own issues at the targets' sizes.
	TMap<FName, int32> TargetResolutions;
	bool bAtLiveResolutions = true;
	for (const FCharacterTattooBuilderSurfaceOutput& Target : InTargets)
	{
		const FCharacterTattooBuilderSurfaceConfig* Surface = Target.Color ? Config->FindSurface(Target.Surface) : nullptr;
		if (!Surface)
		{
			continue;
		}
		const int32 TargetResolution = static_cast<int32>(Target.Color->SizeX);
		TargetResolutions.Add(Target.Surface, TargetResolution);
		bAtLiveResolutions &= TargetResolution == UE::CharacterEditTools::Tattoo::GetResolutionPixels(GetOutputTextureResolution(*Surface));
	}
	TMap<FGuid, FCharacterTattooBuilderLayerIssue> OtherStateIssues;
	const TMap<FGuid, FCharacterTattooBuilderLayerIssue>* Issues = &LayerIssues;
	if (&InState != &WorkingState || !bAtLiveResolutions)
	{
		ComputeLayerIssues(InState, Config, BodyId, SkinSnapshot.Get(), StampRuntime ? &StampRuntime->Failures : nullptr, SurfaceOutputSettings, OtherStateIssues,
			&TargetResolutions);
		Issues = &OtherStateIssues;
	}
	FCharacterTattooBuilderState Renderable = InState;
	for (FCharacterTattooBuilderLayer& Layer : Renderable.Layers)
	{
		if (IsLeftOutByIssue(Layer, *Issues))
		{
			Layer.bVisible = false;
		}
	}

	// The cached projections of the contributing stamps (ResolveStamps launched the missing ones; those stay out until they land).
	const bool bGPUStamps = IsGPUStampMode(Config);
	TMap<FGuid, FCharacterTattooBuilderStampRuntime::FPatchPtr> Patches;
	if (SkinSnapshot && ProjectionCache && StampRuntime)
	{
		for (const FCharacterTattooBuilderLayer& Layer : Renderable.Layers)
		{
			if (Layer.Kind == ECharacterTattooBuilderLayerKind::Stamp && Layer.Contributes())
			{
				if (FCharacterTattooBuilderStampRuntime::FPatchPtr Patch = StampRuntime->FindProjection(ProjectionCache.Get(), MakeProjectionKey(Layer.Stamp, *SkinSnapshot, Config)))
				{
					Patches.Add(Layer.Id, MoveTemp(Patch));
				}
			}
		}
	}
	if (bGPUStamps && StampRuntime)
	{
		StampRuntime->PruneStampInputs();
	}
	TArray<FCharacterTattooBuilderSurfacePlan> Plans;
	UE::CharacterEditTools::Tattoo::BuildCompositionPlan(Renderable, SkinSnapshot.Get(), [&Patches, bGPUStamps](const FGuid& InLayerId, int32 InSurface)
	{
		const FCharacterTattooBuilderStampRuntime::FPatchPtr* Patch = Patches.Find(InLayerId);
		if (!Patch)
		{
			return false;
		}
		return bGPUStamps ? (*Patch)->ConnectedTriangles.IsValidIndex(InSurface) && !(*Patch)->ConnectedTriangles[InSurface].IsEmpty()
			: (*Patch)->PerSurface.IsValidIndex(InSurface) && (*Patch)->PerSurface[InSurface].IsValid();
	}, Plans);

	OutHasContent.Reset(InTargets.Num());
	OutSurfaceKeys.Reset(InTargets.Num());
	for (const FCharacterTattooBuilderSurfaceOutput& Target : InTargets)
	{
		const FCharacterTattooBuilderSurfaceConfig* Surface = Config->FindSurface(Target.Surface);
		// Each surface composites at the size of its target (the surface's output resolution, or the size GenerateOutputs was asked for).
		const int32 Resolution = Target.Color ? FMath::Max(1, static_cast<int32>(Target.Color->SizeX))
			: UE::CharacterEditTools::Tattoo::GetResolutionPixels(Surface ? GetOutputTextureResolution(*Surface) : ECharacterTattooBuilderResolution::Res2048);
		FCharacterTattooBuilderSurfaceRequest& SurfaceRequest = OutRequest.Surfaces.AddDefaulted_GetRef();
		SurfaceRequest.Surface = Target.Surface;
		SurfaceRequest.Resolution = Resolution;
		SurfaceRequest.ColorTarget = Target.Color;
		SurfaceRequest.AlphaTarget = Target.Alpha;
		SurfaceRequest.TargetGeneration = TargetGeneration;

		// Unsupported body or missing transfer data: the surface is cleared, its layers are kept.
		const bool bAvailable = Surface && bSupported && GetSurfaceUnavailableReason(*Surface).IsEmpty();
		const FCharacterTattooBuilderSurfacePlan* Plan = Plans.FindByPredicate([&Target](const FCharacterTattooBuilderSurfacePlan& InPlan) { return InPlan.Surface == Target.Surface; });
		const UCharacterTattooBuilderSurfaceData* SurfaceData = Surface ? FindSurfaceData(*Surface, BodyId) : nullptr;
		uint32 Key = HashCombine(GetTypeHash(Target.Color.Get()), GetTypeHash(Resolution));
		Key = HashCombine(Key, GetTypeHash(bAvailable));
		uint64 SurfaceKey = Key;
		if (bAvailable)
		{
			if (Surface->UVMode == ECharacterTattooBuilderUVMode::Transfer)
			{
				// The body's TattooUV -> UV0 triangles (cached per surface data asset and revision).
				FCharacterTattooBuilderTransferGeometry& Transfer = SurfaceRequest.Transfer.Emplace();
				Transfer.GutterPixels = Config->GetGutterPixels(Resolution);
				FText TransferError;
				Transfer.Buffers = FCharacterTattooBuilderUVTransferBuffers::FindOrCreate(SurfaceData, &TransferError);
				if (!Transfer.Buffers)
				{
					UE_LOGF(LogCharacterEditTools, Warning, "Tattoo builder '%ls': %ls has no usable UV transfer data on body '%ls': %ls",
						*ToolName.ToString(), *Target.Surface.ToString(), *BodyId.ToString(), *TransferError.ToString());
				}
				Key = HashCombine(Key, HashCombine(GetTypeHash(Transfer.Buffers.Get()), GetTypeHash(Transfer.GutterPixels)));
				Key = HashCombine(Key, GetTypeHash(Transfer.Buffers ? Transfer.Buffers->Revision : FString()));
			}

			for (const int32 StackIndex : Plan ? Plan->LayerIndices : TArray<int32>())
			{
				const FCharacterTattooBuilderLayer& Layer = Renderable.Layers[StackIndex];
				if (Layer.Artwork->IsCurrentlyVirtualTextured())
				{
					continue;
				}
				if (!PrepareArtwork(Layer.Artwork, bInForceResident))
				{
					bReady = false;
				}

				if (Layer.Kind == ECharacterTattooBuilderLayerKind::UV)
				{
					FCharacterTattooBuilderCompositeLayer& CompositeLayer = SurfaceRequest.Layers.AddDefaulted_GetRef();
					CompositeLayer.Id = Layer.Id;
					CompositeLayer.Artwork = Layer.Artwork;
					CompositeLayer.Center = FVector2f(Layer.UV.Center);
					CompositeLayer.Size = FVector2f(Layer.UV.Size);
					CompositeLayer.AngleRadians = FMath::DegreesToRadians(Layer.UV.RotationDegrees);
					CompositeLayer.Opacity = Layer.Opacity;
					CompositeLayer.StackIndex = StackIndex;
					continue;
				}

				const FCharacterTattooBuilderProjectedPatch& Patch = *Patches[Layer.Id];
				const int32 SnapshotSurface = SkinSnapshot->FindSurface(Target.Surface);
				FCharacterTattooBuilderCompositeStamp& CompositeStamp = SurfaceRequest.Stamps.AddDefaulted_GetRef();
				CompositeStamp.Id = Layer.Id;
				CompositeStamp.StackIndex = StackIndex;
				CompositeStamp.Artwork = Layer.Artwork;
				CompositeStamp.Opacity = Layer.Opacity;
				CompositeStamp.MinFacing = Layer.Stamp.MinFacing;
				if (bGPUStamps)
				{
					// GPU mode: projector + connected triangles of this surface + every occluder + the surface's vertex buffers (cached per geometry key).
					// The inputs are the same objects across requests (StampRuntime), so the compositor's buffer caches hit.
					CompositeStamp.Projector = Patch.Projector;
					CompositeStamp.ConnectedTriangles = StampRuntime->FindOrAddTriangles(Patches[Layer.Id], SnapshotSurface);
					CompositeStamp.Occluders = StampRuntime->FindOrAddOccluders(Patches[Layer.Id]);
					CompositeStamp.SurfaceGeometry = StampRuntime->FindOrAddGeometry(SnapshotSurface, *SkinSnapshot->Surfaces[SnapshotSurface]);
				}
				else
				{
					CompositeStamp.Patch = Patch.PerSurface[SnapshotSurface];
				}
			}
			SurfaceKey = CityHash128to64(Uint128_64(Key, Plan ? Plan->DirtyKey : uint64(0)));

			if (const TSharedPtr<const FCharacterTattooBuilderSkinMaskGeometry>* Mask = StampRuntime ? StampRuntime->SkinMasks.Find(Target.Surface) : nullptr;
				Mask && Config->Quality.bMaskToSkin)
			{
				SurfaceRequest.SkinMask = *Mask;
				SurfaceKey = CityHash128to64(Uint128_64(SurfaceKey, GetTypeHash((*Mask)->Key)));
			}
		}
		OutHasContent.Add(!SurfaceRequest.Layers.IsEmpty() || !SurfaceRequest.Stamps.IsEmpty());
		OutSurfaceKeys.Add(SurfaceKey);
	}
	return bReady;
}

void UCharacterEditTattooBuilderTool::SubmitUpdate()
{
	using namespace UE::CharacterEditTools::Tattoo::Private;

	if (!Config || bShutdown)
	{
		return;
	}
	// Offline tools have no live maps: only the stamp projections are started (off the game thread, WaitForIdle awaits them), so
	// ValidateForAssembly and GenerateOutputs find them cached.
	if (bOfflineGeneration)
	{
		ResolveStamps(WorkingState, /*bInSynchronous*/ false);
		return;
	}
	if (!Compositor || WorkingRevision <= SubmittedRevision)
	{
		return;
	}

	// Missing stamp projections run off the game thread; the previous maps stay until they land (IsBusy()).
	if (!ResolveStamps(WorkingState, /*bInSynchronous*/ false))
	{
		return;
	}

	const int64 Revision = WorkingRevision;
	// Live (uncommitted) edits composite the changed surfaces at InteractiveResolution; the compositors resample into the whole
	// target. The request is built at full resolution so unchanged surfaces keep their full-resolution maps (dirty keys).
	const int32 InteractiveResolution = Config->Quality.bUseInteractiveResolution ? UE::CharacterEditTools::Tattoo::GetResolutionPixels(Config->Quality.InteractiveResolution) : 0;
	const bool bLiveEdit = InteractiveResolution > 0 && WorkingState != State;

	FCharacterTattooBuilderCompositeRequest Request;
	Request.Revision = Revision;
	TArray<bool> HasContent;
	TArray<uint64> SurfaceKeys;
	const bool bForceResident = false;
	if (!BuildRequest(WorkingState, Outputs, Request, HasContent, SurfaceKeys, bForceResident))
	{
		// Artwork is streaming in. Without a renderer it never will; otherwise wait a little, then use the resident mips.
		if (FApp::CanEverRender())
		{
			const double Now = FPlatformTime::Seconds();
			if (ArtworkWaitStartSeconds <= 0.0)
			{
				ArtworkWaitStartSeconds = Now;
			}
			// Quality.ArtworkStreamingTimeoutSeconds, then the resident mips (a full-quality recomposite follows when streaming ends).
			const double StreamingTimeoutSeconds = FMath::Max(0.0, double(Config->Quality.ArtworkStreamingTimeoutSeconds));
			if (Now - ArtworkWaitStartSeconds < StreamingTimeoutSeconds)
			{
				// Retried on the next tick; IsBusy() stays true.
				return;
			}
			UE_LOGF(LogCharacterEditTools, Log, "Tattoo builder '%ls': artwork still streaming after %.1f s; compositing with the resident mips",
				*ToolName.ToString(), StreamingTimeoutSeconds);
			bSubmittedPartialArtwork = true;
		}
	}
	ArtworkWaitStartSeconds = 0.0;

	// Only surfaces whose contributions changed are recomposited (skin_routing.dirty_regions).
	TMap<FName, bool> HasContentBySurface;
	for (int32 Index = Request.Surfaces.Num() - 1; Index >= 0; --Index)
	{
		const FName Surface = Request.Surfaces[Index].Surface;
		if (const uint64* Submitted = SubmittedSurfaceKeys.Find(Surface); Submitted && *Submitted == SurfaceKeys[Index])
		{
			Request.Surfaces.RemoveAt(Index);
			// The completion of the request that drew it may be cancelled by this one: it carries the surface's content flag.
			if (const bool* bHadContent = StampRuntime->SubmittedHasContent.Find(Surface))
			{
				HasContentBySurface.Add(Surface, *bHadContent);
			}
			continue;
		}
		uint64 SubmittedKey = SurfaceKeys[Index];
		FCharacterTattooBuilderSurfaceRequest& SurfaceRequest = Request.Surfaces[Index];
		if (bLiveEdit && InteractiveResolution < SurfaceRequest.Resolution)
		{
			SurfaceRequest.Resolution = InteractiveResolution;
			if (SurfaceRequest.Transfer.IsSet())
			{
				SurfaceRequest.Transfer->GutterPixels = Config->GetGutterPixels(InteractiveResolution);
			}
			// The target shows an interactive map: the next full-resolution pass must not take it as up to date.
			SubmittedKey = CityHash128to64(Uint128_64(SubmittedKey, GetTypeHash(InteractiveResolution) ^ 0x1a7e5u));
			if (ViewportRuntime)
			{
				ViewportRuntime->InteractiveSurfaces.Add(Surface);
			}
		}
		else if (ViewportRuntime)
		{
			ViewportRuntime->InteractiveSurfaces.Remove(Surface);
		}
		SubmittedSurfaceKeys.Add(Surface, SubmittedKey);
		StampRuntime->SubmittedHasContent.Add(Surface, HasContent[Index]);
		HasContentBySurface.Add(Surface, HasContent[Index]);
	}

	const bool bInFlight = SubmittedRevision > CompletedRevision;
	SubmittedRevision = Revision;
	bUpdateRequested = false;
#if WITH_DEV_AUTOMATION_TESTS
	if (UE::CharacterEditTools::Tattoo::ToolTestHooks::FObserver* Observer = GetTestObserver(); Observer && Observer->OnSubmit)
	{
		Observer->OnSubmit(this, Request);
	}
#endif
	if (Request.Surfaces.IsEmpty() && !bInFlight)
	{
		// Nothing changed on any surface and nothing is in flight: the maps already show this revision (no compositor work).
		HandleCompositeDone(Revision, MoveTemp(HasContentBySurface));
		return;
	}
	Compositor->CancelBefore(Revision);
	Compositor->Submit(MoveTemp(Request), FOnCharacterTattooBuilderCompositeDone::CreateWeakLambda(this,
		[this, HasContentBySurface = MoveTemp(HasContentBySurface)](int64 InRevision, const FCharacterTattooBuilderCompositeStats& InStats)
		{
			HandleCompositeDone(InRevision, HasContentBySurface, InStats.bSucceeded);
		}));
}

void UCharacterEditTattooBuilderTool::HandleCompositeDone(int64 InRevision, TMap<FName, bool> InHasContent, bool bInSucceeded)
{
	if (bShutdown || InRevision < CompletedRevision)
	{
		return;
	}
	if (!bInSucceeded)
	{
		// Do not retain dirty keys for failed writes; the next update must retry every surface.
		CompletedRevision = InRevision;
		SubmittedSurfaceKeys.Reset();
		UE_LOGF(LogCharacterEditTools, Warning, "Tattoo builder '%ls': compositor failed revision %lld; outputs were not updated",
			*ToolName.ToString(), InRevision);
		return;
	}

	CompletedRevision = InRevision;
	for (FCharacterTattooBuilderSurfaceOutput& Output : Outputs)
	{
		// Skipped (unchanged) surfaces show this revision too.
		Output.Revision = InRevision;
		const bool* bHasContent = InHasContent.Find(Output.Surface);
		if (bHasContent && Output.bHasContent != *bHasContent)
		{
			Output.bHasContent = *bHasContent;
			BindSurfaceMaterials(Output.Surface);
		}
	}

	if (UE::CharacterEditTools::Tattoo::Private::IsInTattooToolFlush())
	{
		// Delivered inside a tool flush; the handlers run once the flush returns (they may wait or generate).
		UE::CharacterEditTools::Tattoo::Private::DeferTattooToolBroadcast([WeakThis = TWeakObjectPtr<UCharacterEditTattooBuilderTool>(this), InRevision]()
		{
			UCharacterEditTattooBuilderTool* Tool = WeakThis.Get();
			if (Tool && !Tool->bShutdown)
			{
				Tool->OnOutputsUpdatedNative.Broadcast(InRevision);
				Tool->OnOutputsUpdated.Broadcast(InRevision);
			}
		});
		return;
	}
	OnOutputsUpdatedNative.Broadcast(InRevision);
	OnOutputsUpdated.Broadcast(InRevision);
}

#undef LOCTEXT_NAMESPACE
