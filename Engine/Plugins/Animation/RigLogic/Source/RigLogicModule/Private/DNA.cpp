// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DNA.h"
#include "DNAUtils.h"

#include "ArchiveMemoryStream.h"
#include "DNAAssetCustomVersion.h"
#include "UObject/FortniteMainBranchObjectVersion.h"
#include "DNAReaderAdapter.h"
#include "DNAIndexMapping.h"
#include "DNAUtils.h"
#include "FMemoryResource.h"
#include "LegacyDNAAssetUtils.h"
#include "RigLogicMemoryStream.h"
#include "SharedRigRuntimeContext.h"
#include "riglogic/version/Version.h"
#if WITH_EDITOR
#include "Cooker/CookDependency.h"
#include "Cooker/CookDependencyContext.h"
#include "Cooker/CookEvents.h"
#endif

#if WITH_EDITORONLY_DATA
#include "EditorFramework/AssetImportData.h"
#endif
#if WITH_EDITOR
#include "Interfaces/ITargetPlatform.h"
#endif
#include "Engine/AssetUserData.h"
#include "Serialization/BufferArchive.h"
#include "Serialization/MemoryWriter.h"
#include "Misc/Paths.h"
#include "Misc/FileHelper.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "ObjectCacheContext.h"
#include "Components/ComponentInterfaces.h"
#include "HAL/LowLevelMemTracker.h"
#include "Animation/Skeleton.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"

#include "riglogic/RigLogic.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(DNA)

DEFINE_LOG_CATEGORY(LogDNA);

namespace UE::RigLogicModule::Private
{
	// Bump to force a recook of DNA assets embedding a RigLogic dump when the cooked layout
	// changes outside rl4's own snapshot version (feeds the incremental cook dependency hash
	// registered in UDNA::OnCookEvent).
	// 2: removed the short-lived UE-side framing (version stamp + size-prefixed byte array)
	//    that version 1 wrote; packages cooked with it must recook to the raw rl4 snapshot.
	constexpr uint16 CookedRigLogicDumpFormatVersion = 2;
}

namespace DNA_Helpers
{
	static TSharedPtr<IDNAReader> CopyDNA(const IDNAReader* Source)
	{
		TArray<uint8> MemoryBuffer;
		FRigLogicMemoryStream MemoryStream(&MemoryBuffer);
		SaveDNAToStream(Source, EDNADataLayer::All, &MemoryStream);
		MemoryStream.seek(0ul);
		return LoadDNAFromBuffer(&MemoryBuffer);
	}

	// Writes a minimum-runtime DNA payload (Definition layer + per-region/NN metadata) directly
	// to the supplied stream. Used by UDNA::Serialize's optimized cook-save path to avoid an
	// extra parse-back round-trip.
	static void WriteMinimumRuntimeDNAToStream(const IDNAReader* Source, dna::BoundedIOStream* OutStream)
	{
		auto DNAReader = Source->Unwrap();
		auto DNAWriter = rl4::makeScoped<dna::BinaryStreamWriter>(OutStream, FMemoryResource::Instance());

		DNAWriter->setFrom(DNAReader, dna::DataLayer::Definition);

		for (uint16 MI = DNAReader->getMeshCount(); MI > 0u; --MI)
		{
			const auto MeshIndex = static_cast<uint16>(MI - 1u);
			for (uint16 RI = DNAReader->getMeshRegionCount(MeshIndex); RI > 0u; --RI)
			{
				const auto RegionIndex = static_cast<uint16>(RI - 1u);
				DNAWriter->setMeshRegionName(MeshIndex, RegionIndex, DNAReader->getMeshRegionName(MeshIndex, RegionIndex));
			}
		}

		DNAWriter->write();
	}

	static TSharedPtr<IDNAReader> ReloadDNAReaderAs(TSharedPtr<IDNAReader> InDNAReader, const FDNAConfig& DNAConfig)
	{
		LLM_SCOPE_BYNAME(TEXT("Animation/RigLogic"));
		pma::ScopedPtr<dna::MemoryStream> MemoryStream = pma::makeScoped<dna::MemoryStream>();
		pma::ScopedPtr<dna::BinaryStreamWriter> DNAWriter = pma::makeScoped<dna::BinaryStreamWriter>(MemoryStream.get());
		DNAWriter->setFrom(InDNAReader->Unwrap());
		DNAWriter->write();
		MemoryStream->seek(0);
		return ReadDNAFromStream(MemoryStream.get(), DNAConfig);
	}

	static int32 AutoSelectImplicitlyLoadedLayers(int32 Layers)
	{
		// GeometryWithoutBlendShapes takes precedence over Geometry
		constexpr int32 GeometryBit = 1 << static_cast<uint8>(EDNADataLayerUIProxy::Geometry);
		constexpr int32 GeometryNoBSBit = 1 << static_cast<uint8>(EDNADataLayerUIProxy::GeometryNoBlendShapes);
		if (Layers & GeometryNoBSBit)
		{
			Layers &= ~GeometryBit;
		}

		static constexpr EDNADataLayer Mapping[] = {
			EDNADataLayer::Descriptor,                 // UIProxy::Descriptor = 0
			EDNADataLayer::Definition,                 // UIProxy::Definition = 1
			EDNADataLayer::Behavior,                   // UIProxy::Behavior = 2
			EDNADataLayer::Geometry,                   // UIProxy::Geometry = 3
			EDNADataLayer::GeometryWithoutBlendShapes, // UIProxy::GeometryNoBlendShapes = 4
			EDNADataLayer::MachineLearnedBehavior,     // UIProxy::MLBehavior = 5
			EDNADataLayer::RBFBehavior,                // UIProxy::RBFBehavior = 6
		};
		int32 Result = 0;
		for (int32 i = 0; i < UE_ARRAY_COUNT(Mapping); ++i)
		{
			if (Layers & (1 << i))
			{
				Result |= static_cast<int32>(Mapping[i]);
			}
		}
		return Result;
	}
}

#if WITH_EDITOR
// Snapshot meshes that have a cached DNAIndexMapping built against this DNA (cache populated by GetDNAIndexMapping calls).
// Pre-condition: caller must hold at least a read lock on the container's protecting lock for the duration of this call.
template <typename TKey>
static TSet<TWeakObjectPtr<USkeletalMesh>> SnapshotMeshesUsingDNAIndexMapping(const TMap<TKey, TSharedPtr<FDNAIndexMapping>>& DNAIndexMappingContainer)
{
	TSet<TWeakObjectPtr<USkeletalMesh>> Result;
	Result.Reserve(DNAIndexMappingContainer.Num());
	for (const auto& KV : DNAIndexMappingContainer)
	{
		if (KV.Key.SkeletalMesh.IsValid())
		{
			Result.Add(const_cast<USkeletalMesh*>(KV.Key.SkeletalMesh.Get()));
		}
	}
	return Result;
}
#endif // WITH_EDITOR

#if WITH_EDITOR
// Force the snapshotted meshes' components to re-run FAnimNode_RigLogic::CacheBones_AnyThread so they pick up
// the new (RigRuntimeContext, DNAIndexMapping) pair instead of the stale TSharedPtrs they cached at last init.
static void RefreshSkeletalMeshComponentsAnim(const TSet<TWeakObjectPtr<USkeletalMesh>>& MeshesToRefresh)
{
	if (MeshesToRefresh.IsEmpty())
	{
		return;
	}

	// FObjectCacheContext maintains a reverse index from USkinnedAsset to its
	// consuming ISkinnedMeshComponents, so we never have to walk every skinned
	// mesh component in the world. Stale weak ptrs (mesh GC'd between snapshot
	// and now) just resolve to nullptr and are skipped.
	FObjectCacheContextScope ObjectCacheScope;
	FObjectCacheContext& ObjectCache = ObjectCacheScope.GetContext();

	for (const TWeakObjectPtr<USkeletalMesh>& WeakMesh : MeshesToRefresh)
	{
		USkeletalMesh* Mesh = WeakMesh.Get();
		if (Mesh == nullptr)
		{
			continue;
		}

		for (ISkinnedMeshComponent* SkinnedComp : ObjectCache.GetSkinnedMeshComponents(Mesh))
		{
			IPrimitiveComponent* PrimComp = SkinnedComp != nullptr ? SkinnedComp->GetPrimitiveComponentInterface() : nullptr;
			USkeletalMeshComponent* SMC = PrimComp != nullptr ? PrimComp->GetUObject<USkeletalMeshComponent>() : nullptr;
			if (SMC != nullptr && !SMC->IsTemplate())
			{
				SMC->InitAnim(/*bForceReinit=*/true);
			}
		}
	}
}
#endif // WITH_EDITOR

#if WITH_EDITOR
static ERigLogicFloatingPointType ResolveFloatingPointTypeForPlatform(ERigLogicFloatingPointType InType, const ITargetPlatform* TargetPlatform)
{
	if (InType != ERigLogicFloatingPointType::Auto)
	{
		return InType;
	}

	// Desktop platforms default to Float, everything else to HalfFloat
	const FString PlatformGroup = TargetPlatform->GetPlatformInfo().PlatformGroupName.ToString();
	if (PlatformGroup == TEXT("Desktop"))
	{
		return ERigLogicFloatingPointType::Float;
	}
	return ERigLogicFloatingPointType::HalfFloat;
}
#endif // WITH_EDITOR

UDNA::UDNA() : MemoryResource(FMemoryResource::SharedInstance())
{
	Residency.SetOwner(this);
}

UDNA::~UDNA() = default;

void UDNA::BeginDestroy()
{
	Residency.BeginShutdown();
	Super::BeginDestroy();
}

bool UDNA::IsReadyForFinishDestroy()
{
	// A restore worker may still be reading our bulks; GC revisits rather than blocking on it.
	return Residency.HasWorkerFinished() && Super::IsReadyForFinishDestroy();
}

TSharedPtr<IDNAReader> UDNA::GetDNAReader()
{
	{
		UE::TReadScopeLock DNAScopeLock(DNAUpdateLock);
		if (DNAReader.IsValid())
		{
			return DNAReader;
		}
	}
	// Deferred cooked asset: the reader lives on the snapshot and is null while evicted.
	TSharedPtr<FSharedRigRuntimeContext> Context = Residency.GetContext();
	return Context.IsValid() ? Context->DNAReader : nullptr;
}

void UDNA::SetDNAReader(TSharedPtr<IDNAReader> SourceDNAReader, EDNACopyPolicy CopyPolicy, ERigLogicInitPolicy InitPolicy)
{
	LLM_SCOPE_BYNAME(TEXT("Animation/RigLogic"));
	Residency.OnOwnerAcquiredDNA();

	UE::TWriteScopeLock DNAScopeLock(DNAUpdateLock);

	DNAConfig.CoordinateSystem = SourceDNAReader->GetCoordinateSystem();
	DNAConfig.RotationSequence = SourceDNAReader->GetRotationSequence();
	DNAConfig.RotationSign = SourceDNAReader->GetRotationSign();
	DNAConfig.FaceWindingOrder = SourceDNAReader->GetFaceWindingOrder();
	DNAConfig.CoordinateSystemTransformPolicy = ECoordinateSystemTransformPolicy::Transform;

	if (CopyPolicy == EDNACopyPolicy::Copy)
	{
		DNAReader = DNA_Helpers::CopyDNA(SourceDNAReader.Get());
	}
	else
	{
		DNAReader = SourceDNAReader;
	}

	// Under Defer the caller rebuilds the context itself (e.g. RestoreLegacyUEMHCCompatibility).
	if (InitPolicy == ERigLogicInitPolicy::Initialize)
	{
		InvalidateRigRuntimeContext();
		InitializeRigRuntimeContext(DNAReader);
	}
}

void UDNA::InitializeForRuntimeFrom(UDNA* Other)
{
	// The copy shares Other's snapshot. A deferred source would be pinned by that shared pointer
	// and never evict, so copies of deferred assets are unsupported.
	ensureMsgf(!Other->Residency.IsEvictable(), TEXT("InitializeForRuntimeFrom is not supported on deferred-residency DNA %s"), *Other->GetPathName());

	Residency.OnOwnerAcquiredDNA();

	TSharedPtr<FSharedRigRuntimeContext> SharedContext = Other->GetRigRuntimeContext();
	{
		UE::TWriteScopeLock DNAScopeLock(DNAUpdateLock);
		DNAConfig = Other->DNAConfig;
		DNAReader = SharedContext.IsValid() ? SharedContext->DNAReader : nullptr;
		bKeepDNAAfterInitialization = Other->bKeepDNAAfterInitialization;
		bUseOptimizedCooking = Other->bUseOptimizedCooking;
		bDeferRuntimeUntilRequested = Other->bDeferRuntimeUntilRequested;
	}
	Residency.SetContext(SharedContext);

#if WITH_EDITORONLY_DATA
	AssetImportData = nullptr;
#endif
}

void UDNA::InvalidateRigRuntimeContext()
{
	Residency.SetContext(nullptr);
}

void UDNA::InitializeRigRuntimeContext(TSharedPtr<IDNAReader> ReaderForRigLogic)
{
	LLM_SCOPE_BYNAME(TEXT("Animation/RigLogic"));

	if (!ReaderForRigLogic.IsValid())
	{
		return;
	}

	TSharedPtr<FRigLogic> RigLogic = FRigLogic::Create(ReaderForRigLogic.Get(), RigLogicConfiguration);
	if (RigLogic.IsValid())
	{
		Residency.SetContext(MakeShared<FSharedRigRuntimeContext>(ReaderForRigLogic, RigLogic));
	}
#if !WITH_EDITOR
	if (!bKeepDNAAfterInitialization)
	{
		ReaderForRigLogic->Unload(EDNADataLayer::Behavior);
		ReaderForRigLogic->Unload(EDNADataLayer::Geometry);
		ReaderForRigLogic->Unload(EDNADataLayer::MachineLearnedBehavior);
		ReaderForRigLogic->Unload(EDNADataLayer::RBFBehavior);
	}
#endif
}

TSharedPtr<FSharedRigRuntimeContext> UDNA::GetRigRuntimeContext()
{
	LLM_SCOPE_BYNAME(TEXT("Animation/RigLogic"));
	return Residency.GetContext();
}

TSharedPtr<FDNAIndexMapping> UDNA::GetDNAIndexMapping(const USkeleton* Skeleton, const USkeletalMesh* SkeletalMesh)
{
	TSharedPtr<FSharedRigRuntimeContext> Context = GetRigRuntimeContext();
	return Context.IsValid() ? Context->GetOrCreateIndexMapping(Skeleton, SkeletalMesh) : nullptr;
}

FRigRuntimeResidency& UDNA::GetResidency()
{
	return Residency;
}

void UDNA::RestoreLegacyUEMHCCompatibility()
{
	LLM_SCOPE_BYNAME(TEXT("Animation/RigLogic"));

	// Hold DNAUpdateLock for the whole function so all DNAReader/DNAConfig reads and writes
	// are consistent with respect to concurrent readers.
	UE::TWriteScopeLock DNAScopeLock(DNAUpdateLock);

	if (!DNAReader.IsValid())
	{
		return;
	}

	// Backwards-compatible with the legacy broken pipeline (UEMHC):
	//   - DNAReader must end up in Source (Maya) space, wrapped in FLegacyDNAReader so geometry
	//     queries apply the historical Maya->UE swizzle that UEMHC consumers depend on.
	//   - RigLogic is initialized from a separate reader containing Legacy-space data.
	// Note on wrapper class: FDNAReader and FLegacyDNAReader return different values for
	// geometry-layer queries (vertex positions/normals, blend shape deltas, neutral joint
	// transforms) but identical values for everything else. The DNAReader fast path therefore
	// requires the wrapper class to already be FLegacyDNAReader; the RigLogic init fast path
	// does not, because FRigLogic uses Reader->Unwrap() and consumers of RigRuntimeContext->DNAReader
	// (FDNAIndexMapping, FRigUnit_RigLogic_Data) only call functions that both wrappers delegate identically.
	const FDNAConfig SourceDNAConfig = FDNAConfig::Source(ECoordinateSystemTransformPolicy::Transform);
	const FDNAConfig LegacyDNAConfig = FDNAConfig::Legacy(ECoordinateSystemTransformPolicy::Transform);

	// The Legacy reader is consumed only by RigLogic init (and its retained reference inside
	// FSharedRigRuntimeContext, which downstream code uses for non-geometry queries). Skip
	// parsing the Geometry layer to save the largest portion of the per-call cost.
	const FDNAConfig LegacyDNAConfigForRigLogic = [&]
	{
		FDNAConfig Cfg = LegacyDNAConfig;
		Cfg.Layers = static_cast<int32>(EDNADataLayer::RBFBehavior | EDNADataLayer::MachineLearnedBehavior);
		return Cfg;
	}();

	const FCoordinateSystem CurrentCoordinateSystem = DNAReader->GetCoordinateSystem();
	const ERotationSequence CurrentRotationSequence = DNAReader->GetRotationSequence();
	const FRotationSign CurrentRotationSign = DNAReader->GetRotationSign();
	const EFaceWindingOrder CurrentFaceWindingOrder = DNAReader->GetFaceWindingOrder();

	// RigLogic ignores Geometry, so winding is irrelevant; wrapper class is also irrelevant here
	// (see comment above) -- we only need the data to already be in Legacy space.
	const bool bAlreadyLegacy = (CurrentCoordinateSystem == LegacyDNAConfig.CoordinateSystem &&
								 CurrentRotationSequence == LegacyDNAConfig.RotationSequence &&
								 CurrentRotationSign == LegacyDNAConfig.RotationSign);

	// DNAReader is consumed for geometry too, so winding AND wrapper class both matter here.
	const bool bAlreadySource = DNAReader->IsLegacyWrapped() &&
								(CurrentCoordinateSystem == SourceDNAConfig.CoordinateSystem &&
								 CurrentRotationSequence == SourceDNAConfig.RotationSequence &&
								 CurrentRotationSign == SourceDNAConfig.RotationSign &&
								 CurrentFaceWindingOrder == SourceDNAConfig.FaceWindingOrder);

	// Compute the union of layers required by the readers that will parse from the stream.
	// When SourceReader can alias the existing DNAReader (bAlreadySource), the stream only
	// needs to feed the Legacy read, which never reads Geometry -- so we can skip serializing
	// the Geometry layer entirely (it's the bulk of MetaHuman body DNA size). When the Source
	// read needs to parse from the stream too, the stream must contain Geometry.
	EDNADataLayer RequiredLayers = static_cast<EDNADataLayer>(0);
	if (!bAlreadyLegacy)
	{
		RequiredLayers |= EDNADataLayer::RBFBehavior | EDNADataLayer::MachineLearnedBehavior;
	}
	if (!bAlreadySource)
	{
		RequiredLayers |= EDNADataLayer::All;
	}

	// Lazily serialize at most once, only if some conversion is actually needed.
	pma::ScopedPtr<dna::MemoryStream> MemoryStream;
	pma::ScopedPtr<dna::BinaryStreamWriter> DNAWriter;
	auto EnsureSerialized = [&]
		{
			if (!MemoryStream)
			{
				MemoryStream = pma::makeScoped<dna::MemoryStream>();
				DNAWriter = pma::makeScoped<dna::BinaryStreamWriter>(MemoryStream.get());
				DNAWriter->setFrom(DNAReader->Unwrap(), CalculateDNADataLayerBitmask(RequiredLayers));
				DNAWriter->write();
			}
			MemoryStream->seek(0);
		};

	// LegacyReader is the temporary reader used only to construct FRigLogic (and is retained
	// inside FSharedRigRuntimeContext for downstream non-geometry queries). We don't need to
	// mutate UDNA::DNAReader to it -- pass it directly to InitializeRigRuntimeContext below.
	TSharedPtr<IDNAReader> LegacyReader;
	if (bAlreadyLegacy)
	{
		LegacyReader = DNAReader;
	}
	else
	{
		EnsureSerialized();
		LegacyReader = ReadDNAFromStream(MemoryStream.get(), LegacyDNAConfigForRigLogic);
	}

	// SourceReader is the reader that ends up as UDNA::DNAReader. Geometry layer is required
	// here -- UEMHC consumers query vertex positions, normals, and blend shape deltas through
	// UDNA::DNAReader.
	TSharedPtr<IDNAReader> SourceReader;
	if (bAlreadySource)
	{
		SourceReader = DNAReader;
	}
	else
	{
		EnsureSerialized();
		SourceReader = ReadDNAFromStream(MemoryStream.get(), SourceDNAConfig);
	}

	InvalidateRigRuntimeContext();
	InitializeRigRuntimeContext(LegacyReader);

	// Only overwrite the coord-system-related fields. Wholesale-assigning DNAConfig = LegacyDNAConfig
	// here would silently reset user-tunable fields (Layers, MaxLODPerPlatform, MinLODPerPlatform,
	// ExactLODs) to their UPROPERTY defaults, which causes property-panel edits routed through
	// PostEditChangeProperty's Legacy-shape branch to revert on the next refresh.
	DNAConfig.CoordinateSystemTransformPolicy = LegacyDNAConfig.CoordinateSystemTransformPolicy;
	DNAConfig.CoordinateSystem = LegacyDNAConfig.CoordinateSystem;
	DNAConfig.RotationSign = LegacyDNAConfig.RotationSign;
	DNAConfig.RotationSequence = LegacyDNAConfig.RotationSequence;
	DNAConfig.FaceWindingOrder = LegacyDNAConfig.FaceWindingOrder;

	DNAReader = SourceReader;
}

bool UDNA::Init(const FString& DNAFilename)
{
	return Init(DNAFilename, {});
}

bool UDNA::Init(const FString& DNAFilename, const FDNAConfig& InDNAConfig)
{
	LLM_SCOPE_BYNAME(TEXT("Animation/RigLogic"));

	if (!rl4::Status::isOk())
	{
		UE_LOGF(LogDNA, Warning, "%s", rl4::Status::get().message);
	}

#if WITH_EDITORONLY_DATA
	AssetImportData = NewObject<UAssetImportData>(this, TEXT("AssetImportData"));
	TArray<FAssetImportInfo::FSourceFile> SourceFiles = { FAssetImportInfo::FSourceFile(DNAFilename) };
	AssetImportData->SetSourceFiles(MoveTemp(SourceFiles));
#endif

	if (!FPaths::FileExists(DNAFilename))
	{
		UE_LOGF(LogDNA, Error, "DNA file %ls doesn't exist!", *DNAFilename);
		return false;
	}

	// Temporary buffer for the DNA file
	TArray<uint8> TempFileBuffer;

	if (!FFileHelper::LoadFileToArray(TempFileBuffer, *DNAFilename)) //load entire DNA file into the array
	{
		UE_LOGF(LogDNA, Error, "Couldn't read DNA file %ls!", *DNAFilename);
		return false;
	}

#if WITH_EDITOR
	TSet<TWeakObjectPtr<USkeletalMesh>> MeshesToRefresh;
	if (TSharedPtr<FSharedRigRuntimeContext> Context = GetRigRuntimeContext())
	{
		UE::TReadScopeLock MappingScopeLock(Context->MappingLock);
		MeshesToRefresh = SnapshotMeshesUsingDNAIndexMapping(Context->IndexMappings);
	}
#endif

	{
		UE::TWriteScopeLock DNAScopeLock(DNAUpdateLock);

		DNAConfig = InDNAConfig;
		TSharedPtr<IDNAReader> NewReader = LoadDNAFromBuffer(&TempFileBuffer, DNAConfig);
		if (!NewReader.IsValid())
		{
			return false;
		}

		DNAReader = MoveTemp(NewReader);
		Residency.OnOwnerAcquiredDNA();
		InvalidateRigRuntimeContext();
		InitializeRigRuntimeContext(DNAReader);
	}

#if WITH_EDITOR
	RefreshSkeletalMeshComponentsAnim(MeshesToRefresh);
#endif

	return true;
}

void UDNA::Serialize(FArchive& Ar)
{
	LLM_SCOPE_BYNAME(TEXT("Animation/RigLogic"));

	Super::Serialize(Ar);

	Ar.UsingCustomVersion(FDNAAssetCustomVersion::GUID);
	Ar.UsingCustomVersion(FFortniteMainBranchObjectVersion::GUID);

	// CDO has no DNA payload to (de)serialize.
	if (HasAnyFlags(RF_ClassDefaultObject))
	{
		return;
	}

	UE::TWriteScopeLock DNAScopeLock(DNAUpdateLock);

	if (Ar.CustomVer(FDNAAssetCustomVersion::GUID) >= FDNAAssetCustomVersion::BeforeCustomVersionWasAdded)
	{
		if (Ar.IsLoading())
		{
			if (Ar.CustomVer(FDNAAssetCustomVersion::GUID) == FDNAAssetCustomVersion::BeforeCustomVersionWasAdded)
			{
				// This code is referring to version where DNA Asset had different readers for Behavior and Geometry data of the DNA file
				FArchiveMemoryStream BehaviorStream(&Ar);
				const EDNADataLayer BehaviorLayers = (
					EDNADataLayer::Behavior |
					EDNADataLayer::MachineLearnedBehavior |
					EDNADataLayer::RBFBehavior
					);
				DNAConfig = FDNAConfig::Legacy();
				DNAConfig.Layers = static_cast<int32>(BehaviorLayers);
				TSharedPtr<IDNAReader> BehaviorReader = LoadDNAFromStream(&BehaviorStream, DNAConfig);
				// Geometry data is always present (even if only as an empty placeholder), just so the uasset
				// format remains consistent between editor and non-editor builds
				FArchiveMemoryStream GeometryStream(&Ar);
				DNAConfig.Layers = static_cast<int32>(EDNADataLayer::Geometry);
				TSharedPtr<IDNAReader> GeometryReader = LoadDNAFromStream(&GeometryStream, DNAConfig);

				pma::ScopedPtr<dna::MemoryStream> MemoryStream = pma::makeScoped<dna::MemoryStream>();
				pma::ScopedPtr<dna::BinaryStreamWriter> DnaWriter = pma::makeScoped<dna::BinaryStreamWriter>(MemoryStream.get());
#if WITH_EDITORONLY_DATA
				DnaWriter->setFrom(GeometryReader->Unwrap(), dna::DataLayer::Geometry);
#endif
				DnaWriter->setFrom(BehaviorReader->Unwrap(), CalculateDNADataLayerBitmask(BehaviorLayers));
				DnaWriter->write();
				MemoryStream->seek(0);
				// Now with combined DNA streams we can read the provided memory stream into unified DNAReader
				DNAConfig.CoordinateSystemTransformPolicy = ECoordinateSystemTransformPolicy::Transform;
				DNAConfig.Layers = static_cast<int32>(EDNADataLayer::All);
				DNAReader = LoadDNAFromStream(MemoryStream.get(), DNAConfig);
				InvalidateRigRuntimeContext();
				InitializeRigRuntimeContext(DNAReader);
			}
			else if (bUseOptimizedCooking && Ar.IsLoadingFromCookedPackage() && (Ar.CustomVer(FDNAAssetCustomVersion::GUID) >= FDNAAssetCustomVersion::IntroduceOptimizedSerializationDuringCooking))
			{
				// Read already initialized RigLogic state from archive with minimum necessary DNA data
				bool IsValid = false;
				Ar << IsValid;
				if (IsValid)
				{
					if (Ar.CustomVer(FFortniteMainBranchObjectVersion::GUID) >= FFortniteMainBranchObjectVersion::RigLogicStreamableRuntimeDump)
					{
						Residency.SerializeBulks(Ar, this);
						if (!Residency.OnCookedPackageLoaded(bDeferRuntimeUntilRequested, RigLogicConfiguration))
						{
							UE_LOGF(LogDNA, Error, "Failed to restore RigLogic dump in cooked DNA asset %ls (runtime RigLogicLib %u.%u); the asset must be recooked. Animation will be disabled.", *GetPathName(), RL_MAJOR_VERSION, RL_MINOR_VERSION);
						}
						else if (TSharedPtr<FSharedRigRuntimeContext> LoadedContext = Residency.GetContext())
						{
							DNAReader = LoadedContext->DNAReader;
						}
					}
					else
					{
						// Legacy layout: MinRuntimeDNA inline, then the rl4 snapshot. Already LOD-filtered at
						// cook, so no DNAConfig here.
						{
							FArchiveMemoryStream DNAStream(&Ar);
							DNAReader = LoadDNAFromStream(&DNAStream, FDNAConfig());
						}

						TSharedPtr<FRigLogic> RigLogic = FRigLogic::CreateFromArchive(&Ar, RigLogicConfiguration);

						if (RigLogic.IsValid())
						{
							Residency.SetContext(MakeShared<FSharedRigRuntimeContext>(DNAReader, RigLogic));
						}
						else
						{
							UE_LOGF(LogDNA, Error, "Failed to restore RigLogic dump in cooked DNA asset %ls (runtime RigLogicLib %u.%u); the asset must be recooked. Animation will be disabled.", *GetPathName(), RL_MAJOR_VERSION, RL_MINOR_VERSION);
							// Skip stale cooked asset data
							if (Ar.GetLinker() == nullptr && Ar.Tell() < Ar.TotalSize())
							{
								Ar.Seek(Ar.TotalSize());
							}
						}
					}
				}
			}
			else if (Ar.CustomVer(FDNAAssetCustomVersion::GUID) <= FDNAAssetCustomVersion::GeneralizedCoordinateSystemConversion)
			{
				FArchiveMemoryStream DNAStream(&Ar);
				EDNADataLayer DNALayers = (
					EDNADataLayer::Behavior |
					EDNADataLayer::MachineLearnedBehavior |
					EDNADataLayer::RBFBehavior
					);

				if (!Ar.IsCooking())
				{
					DNALayers |= EDNADataLayer::Geometry;
				}

				if (Ar.CustomVer(FDNAAssetCustomVersion::GUID) < FDNAAssetCustomVersion::GeneralizedCoordinateSystemConversion)
				{
					DNAConfig = FDNAConfig::Legacy(ECoordinateSystemTransformPolicy::Transform);
				}
				DNAConfig.Layers = static_cast<int32>(DNALayers);
				DNAReader = LoadDNAFromStream(&DNAStream, DNAConfig);
				// For future asset reimports, this must migrate to Transform
				DNAConfig.CoordinateSystemTransformPolicy = ECoordinateSystemTransformPolicy::Transform;

				// Handle broken asset data
				const bool IsSameCoordinateSystem = (DNAReader->GetCoordinateSystem() == DNAConfig.CoordinateSystem &&
													DNAReader->GetRotationSequence() == DNAConfig.RotationSequence &&
													DNAReader->GetRotationSign() == DNAConfig.RotationSign &&
													DNAReader->GetFaceWindingOrder() == DNAConfig.FaceWindingOrder);
				if ((Ar.CustomVer(FDNAAssetCustomVersion::GUID) >= FDNAAssetCustomVersion::GeneralizedCoordinateSystemConversion) && !IsSameCoordinateSystem)
				{
					if (DNAReader->GetCoordinateSystem() == DNAConfig.CoordinateSystem)
					{
						// Coordinate system matches but rotation signs not, these are new assets created in the intermediate stage where the implementation incorrectly
						// assigned positive rotation signs for the destination UE system
						DNAConfig.CoordinateSystemTransformPolicy = ECoordinateSystemTransformPolicy::Transform;
						DNAReader = DNA_Helpers::ReloadDNAReaderAs(DNAReader, DNAConfig);
					}
					else
					{
						// New asset but old coordinate system (UEMHC makes these types), legacy data
						DNAConfig = FDNAConfig::Legacy(ECoordinateSystemTransformPolicy::Transform);
						DNAConfig.Layers = static_cast<int32>(DNALayers);
						DNAReader = DNA_Helpers::ReloadDNAReaderAs(DNAReader, DNAConfig);
					}
				}

				InvalidateRigRuntimeContext();
				InitializeRigRuntimeContext(DNAReader);
			}
			else
			{
				FArchiveMemoryStream DNAStream(&Ar);
				DNAReader = LoadDNAFromStream(&DNAStream, DNAConfig);
				InvalidateRigRuntimeContext();
				InitializeRigRuntimeContext(DNAReader);
			}
		}
		else if (Ar.IsSaving())
		{
			if (bUseOptimizedCooking && Ar.IsCooking() && (Ar.CustomVer(FDNAAssetCustomVersion::GUID) >= FDNAAssetCustomVersion::IntroduceOptimizedSerializationDuringCooking))
			{
				// Determine the source reader and RigLogic to write. By default we use the
				// host-built reader and the live RigLogic. If the cook target's resolved
				// LOD / RigLogic config differs from the host's, we rebuild both with the
				// cook-target values so the cooked archive contains data matching the target
				// -- including the Definition-layer entries written via WriteMinimumRuntimeDNAToStream,
				// whose output is filtered by MaxLOD/MinLOD (joint, mesh, blend-shape names, etc.).
				// The context can legitimately be null here: InitializeRigRuntimeContext leaves it
				// unset when FRigLogic creation from the DNA reader fails.
				IDNAReader* SourceReader = DNAReader.Get();
				TSharedPtr<FSharedRigRuntimeContext> HostContext = Residency.GetContext();
				TSharedPtr<FRigLogic> RigLogic = HostContext.IsValid() ? HostContext->RigLogic : nullptr;
				TSharedPtr<IDNAReader> CookedDNA;  // kept alive across the writes below when bNeedsRebuild

#if WITH_EDITOR
				if (DNAReader.IsValid() && RigLogic.IsValid())
				{
					// PreSave has already flattened DNAConfig.* and RigLogicConfiguration.*
					// per-platform fields into Default for the cook target, so GetDefault()
					// returns the resolved cook-target value here.
					const int32 CookMaxLOD = DNAConfig.MaxLODPerPlatform.GetDefault();
					const int32 CookMinLOD = DNAConfig.MinLODPerPlatform.GetDefault();
					const ERigLogicCalculationType CookCalcType = static_cast<ERigLogicCalculationType>(RigLogicConfiguration.CalculationTypePerPlatform.GetDefault());
					const ERigLogicFloatingPointType CookFPType = static_cast<ERigLogicFloatingPointType>(RigLogicConfiguration.FloatingPointTypePerPlatform.GetDefault());
					const ERigLogicFloatingPointModel CookFPModel = static_cast<ERigLogicFloatingPointModel>(RigLogicConfiguration.FloatingPointModelPerPlatform.GetDefault());

					// Host snapshots: the FDNAConfig the reader was built with on this host
					// (cached at reader construction by ResolveDNAConfigForHost) and the
					// FRigLogicConfiguration the live FRigLogic instance was built with
					// (FRigLogic stores its own copy, untouched by PreSave). Both are
					// already resolved to scalar values, so GetDefault() avoids applying
					// the editor's global preview-platform override.
					const FDNAConfig& HostDNAConfig = DNAReader->GetConfig();
					const FRigLogicConfiguration& HostRigLogicConfig = RigLogic->GetConfiguration();

					const bool bNeedsRebuild =
						CookMaxLOD != HostDNAConfig.MaxLODPerPlatform.GetDefault()
						|| CookMinLOD != HostDNAConfig.MinLODPerPlatform.GetDefault()
						|| CookCalcType != static_cast<ERigLogicCalculationType>(HostRigLogicConfig.CalculationTypePerPlatform.GetDefault())
						|| CookFPType != static_cast<ERigLogicFloatingPointType>(HostRigLogicConfig.FloatingPointTypePerPlatform.GetDefault())
						|| CookFPModel != static_cast<ERigLogicFloatingPointModel>(HostRigLogicConfig.FloatingPointModelPerPlatform.GetDefault());

					if (bNeedsRebuild)
					{
						FDNAConfig CookTargetDNAConfig = DNAConfig;
						CookTargetDNAConfig.MaxLODPerPlatform = FPerPlatformInt(CookMaxLOD);
						CookTargetDNAConfig.MinLODPerPlatform = FPerPlatformInt(CookMinLOD);

						FRigLogicConfiguration CookTargetRigLogicConfig = RigLogicConfiguration;
						CookTargetRigLogicConfig.CalculationTypePerPlatform = FPerPlatformERigLogicCalculationType(CookCalcType);
						CookTargetRigLogicConfig.FloatingPointTypePerPlatform = FPerPlatformERigLogicFloatingPointType(CookFPType);
						CookTargetRigLogicConfig.FloatingPointModelPerPlatform = FPerPlatformERigLogicFloatingPointModel(CookFPModel);

						// The rebuilt reader and RigLogic use a different configuration than the
						// validated live instances, so both can fail independently of them. A
						// failure forces IsValid=false below (cooked as empty RigLogic state).
						CookedDNA = DNA_Helpers::ReloadDNAReaderAs(DNAReader, CookTargetDNAConfig);
						if (CookedDNA.IsValid())
						{
							SourceReader = CookedDNA.Get();
							RigLogic = FRigLogic::Create(SourceReader, CookTargetRigLogicConfig);
						}
						else
						{
							RigLogic = nullptr;
						}
						if (!RigLogic.IsValid())
						{
							UE_LOGF(LogDNA, Error, "Cook-target RigLogic rebuild failed for %ls; cooking empty RigLogic state (no facial animation at runtime).", *GetPathName());
						}
					}
				}
#endif  // WITH_EDITOR

				// Written BEFORE the state so the load side can skip cleanly. Covers: no reader,
				// failed host initialization (null RigRuntimeContext), and a failed cook-target
				// rebuild above.
				bool IsValid = DNAReader.IsValid() && RigLogic.IsValid();
				Ar << IsValid;
				if (IsValid)
				{
					TArray<uint8> MinBytes;
					{
						FMemoryWriter MinWriter(MinBytes, /*bIsPersistent=*/true);
						FArchiveMemoryStream MinStream(&MinWriter);
						DNA_Helpers::WriteMinimumRuntimeDNAToStream(SourceReader, &MinStream);
					}

					TArray<uint8> DumpBytes;
					{
						FMemoryWriter DumpWriter(DumpBytes, /*bIsPersistent=*/true);
						RigLogic->Dump(&DumpWriter);
					}

					// Staged on this editor object; non-inline payloads are appended by the linker after
					// export serialization. PostSaveRoot frees them.
					Residency.StageCookPayload(MinBytes, DumpBytes, bDeferRuntimeUntilRequested);
					Residency.SerializeBulks(Ar, this);
				}
			}
			else
			{
				const IDNAReader* ReaderPtr = DNAReader.IsValid() ? DNAReader.Get() : nullptr;
				FArchiveMemoryStream DNAStream(&Ar);
				SaveDNAToStream(ReaderPtr, static_cast<EDNADataLayer>(DNAConfig.Layers), &DNAStream);
			}
		}
	}
}

void UDNA::PreSave(FObjectPreSaveContext SaveContext)
{
	Super::PreSave(SaveContext);

#if WITH_EDITOR
	if (SaveContext.IsCooking())
	{
		const ITargetPlatform* Platform = SaveContext.GetTargetPlatform();
		if (Platform)
		{
			const FName PlatformName = *Platform->IniPlatformName();

			// Flatten per-platform values into Default for the cooked build.
			// The PerPlatform map is WITH_EDITORONLY_DATA and will be stripped,
			// so Default must hold the resolved value for this platform.

			// DNAConfig
			DNAConfig.MaxLODPerPlatform.Default = DNAConfig.MaxLODPerPlatform.GetValueForPlatform(PlatformName);
			DNAConfig.MinLODPerPlatform.Default = DNAConfig.MinLODPerPlatform.GetValueForPlatform(PlatformName);

			// RigLogicConfiguration
			RigLogicConfiguration.CalculationTypePerPlatform.Default = RigLogicConfiguration.CalculationTypePerPlatform.GetValueForPlatform(PlatformName);
			RigLogicConfiguration.FloatingPointTypePerPlatform.Default = static_cast<int32>(ResolveFloatingPointTypeForPlatform(RigLogicConfiguration.FloatingPointTypePerPlatform.GetEnumValueForPlatform(PlatformName), Platform));
			RigLogicConfiguration.FloatingPointModelPerPlatform.Default = static_cast<int32>(RigLogicConfiguration.FloatingPointModelPerPlatform.GetEnumValueForPlatform(PlatformName));
			RigLogicConfiguration.EnableMultiThreadMLComputePerPlatform.Default = RigLogicConfiguration.EnableMultiThreadMLComputePerPlatform.GetValueForPlatform(PlatformName);
		}
	}
#endif
}

void UDNA::PostSaveRoot(FObjectPostSaveRootContext SaveContext)
{
	Super::PostSaveRoot(SaveContext);

	if (SaveContext.IsCooking())
	{
		Residency.ReleaseStagedCookPayload();
	}
}

void UDNA::PostLoad()
{
	Super::PostLoad();

#if WITH_EDITOR
	// The legacy fixup rebuilds RigLogic from the DNA stream. Cooked packages strip the behavior
	// data it needs (RigLogic ships pre-built instead), so rebuilding here would empty the rig.
	if (GetPackage()->HasAnyPackageFlags(PKG_Cooked))
	{
		return;
	}

	if (!DNAReader.IsValid())
	{
		return;
	}

	const FDNAConfig LegacyConfig = FDNAConfig::Legacy();
	if (DNAConfig.CoordinateSystem == LegacyConfig.CoordinateSystem &&
		DNAConfig.RotationSign == LegacyConfig.RotationSign &&
		DNAConfig.RotationSequence == LegacyConfig.RotationSequence &&
		DNAConfig.FaceWindingOrder == LegacyConfig.FaceWindingOrder)
	{
		RestoreLegacyUEMHCCompatibility();
	}
#endif
}

#if WITH_EDITOR
void UDNA::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	if (PropertyChangedEvent.MemberProperty == nullptr)
	{
		return;
	}

	const FName& MemberPropertyName = PropertyChangedEvent.MemberProperty->GetFName();
	const bool bRigLogicConfigChanged = (MemberPropertyName == GET_MEMBER_NAME_CHECKED(UDNA, RigLogicConfiguration));
	const bool bDNAConfigChanged      = (MemberPropertyName == GET_MEMBER_NAME_CHECKED(UDNA, DNAConfig));

	if (!bRigLogicConfigChanged && !bDNAConfigChanged)
	{
		return;
	}

	TSet<TWeakObjectPtr<USkeletalMesh>> MeshesToRefresh;
	if (TSharedPtr<FSharedRigRuntimeContext> Context = GetRigRuntimeContext())
	{
		UE::TReadScopeLock MappingScopeLock(Context->MappingLock);
		MeshesToRefresh = SnapshotMeshesUsingDNAIndexMapping(Context->IndexMappings);
	}

	if (bRigLogicConfigChanged)
	{
		UE::TWriteScopeLock DNAScopeLock(DNAUpdateLock);
		InvalidateRigRuntimeContext();
		InitializeRigRuntimeContext(DNAReader);
	}
	else if (bDNAConfigChanged)
	{
		DNAConfig.Layers = DNA_Helpers::AutoSelectImplicitlyLoadedLayers(DNAConfig.Layers);

		const FDNAConfig LegacyConfig = FDNAConfig::Legacy();
		const bool bIsLegacy = (DNAConfig.CoordinateSystem == LegacyConfig.CoordinateSystem &&
								DNAConfig.RotationSign == LegacyConfig.RotationSign &&
								DNAConfig.RotationSequence == LegacyConfig.RotationSequence &&
								DNAConfig.FaceWindingOrder == LegacyConfig.FaceWindingOrder);

		// Always reload through the new DNAConfig to immediately apply user-defined filters (layers, LODs), not just on next reload.
		{
			UE::TWriteScopeLock DNAScopeLock(DNAUpdateLock);
			LLM_SCOPE_BYNAME(TEXT("Animation/RigLogic"));
			pma::ScopedPtr<dna::MemoryStream> MemoryStream = pma::makeScoped<dna::MemoryStream>();
			pma::ScopedPtr<dna::BinaryStreamWriter> DNAWriter = pma::makeScoped<dna::BinaryStreamWriter>(MemoryStream.get());
			DNAWriter->setFrom(DNAReader->Unwrap());
			DNAWriter->write();
			MemoryStream->seek(0);
			DNAReader = LoadDNAFromStream(MemoryStream.get(), DNAConfig);
			if (!bIsLegacy)
			{
				InvalidateRigRuntimeContext();
				InitializeRigRuntimeContext(DNAReader);
			}
		}

		// For MHC (Legacy) assets, additionally re-wrap the freshly reloaded reader as FLegacyDNAReader/Source so geometry queries
		// apply the historical Maya->UE swizzle UEMHC depends on.
		if (bIsLegacy)
		{
			RestoreLegacyUEMHCCompatibility();
		}
	}

	// Both branches republished the snapshot; index mappings live on it, so none built against the
	// old reader can survive. The refresh below makes bound nodes pick the new one up.

	RefreshSkeletalMeshComponentsAnim(MeshesToRefresh);
}

namespace UE::RigLogicModule::Private
{

// Hashed into the incremental-cook key of DNA assets that embed a RigLogic dump
// (bUseOptimizedCooking). rl4::RigLogic::restore() rejects any dump whose snapshot
// version differs from the runtime library, and the UE-side framing is unversioned,
// so cooked packages carrying a dump must be invalidated and recooked whenever the
// RigLogicLib version or the framing changes.
static void HashRigLogicDumpVersion(FCbFieldViewIterator Args, UE::Cook::FCookDependencyContext& Context)
{
	uint16 Version[3] = { RL_MAJOR_VERSION, RL_MINOR_VERSION, CookedRigLogicDumpFormatVersion };
	Context.Update(Version, sizeof(Version));
}

} // namespace UE::RigLogicModule::Private

UE_COOK_DEPENDENCY_FUNCTION(HashRigLogicDumpVersion, UE::RigLogicModule::Private::HashRigLogicDumpVersion);

void UDNA::OnCookEvent(UE::Cook::ECookEvent CookEvent, UE::Cook::FCookEventContext& CookContext)
{
	Super::OnCookEvent(CookEvent, CookContext);

	if (CookEvent == UE::Cook::ECookEvent::PlatformCookDependencies && bUseOptimizedCooking)
	{
		CookContext.AddLoadBuildDependency(UE::Cook::FCookDependency::Function(
			UE_COOK_DEPENDENCY_FUNCTION_CALL(HashRigLogicDumpVersion), FCbFieldIterator()));
	}
}
#endif
