// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	ShaderLibraryInstance.cpp: 
=============================================================================*/

#include "ShaderLibraryInstance.h"

#include "HAL/PlatformFileManager.h"
#include "Misc/ScopeRWLock.h"
#include "ProfilingDebugging/AssetMetadataTrace.h"
#include "ProfilingDebugging/LoadTimeTracker.h"
#include "ProfilingDebugging/DiagnosticTable.h"
#include "RHIShaderLibrary.h"
#include "RenderUtils.h"
#include "ShaderCodeArchive.h"
#include "ShaderCodeLibrary.h"
#include "ZenShaderCodeArchive.h"
#include "ShaderLibrary/ShaderCodeLibraryInternal.h"
#include "ShaderLibrary/ShaderCodeLibraryUtilities.h"
#include "UObject/NameTypes.h"

#if !UE_BUILD_SHIPPING
#include "Misc/PackageName.h"
#include "UObject/GarbageCollection.h"
#include "UObject/Package.h"
#include "UObject/ReferenceChainSearch.h"

// Orphaned shadermap resources cause the later "LibraryInstance is null" fatal; who holds the owner is only recoverable here, at closure time on the game thread.
static int32 GShaderCodeLibraryOrphanRefChainDumps = 3;
static FAutoConsoleVariableRef CVarShaderCodeLibraryOrphanRefChainDumps(
	TEXT("r.ShaderCodeLibrary.OrphanRefChainDumps"),
	GShaderCodeLibraryOrphanRefChainDumps,
	TEXT("Max number of orphaned shadermap owners per shader library closure to include in a reference chain search (0 disables). Non-shipping only."),
	ECVF_Default
);

// The owner name is the owning material's package name (FMaterial::GetOwnerFName returns GetOutermost()->GetFName()).
static UObject* FindOrphanedShaderMapOwner(FName OwnerPackageName)
{
	if (OwnerPackageName.IsNone())
	{
		return nullptr;
	}
	UPackage* Package = FindPackage(nullptr, *OwnerPackageName.ToString());
	if (!Package)
	{
		return nullptr;
	}
	return FindObject<UObject>(Package, *FPackageName::GetShortName(OwnerPackageName));
}
#endif // !UE_BUILD_SHIPPING

FShaderLibraryInstance::FUseGuard::~FUseGuard()
{
	if (Instance)
	{
		Instance->ReleaseUse();
	}
}

FShaderLibraryInstance::FUseGuard::FUseGuard(FUseGuard&& Other)
	: Instance(Other.Instance)
{
	Other.Instance = nullptr;
}

FShaderLibraryInstance::FUseGuard& FShaderLibraryInstance::FUseGuard::operator=(FUseGuard&& Other)
{
	if (this != &Other)
	{
		if (Instance)
		{
			Instance->ReleaseUse();
		}
		Instance = Other.Instance;
		Other.Instance = nullptr;
	}
	return *this;
}

FShaderLibraryInstance::FUseGuard FShaderLibraryInstance::AcquireUse()
{
	ActiveUses.fetch_add(1, std::memory_order_relaxed);
	return FUseGuard(this);
}

void FShaderLibraryInstance::ReleaseUse()
{
	const int32 Previous = ActiveUses.fetch_sub(1, std::memory_order_release);
	check(Previous > 0);
}

bool FShaderLibraryInstance::CanTeardown() const
{
	return ActiveUses.load(std::memory_order_acquire) == 0;
}

FShaderLibraryInstance* FShaderLibraryInstance::Create(EShaderPlatform InShaderPlatform, const FString& ShaderCodeDir, FString const& InLibraryName, int32 InChunkId, bool bInRequireResolvedShaderMaps)
{
	using namespace UE::ShaderLibrary::Private;

	LLM_SCOPE(ELLMTag::Shaders);
	UE_TRACE_METADATA_SCOPE_ASSET_FNAME(FName(*InLibraryName), FName("ShaderLibraryInstance"), FName(*TStringBuilder<520>(InPlace, ShaderCodeDir, TEXT("/"), InLibraryName)));

	FRHIShaderLibraryRef Library;
	FString ShaderCodeDirectory;
	const bool bDirectZenShaderOutput = IsSelectedDirectZenShaderLibraryInput();
	if (bDirectZenShaderOutput)
	{
		Library = CreateDirectZenShaderCodeArchive(InShaderPlatform, InLibraryName, FIoDispatcher::Get());
	}
	if (!bDirectZenShaderOutput && RHISupportsNativeShaderLibraries(InShaderPlatform))
	{
		Library = RHICreateShaderLibrary(InShaderPlatform, ShaderCodeDir, InLibraryName);
		ShaderCodeDirectory = ShaderCodeDir;
	}

	if (!bDirectZenShaderOutput && !Library && UE::ShaderLibrary::Private::IsRunningWithIoStore())
	{
		Library = FIoStoreShaderCodeArchive::Create(InShaderPlatform, InLibraryName, FIoDispatcher::Get());
		ShaderCodeDirectory.Empty();	// paths don't matter for IoStore-based libraries
	}

	// Shader library as a ushaderbytecode file is no longer an option for distribution. Some cases (a build using loose files) still require its support though.
	if (!bDirectZenShaderOutput && !Library && UE::ShaderLibrary::Private::ShouldLookForLooseCookedChunks())
	{
		const FName PlatformName = FDataDrivenShaderPlatformInfo::GetName(InShaderPlatform);
		const FName ShaderFormatName = LegacyShaderPlatformToShaderFormat(InShaderPlatform);
		FString ShaderFormatAndPlatform = ShaderFormatName.ToString() + TEXT("-") + PlatformName.ToString();

		const FString DestFilePath = GetCodeArchiveFilename(ShaderCodeDir, InLibraryName, FName(ShaderFormatAndPlatform), ShaderCodeArchive::ESaveToDiskTarget::Staging);
		TUniquePtr<FArchive> Ar(CreateShaderFileReader(*DestFilePath));
		if (Ar)
		{
			if (FSerializedShaderArchive::SerializeHeaderVersion(*Ar))
			{
				Library = FShaderCodeArchive::Create(InShaderPlatform, *Ar, DestFilePath, ShaderCodeDir, InLibraryName);
				if (Library)
				{
					ShaderCodeDirectory = ShaderCodeDir;

					bool ShaderCodeLibrarySeparateLoadingCacheCommandLineOverride = FParse::Param(FCommandLine::Get(), TEXT("ShaderCodeLibrarySeparateLoadingCache"));;
					if (GShaderCodeLibrarySeparateLoadingCache || ShaderCodeLibrarySeparateLoadingCacheCommandLineOverride)
					{
						TArray<TArray<FString>> FilesToMakeUnique;
						FilesToMakeUnique.AddDefaulted(1);
						FilesToMakeUnique[0].Add(DestFilePath);
						FPlatformFileManager::Get().GetPlatformFile().MakeUniquePakFilesForTheseFiles(FilesToMakeUnique);
					}
				}
			}
		}
	}

	if (!Library)
	{
		return nullptr;
	}

	FShaderLibraryInstance* Instance = new FShaderLibraryInstance();
	Instance->Library = Library;
	Instance->ShaderCodeDirectory = ShaderCodeDirectory;
	Instance->ChunkId = InChunkId;
	Instance->bRequireResolvedShaderMaps = bInRequireResolvedShaderMaps;

	const int32 NumResources = Library->GetNumShaderMaps();
	Instance->Resources.AddZeroed(NumResources);

	INC_DWORD_STAT_BY(STAT_Shaders_ShaderResourceMemory, Instance->GetSizeBytes());

	return Instance;
}

void FShaderLibraryInstance::ReleaseOrMoveShaderMapResources()
{
	// Ensure RHI shaders are no longer used before attempting to move them to a new shader library instance
	checkf(IsInGameThread(), TEXT("Shader library closure is expected to happen only on the game thread, at the \'top\' of the pipeline"));
	FlushRenderingCommands();

	// Read once so BeginShaderWorkMove, DetachFromShaderLibrary and EndShaderWorkMove agree if r.ShaderLibrary.ShaderWorkGate changes in between.
	const bool bShaderWorkGate = UE::ShaderLibrary::Private::ShouldGateShaderWorkClose();
	if (bShaderWorkGate)
	{
		UE::ShaderLibrary::Private::BeginShaderWorkMove();
		UE::ShaderLibrary::Private::WaitShaderWorkDrained();
	}

#if !UE_BUILD_SHIPPING
	TArray<UObject*> OrphanOwners;
	TArray<FName> UnresolvedOrphanOwners;
#endif

	// release RHI resources on all of the resources (note: this has nothing to do with their own lifetime and refcount)
	TArray<FShaderMapResource_SharedCode*> ResourcesSnapshot;
	{
		FRWScopeLock Locker(ResourceLock, SLT_ReadOnly);
		ResourcesSnapshot = Resources;
	}
	for (FShaderMapResource_SharedCode* Resource : ResourcesSnapshot)
	{
		if (Resource)
		{
			// Hold a reference across the move so the count cannot reach zero while the resource is between libraries; a holder
			// that releases meanwhile only decrements, and the final release happens when this reference drops, after the move.
			// Taken under ResourceLock, which a bound resource's release claim needs: a resource whose release is already claimed is condemned, not moved.
			TRefCountPtr<FShaderMapResource_SharedCode> MovedResource;
			{
				FRWScopeLock Locker(ResourceLock, SLT_Write);
				if (!Resource->bReleaseClaimed && Resource->GetNumRefs() > 0)
				{
					MovedResource = Resource;
				}
			}

			if (MovedResource)
			{
				// Try to find new shader library instance to take ownership
				const FShaderHash ShaderMapHash = Resource->GetShaderMapHash();
				if (FShaderCodeLibraryInternal::MoveShaderMapResourceOwnership(Resource))
				{
					UE_LOGF(LogShaderLibrary, Display, "Moved shadermap resource '%ls' (Owner='%ls', Refcount=%d) from library '%ls' to '%ls'", *LexToString(ShaderMapHash), *Resource->GetOwnerName().ToString(), Resource->GetNumRefs() - 1, *Library->GetName(), *Resource->GetFriendlyName());
				}
				else
				{
					UE_LOGF(LogShaderLibrary, Warning, "Failed to move shadermap resource '%ls' (ShaderMapIndex=%d, Owner='%ls') to a new library instance, but its resource is still referenced (Refcount=%d).",
						*LexToString(Resource->GetShaderMapHash()), Resource->ShaderMapIndex, *Resource->GetOwnerName().ToString(), Resource->GetNumRefs() - 1);

#if !UE_BUILD_SHIPPING
					if (OrphanOwners.Num() + UnresolvedOrphanOwners.Num() < GShaderCodeLibraryOrphanRefChainDumps && !IsGarbageCollecting() && !UE::IsSavingPackage(nullptr) && !IsEngineExitRequested())
					{
						if (UObject* Owner = FindOrphanedShaderMapOwner(Resource->GetOwnerName()))
						{
							OrphanOwners.AddUnique(Owner);
						}
						else
						{
							UnresolvedOrphanOwners.AddUnique(Resource->GetOwnerName());
						}
					}
#endif

					// If no new shader library was found, something is still holding on to this resource which it shouldn't.
					// If the reference was leaked, we'll only see the warning above. Otherwise, we'll see another warning or failure later on.
					// Either way, this resource must be released or it could attempt to create shaders from a library that's being destroyed.
					if (bShaderWorkGate)
					{
						// Detach on the game thread while Moving is set, before BeginReleaseResource queues ReleaseRHI on the render thread,
						// so neither ReleaseRHI nor woken Required shader work races clearing LibraryInstance during the second FlushRenderingCommands.
						Resource->DetachFromShaderLibrary();
					}
					BeginReleaseResource(Resource);
					TryRemoveResource(Resource, true);
				}
			}
			// Otherwise the resource is at zero references with its final release in flight or already approved; that releaser issues BeginReleaseResource and BeginCleanup, so a release here would duplicate it.
		}
	}

	// Before any wait on other threads: the second FlushRenderingCommands runs render commands that may park in a Required FShaderWorkAdmissionScope while Moving is set.
	if (bShaderWorkGate)
	{
		UE::ShaderLibrary::Private::EndShaderWorkMove();
	}

#if !UE_BUILD_SHIPPING
	for (FName Unresolved : UnresolvedOrphanOwners)
	{
		if (Unresolved.IsNone())
		{
			UE_LOGF(LogShaderLibrary, Warning, "Orphaned shadermap resource has no recorded owner; cannot search for its holder.");
		}
		else
		{
			UE_LOGF(LogShaderLibrary, Warning, "No loaded UObject found for orphaned shadermap owner package '%ls'; cannot search for its holder.", *Unresolved.ToString());
		}
	}
	if (OrphanOwners.Num() > 0)
	{
		// Up to GShaderCodeLibraryOrphanRefChainDumps potentially long search if there are orphaned shaders, which is already an error condition and ensure in development
		UE_LOGF(LogShaderLibrary, Warning, "Searching reference chains for %d orphaned shadermap owner(s) from library '%ls'.", OrphanOwners.Num(), *Library->GetName());
		FReferenceChainSearch OrphanOwnerSearch(OrphanOwners, EReferenceChainSearchMode::Shortest | EReferenceChainSearchMode::PrintResults, ELogVerbosity::Warning);
	}
#endif

	// if rendering thread is active, the actual teardown may happen later, so flush the rendering commands here.
	// this will also flush pending deletes
	FlushRenderingCommands();
}

FShaderLibraryInstance::~FShaderLibraryInstance()
{
	ReleaseOrMoveShaderMapResources();

	// Releasing the resources above can still change this instance's candidates.
	AddShaderReleaseCandidates(-NumShaderReleaseCandidates.load(std::memory_order_relaxed));

	Library->Teardown();
	DEC_DWORD_STAT_BY(STAT_Shaders_ShaderResourceMemory, GetSizeBytes());
}

uint32 FShaderLibraryInstance::GetSizeBytes()
{
	uint32 ShaderBucketsSize = 0;
	for (int32 IdxBucket = 0, NumBuckets = UE_ARRAY_COUNT(RHIShaders); IdxBucket < NumBuckets; ++IdxBucket)
	{
		FRWScopeLock Locker(ShaderLocks[IdxBucket], SLT_ReadOnly);
		ShaderBucketsSize += RHIShaders[IdxBucket].GetAllocatedSize();
	}
	return sizeof(*this) + ShaderBucketsSize + Resources.GetAllocatedSize();
}

uint32 FShaderLibraryInstance::GetShaderMapsSizeBytes()
{
	uint32 ShaderMapsSize = 0;
	FRWScopeLock Locker(ResourceLock, SLT_ReadOnly);
	for (FShaderMapResource_SharedCode* Resource : Resources)
	{
		if (Resource)
		{
			ShaderMapsSize += Resource->GetSizeBytes();
		}
	}
	return ShaderMapsSize;
}

int32 FShaderLibraryInstance::GetNumShadersForShaderMap(int32 ShaderMapIndex) const
{
	return Library->GetNumShadersForShaderMap(ShaderMapIndex);
}

// Deliberately does not take the FPreloadShaderResult shortcut below: the caller's FShaderPipelineCacheArchive
// tracks its own releases by shader hash, so skipping the backend here would need matching bookkeeping there.
bool FShaderLibraryInstance::PreloadShader(int32 ShaderIndex, FArchive* Ar)
{
	SCOPED_LOADTIMER(FShaderLibraryInstance_PreloadShader);
	FGraphEventArray PreloadCompletionEvents;
	// Native libraries return false for "unsupported"; only archives fail for real (chunk pins).
	if (Library->PreloadShader(ShaderIndex, PreloadCompletionEvents) == false && !Library->IsNativeLibrary())
	{
		return false;
	}
	if (Ar && PreloadCompletionEvents.Num() > 0)
	{
		FExternalReadCallback ExternalReadCallback = [PreloadCompletionEvents = MoveTemp(PreloadCompletionEvents)](double RemainingTime)
			{
				return OnExternalReadCallback(PreloadCompletionEvents, RemainingTime);
			};
		Ar->AttachExternalReadDependency(ExternalReadCallback);
	}
	return true;
}

FShaderLibraryInstance::FPreloadShaderResult FShaderLibraryInstance::PreloadShader(int32 ShaderIndex, FGraphEventArray& OutCompletionEvents)
{
	LLM_SCOPE(ELLMTag::Shaders);
	SCOPED_LOADTIMER(FShaderLibraryInstance_PreloadShader);

	FPreloadShaderResult Result;
	{
		// Referenced under the same lock that observed it, so the entry cannot be dropped in between.
		const int32 BucketIndex = ShaderIndex % NumShaderLocks;
		FRWScopeLock Locker(ShaderLocks[BucketIndex], SLT_ReadOnly);
		if (const TRefCountPtr<FRHIShader>* ShaderPtr = RHIShaders[BucketIndex].Find(ShaderIndex))
		{
			Result.ExistingShader = *ShaderPtr;
		}
	}

	// Creating an already cached shader hands out that entry without reading the code again, so preloading it
	// would issue an I/O request whose result nobody ever consumes.
	if (!Result.ExistingShader)
	{
		Result.bAcquiredPreloadReference = Library->PreloadShader(ShaderIndex, OutCompletionEvents);
	}

	return Result;
}

void FShaderLibraryInstance::ReleasePreloadedShader(int32 ShaderIndex)
{
	SCOPED_LOADTIMER(FShaderLibraryInstance_PreloadShader);
	Library->ReleasePreloadedShader(ShaderIndex);
}

TRefCountPtr<FShaderMapResource_SharedCode> FShaderLibraryInstance::GetResource(int32 ShaderMapIndex)
{
	FRWScopeLock Locker(ResourceLock, SLT_ReadOnly);
	return Resources[ShaderMapIndex];
}

bool FShaderLibraryInstance::HasResource(int32 ShaderMapIndex)
{
	FRWScopeLock Locker(ResourceLock, SLT_ReadOnly);
	return Resources[ShaderMapIndex] != nullptr;
}

bool FShaderLibraryInstance::IsShaderMapResourceResolved(int32 ShaderMapIndex, bool bLogUnresolved) const
{
	// If this library instance loads its shaders on-demand, then we expect that all IoChunks for this shader map have already been resolved.
	// Otherwise, this will fail to create shaders when the chunks are requested to be installed too late.
	return !bRequireResolvedShaderMaps || Library->IsShaderMapResolved(ShaderMapIndex, bLogUnresolved);
}

bool FShaderLibraryInstance::TryAcquireShaderMapChunkPins(int32 ShaderMapIndex, FIoChunkPinsHandle& OutPins) const
{
	if (!bRequireResolvedShaderMaps)
	{
		return true;
	}

	TArray<FIoChunkId, TInlineAllocator<16>> ChunkIds;
	Library->ResolveShaderMap(ShaderMapIndex, [&ChunkIds](const FIoChunkId& ChunkId)
	{
		ChunkIds.AddUnique(ChunkId);
	});
	return FCoreInternalDelegates::TryAcquireIoChunkPins(ChunkIds, OutPins);
}

TRefCountPtr<FShaderMapResource_SharedCode> FShaderLibraryInstance::AddResource(int32 ShaderMapIndex, FArchive* Ar)
{
	if (!IsShaderMapResourceResolved(ShaderMapIndex))
	{
		return nullptr;
	}

	TRefCountPtr<FShaderMapResource_SharedCode> OutResource;
	bool bPreload = false;
	bool bExistingResource = false;
	{
		FRWScopeLock Locker(ResourceLock, SLT_Write);
		FShaderMapResource_SharedCode* PrevResource = Resources[ShaderMapIndex];
		bExistingResource = (PrevResource != nullptr);
		if (!PrevResource)
		{
			FIoChunkPinsHandle ChunkPins;
			if (!TryAcquireShaderMapChunkPins(ShaderMapIndex, ChunkPins))
			{
				return nullptr;
			}
			Resources[ShaderMapIndex] = new FShaderMapResource_SharedCode(this, ShaderMapIndex, MoveTemp(ChunkPins));
			OutResource = Resources[ShaderMapIndex];
			bPreload = FShaderCodeLibrary::AreShaderMapsPreloadedAtLoadTime();
		}
		else
		{
			OutResource = PrevResource;
		}
	}

#if WITH_RUNTIME_FEATURE_LEVEL_SWITCH
	// Don't preload for the feature level not currently targeted for rendering. Any reads there
	// will be made on-demand.
	if (AllowRuntimeFeatureLevelSwitch() && GetPlatform() != GShaderPlatformForFeatureLevel[GetRuntimeSwitchedFeatureLevel()])
	{
		return OutResource;
	}
#endif

	{
		FGraphEventArray PreloadCompletionEvents;

		if (bPreload)
		{
			SCOPED_LOADTIMER(FShaderLibraryInstance_PreloadShaderMapFromLibrary);
			OutResource->PreloadShaderMapFromLibrary(PreloadCompletionEvents);
		}

		if (bExistingResource && FShaderCodeLibrary::AreShaderMapsPreloadedAtLoadTime())
		{
			SCOPED_LOADTIMER(FShaderLibraryInstance_PreloadShaderMap);
			OutResource->PreloadShaderMap(PreloadCompletionEvents);
		}

		if (Ar && PreloadCompletionEvents.Num() > 0)
		{
			FExternalReadCallback ExternalReadCallback = [PreloadCompletionEvents = MoveTemp(PreloadCompletionEvents)](double RemainingTime)
			{
				return OnExternalReadCallback(PreloadCompletionEvents, RemainingTime);
			};
			Ar->AttachExternalReadDependency(ExternalReadCallback);
		}
	}

	return OutResource;
}

bool FShaderLibraryInstance::TryInsertResource(FShaderMapResource_SharedCode* InResource)
{
	check(InResource);
	check(InResource->LibraryInstance == this);

	// Check if this entry is already occupied
	{
		FRWScopeLock Locker(ResourceLock, SLT_ReadOnly);
		check(InResource->ShaderMapIndex < Resources.Num());
		if (Resources[InResource->ShaderMapIndex] != nullptr)
		{
			return false;
		}
	}

	// Insert resource entry
	{
		FRWScopeLock Locker(ResourceLock, SLT_Write);
		// Check again since the slot might have been lost between the previous read-lock and this write-lock.
		if (Resources[InResource->ShaderMapIndex] != nullptr)
		{
			return false;
		}
		Resources[InResource->ShaderMapIndex] = InResource;
	}

	return true;
}

bool FShaderLibraryInstance::HasAnyShaderRHICreated() const
{
	FRWScopeLock Locker(const_cast<FRWLock&>(ResourceLock), SLT_ReadOnly);
	for (const FShaderMapResource_SharedCode* Resource : Resources)
	{
		if (Resource && Resource->ContainsAtLeastOneRHIShaderCreated())
		{
			return true;
		}
	}
	return false;
}

bool FShaderLibraryInstance::TryRemoveResource(FShaderMapResource_SharedCode* Resource, bool bForceRemoval)
{
	FRWScopeLock Locker(ResourceLock, SLT_Write);

	if (!bForceRemoval)
	{
		// Refcount check is only conclusive under the write lock, which excludes the handouts under ResourceLock
		// (GetResource / AddResource / PreloadPackageShaderMap).
		if (Resource->GetNumRefs() > 0)
		{
			// Resurrected: a lookup re-referenced the resource after the caller's decrement-to-zero.
			// The new holder owns the eventual release.
			return false;
		}
		// Single atomic claim (bForceRemoval must not claim: its return value is ignored and the real
		// release is still owed). No handout can follow - the slot is cleared below or already re-occupied.
		if (Resource->bReleaseClaimed.exchange(true))
		{
			return false;
		}
	}

	const int32 ShaderMapIndex = Resource->ShaderMapIndex;
	if (Resources[ShaderMapIndex] == Resource)
	{
		Resources[ShaderMapIndex] = nullptr;
	}
	return true;
}

TRefCountPtr<FRHIShader> FShaderLibraryInstance::GetOrCreateShader(int32 ShaderIndex, bool bRequired)
{
	LLM_SCOPE(ELLMTag::Shaders);

	const int32 BucketIndex = ShaderIndex % NumShaderLocks;
	TRefCountPtr<FRHIShader> RHIShader;
	{
		FRWScopeLock Locker(ShaderLocks[BucketIndex], SLT_ReadOnly);
		const TRefCountPtr<FRHIShader>* ShaderPtr = RHIShaders[BucketIndex].Find(ShaderIndex);
		if (ShaderPtr)
		{
			RHIShader = *ShaderPtr;
		}
	}
	if (!RHIShader)
	{
		RHIShader = Library->CreateShader(ShaderIndex, bRequired);

		if (RHIShader)
		{
			FRWScopeLock Locker(ShaderLocks[BucketIndex], SLT_Write);
			TRefCountPtr<FRHIShader>& CachedShader = RHIShaders[BucketIndex].FindOrAdd(ShaderIndex);
			if (LIKELY(CachedShader == nullptr))
			{
				CachedShader = RHIShader;
			}
			else
			{
				RHIShader = CachedShader;
			}
		}
	}

	return RHIShader;
}

static std::atomic<int32> GNumShaderReleaseCandidates{ 0 };

bool FShaderLibraryInstance::HasAnyShaderReleaseCandidates()
{
	return GNumShaderReleaseCandidates.load(std::memory_order_relaxed) != 0;
}

void FShaderLibraryInstance::AddShaderReleaseCandidates(int32 Delta)
{
	NumShaderReleaseCandidates.fetch_add(Delta, std::memory_order_relaxed);
	GNumShaderReleaseCandidates.fetch_add(Delta, std::memory_order_relaxed);
}

void FShaderLibraryInstance::ReleaseShader(int32 ShaderIndex)
{
	const int32 BucketIndex = ShaderIndex % NumShaderLocks;
	FRWScopeLock Locker(ShaderLocks[BucketIndex], SLT_Write);
	const TRefCountPtr<FRHIShader>* ShaderPtr = RHIShaders[BucketIndex].Find(ShaderIndex);
	FRHIShader* Shader = ShaderPtr ? ShaderPtr->GetReference() : nullptr;
	if (Shader)
	{
		// The library instance is holding one ref
		// External caller of this method must be holding a ref as well, so there must be at least 2 refs
		// If those are the only 2 refs, we release the ref held by the library instance, to allow the shader to be destroyed once caller releases its ref
		const uint32 NumRefs = Shader->GetRefCount();
		check(NumRefs > 1u);
		if (NumRefs == 2u)
		{
			RHIShaders[BucketIndex].Remove(ShaderIndex);
			AddShaderReleaseCandidates(-ShaderReleaseCandidates[BucketIndex].Remove(ShaderIndex));
		}
		else
		{
			// Pipeline states can outlive shader maps. Retry eviction after their references are released.
			bool bAlreadyCandidate = false;
			ShaderReleaseCandidates[BucketIndex].Add(ShaderIndex, &bAlreadyCandidate);
			if (!bAlreadyCandidate)
			{
				AddShaderReleaseCandidates(1);
			}
		}
	}
}

int32 FShaderLibraryInstance::ReleaseUnreferencedShaders()
{
	// A stale zero postpones cleanup; candidate access still takes the bucket lock.
	if (NumShaderReleaseCandidates.load(std::memory_order_relaxed) == 0)
	{
		return 0;
	}

	const int32 BucketIndex = NextUnreferencedShaderBucket;
	NextUnreferencedShaderBucket = (NextUnreferencedShaderBucket + 1) % NumShaderLocks;

	int32 NumReleased = 0;
	FRWScopeLock Locker(ShaderLocks[BucketIndex], SLT_Write);
	for (TSet<int32>::TIterator It = ShaderReleaseCandidates[BucketIndex].CreateIterator(); It; ++It)
	{
		// Cached shaders are only handed out under this lock, so one that only the cache references cannot gain a user before it is dropped.
		const TRefCountPtr<FRHIShader>* ShaderPtr = RHIShaders[BucketIndex].Find(*It);
		if (ShaderPtr && ShaderPtr->GetReference()->GetRefCount() == 1u)
		{
			RHIShaders[BucketIndex].Remove(*It);
			It.RemoveCurrent();
			++NumReleased;
		}
	}
	AddShaderReleaseCandidates(-NumReleased);
	return NumReleased;
}


void FShaderLibraryInstance::ResolvePackageShaderMap(int32 ShaderMapIndex, FCoreDelegates::FIoChunkIdResolvedFunc IoChunkIdResolvedFunc) const
{
	Library->ResolveShaderMap(ShaderMapIndex, IoChunkIdResolvedFunc);
}

// No FShaderWorkAdmissionScope: the caller's FUseGuard makes CanTeardown false, so ReleaseOrMoveShaderMapResources can't run on
// this instance, and only a resource created here under ResourceLock is preloaded; a move into this instance takes ResourceLock too.
TRefCountPtr<FShaderMapResource_SharedCode> FShaderLibraryInstance::PreloadPackageShaderMap(int32 ShaderMapIndex, FCoreDelegates::FAttachShaderReadRequestFunc AttachShaderReadRequestFunc)
{
	if (!IsShaderMapResourceResolved(ShaderMapIndex))
	{
		return nullptr;
	}

	FRWScopeLock Locker(ResourceLock, SLT_Write);
	FShaderMapResource_SharedCode*& Resource = Resources[ShaderMapIndex];
	if (!Resource)
	{
		FIoChunkPinsHandle ChunkPins;
		if (!TryAcquireShaderMapChunkPins(ShaderMapIndex, ChunkPins))
		{
			return nullptr;
		}
		Resource = new FShaderMapResource_SharedCode(this, ShaderMapIndex, MoveTemp(ChunkPins));
		if (UE::ShaderLibrary::Private::GPreloadShaderMaps)
		{
#if WITH_RUNTIME_FEATURE_LEVEL_SWITCH
			// Don't preload for the feature level not currently targeted for rendering. Any reads there
			// will be made on-demand.
			if (!AllowRuntimeFeatureLevelSwitch() || GetPlatform() == GShaderPlatformForFeatureLevel[GetRuntimeSwitchedFeatureLevel()])
#endif
			{
				Resource->PreloadShaderMapFromLibrary(AttachShaderReadRequestFunc);
			}
		}
		BeginInitResource(Resource);
	}
	return Resource;
}

bool FShaderLibraryInstance::HasContentFrom(const FString& ShaderCodeDir, FString const& InLibraryName) const
{
	if (Library->GetName() == InLibraryName)
	{
		// IoStore-based libraries don't care about the directory, so name collision alone is enough to say yes.
		return ShaderCodeDirectory.IsEmpty() || (ShaderCodeDirectory == ShaderCodeDir);
	}

	return false;
}

FShaderLibraryInstance::FShaderLibraryInstance()
{
	// dummy
}

bool FShaderLibraryInstance::OnExternalReadCallback(const FGraphEventArray& Events, double RemainingTime)
{
	if (Events.Num())
	{
		if (RemainingTime < 0.0)
		{
			for (const FGraphEventRef& Event : Events)
			{
				if (!Event->IsComplete()) return false;
			}
			return true;
		}
		FTaskGraphInterface::Get().WaitUntilTasksComplete(Events);
	}
	return true;
}

