// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	ShaderMapResourceSharedCode.cpp: 
=============================================================================*/

#include "ShaderMapResourceSharedCode.h"

#include "Containers/BitArray.h"
#include "Misc/ScopeLock.h"
#include "ProfilingDebugging/AssetMetadataTrace.h"
#include "ProfilingDebugging/LoadTimeTracker.h"
#include "ProfilingDebugging/DiagnosticTable.h"
#include "ShaderCodeLibrary.h"
#include "ShaderLibrary/ShaderCodeLibraryUtilities.h"
#include "ShaderLibrary/ShaderLibraryInstance.h"
#include "ShaderPreloadMissStatsPrivate.h"


FShaderMapResource_SharedCode::FShaderMapResource_SharedCode(FShaderLibraryInstance* InLibraryInstance, int32 InShaderMapIndex, FIoChunkPinsHandle&& InChunkPins)
	: FShaderMapResource(InLibraryInstance->GetPlatform(), InLibraryInstance->GetNumShadersForShaderMap(InShaderMapIndex))
	, LibraryInstance(InLibraryInstance)
	, ChunkPins(MoveTemp(InChunkPins))
	, ShaderMapIndex(InShaderMapIndex)
	// MakeUnique value-initializes, so every word starts with all bits clear.
	, PreloadRequestedMask(MakeUnique<std::atomic<uint32>[]>(GetNumPreloadMaskWords()))
	, ShaderMapHash(InLibraryInstance->Library->GetShaderMapHash(InShaderMapIndex))
{
	if (UE::ShaderLibrary::Private::GShaderMapResourceRef)
	{
		TArray<int32> ShaderGroupIndexes;
		const int32 NumShaders = GetNumShaders();
		for (int32 i = 0; i < NumShaders; ++i)
		{
			const int32 LibraryShaderIndex = LibraryInstance->Library->GetShaderIndex(ShaderMapIndex, i);
			const int32 ShaderGroupIndex = LibraryInstance->Library->GetGroupIndexForShader(LibraryShaderIndex);
			ShaderGroupIndexes.AddUnique(ShaderGroupIndex);
		}

		for (int32 ShaderGroupIndex : ShaderGroupIndexes)
		{
			LibraryInstance->Library->AddRefPreloadedShaderGroup(ShaderGroupIndex);
		}
	}

	InitSortKeys();
}

FShaderMapResource_SharedCode::~FShaderMapResource_SharedCode()
{
	// dummy
}

FShaderHash FShaderMapResource_SharedCode::GetShaderHash(int32 ShaderIndex)
{
	// Null after DetachFromShaderLibrary, while Required PSO precache tasks woken by EndShaderWorkMove may still read this resource.
	return LibraryInstance ? LibraryInstance->Library->GetShaderHash(ShaderMapIndex, ShaderIndex) : FShaderHash();
}

FRHIShader* FShaderMapResource_SharedCode::CreateRHIShaderOrCrash(int32 ShaderIndex, bool bRequired)
{
	SCOPED_LOADTIMER(FShaderMapResource_SharedCode_InitRHI);

	if (UNLIKELY(LibraryInstance == nullptr))
	{
		if(bRequired)
		{
			UE_LOGF(LogShaders, Fatal, "FShaderMapResource_SharedCode::CreateRHIShaderOrCrash: LibraryInstance is null");
		}
		return nullptr;
	}

	const int32 LibraryShaderIndex = LibraryInstance->Library->GetShaderIndex(ShaderMapIndex, ShaderIndex);
	UE::ShaderLibrary::Private::FShaderPreloadWaitRecord& LastWait = UE::ShaderLibrary::Private::GLastShaderPreloadWait;
	// A named thread can run another shader creation while it waits inside this one, so keep the outer record.
	const UE::ShaderLibrary::Private::FShaderPreloadWaitRecord OuterWait = LastWait;
	LastWait = {};
	TRefCountPtr<FRHIShader> CreatedShader = LibraryInstance->GetOrCreateShader(LibraryShaderIndex, bRequired);
	if (UNLIKELY(LastWait.bWaited))
	{
		UE::ShaderLibrary::Private::RecordShaderPreloadMiss(GetShaderMapHash(), GetShaderHash(ShaderIndex), LastWait);
	}
	LastWait = OuterWait;
	if (UNLIKELY(CreatedShader == nullptr))
	{
		if (bRequired)
		{
			UE_LOGF(LogShaders, Fatal, "FShaderMapResource_SharedCode::InitRHI is unable to create a shader");
		}

		return nullptr;
	}

	CreatedShader->AddRef();
	return CreatedShader;
}

uint32 FShaderMapResource_SharedCode::GetShaderSizeBytes(int32 ShaderIndex) const
{
	const int32 LibraryShaderIndex = LibraryInstance->Library->GetShaderIndex(ShaderMapIndex, ShaderIndex);
	return LibraryInstance->Library->GetShaderSizeBytes(LibraryShaderIndex);
}

FShaderHash FShaderMapResource_SharedCode::GetShaderMapHash() const
{
	return ShaderMapHash;
}

bool FShaderMapResource_SharedCode::IsResolved() const
{
	return LibraryInstance && LibraryInstance->IsShaderMapResourceResolved(ShaderMapIndex);
}

bool FShaderMapResource_SharedCode::AssignToNewShaderLibrary(FShaderLibraryInstance* NewLibraryInstance, int32 NewShaderMapIndex)
{
	// The caller holds a reference for the duration (see ~FShaderLibraryInstance), so no release can be approved while LibraryInstance and ShaderMapIndex are rewritten below.
	check(GetNumRefs() > 0);

	const int32 OldShaderMapIndex = this->ShaderMapIndex;
	FShaderLibraryInstance* OldLibraryInstance = this->LibraryInstance;

	if (NewLibraryInstance == OldLibraryInstance)
	{
		checkf(NewShaderMapIndex == OldShaderMapIndex, TEXT("Shader library assignment to shadermap resource is unchanged, but shadermap indices don't match: Old(%d) != New(%d)"), OldShaderMapIndex, NewShaderMapIndex);
		return true;
	}

	FIoChunkPinsHandle NewChunkPins;
	if (!NewLibraryInstance->TryAcquireShaderMapChunkPins(NewShaderMapIndex, NewChunkPins))
	{
		return false;
	}

	// Release references to old RHI shaders in resource
	ReleaseRHIShadersFromLibrary();
	FShaderMapResource::ReleaseRHI();

	// Remove shadermap entry from old library
	OldLibraryInstance->TryRemoveResource(this, /*bForceRemoval:*/ true);

	// Set reference to new shader library in resource
	this->LibraryInstance = NewLibraryInstance;
	this->ShaderMapIndex = NewShaderMapIndex;
	ChunkPins = MoveTemp(NewChunkPins);

	// When shader group ref tracking is enabled, re-acquire shader group refs against the new library so the
	// eventual ReleasePreloadedShaderGroup calls from this resource's destruction balance correctly. The
	// ReleaseRHIShadersFromLibrary() call above already released the prior refs against the old library.
	if (UE::ShaderLibrary::Private::GShaderMapResourceRef)
	{
		TArray<int32> ShaderGroupIndexes;
		const int32 NumShaders = GetNumShaders();
		for (int32 i = 0; i < NumShaders; ++i)
		{
			const int32 LibraryShaderIndex = LibraryInstance->Library->GetShaderIndex(ShaderMapIndex, i);
			const int32 ShaderGroupIndex = LibraryInstance->Library->GetGroupIndexForShader(LibraryShaderIndex);
			ShaderGroupIndexes.AddUnique(ShaderGroupIndex);
		}

		for (int32 ShaderGroupIndex : ShaderGroupIndexes)
		{
			LibraryInstance->Library->AddRefPreloadedShaderGroup(ShaderGroupIndex);
		}
	}

	// Try to insert the new resource. If the specified slot is already occupied, the resource is considered detached from the library and we skip removing it in FShaderLibraryInstance::TryRemoveResource().
	// Such resources will only live for as long as they are still in use and the shader library does not keep it cached as another resource has taken that spot.
	const bool bIsResourceAttached = NewLibraryInstance->TryInsertResource(this);

	UE_LOGF(LogShaderLibrary, Verbose, "Moved shadermap '%ls' (Refcount=%d, Owner='%ls') from '%ls' (Index=%d) to '%ls' (Index=%d) with %hs resource"
		, *LexToString(this->GetShaderMapHash())
		, this->GetNumRefs()
		, *this->GetOwnerName().ToString()
		, *OldLibraryInstance->Library->GetName()
		, OldShaderMapIndex
		, *NewLibraryInstance->Library->GetName()
		, NewShaderMapIndex
		, bIsResourceAttached ? "attached" : "detached"
	);
	return true;
}

bool FShaderMapResource_SharedCode::TrySetPreloadRequested(int32 ShaderIndex)
{
	check(IsValidShaderIndex(ShaderIndex));
	const uint32 Mask = 1u << (ShaderIndex % NumPreloadMaskBitsPerWord);
	return (PreloadRequestedMask[ShaderIndex / NumPreloadMaskBitsPerWord].fetch_or(Mask, std::memory_order_acq_rel) & Mask) == 0;
}

bool FShaderMapResource_SharedCode::ClearPreloadRequested(int32 ShaderIndex)
{
	check(IsValidShaderIndex(ShaderIndex));
	const uint32 Mask = 1u << (ShaderIndex % NumPreloadMaskBitsPerWord);
	return (PreloadRequestedMask[ShaderIndex / NumPreloadMaskBitsPerWord].fetch_and(~Mask, std::memory_order_acq_rel) & Mask) != 0;
}

void FShaderMapResource_SharedCode::ClearAllPreloadRequested()
{
	const int32 NumWords = GetNumPreloadMaskWords();
	for (int32 WordIndex = 0; WordIndex < NumWords; ++WordIndex)
	{
		PreloadRequestedMask[WordIndex].store(0, std::memory_order_release);
	}
}

bool FShaderMapResource_SharedCode::HasAnyPreloadRequested() const
{
	const int32 NumWords = GetNumPreloadMaskWords();
	for (int32 WordIndex = 0; WordIndex < NumWords; ++WordIndex)
	{
		if (PreloadRequestedMask[WordIndex].load(std::memory_order_acquire) != 0)
		{
			return true;
		}
	}
	return false;
}

bool FShaderMapResource_SharedCode::TryTakePreloadOwnership(int32 ShaderIndex)
{
	// CreateShaderOrCrash stores the RHI shader and releases its recorded preload reference under RHIShadersCreationGuard,
	// so exactly one of the two sides ends up owing the release.
	return !HasShader(ShaderIndex) && TrySetPreloadRequested(ShaderIndex);
}

void FShaderMapResource_SharedCode::RecordPreloadedShader(int32 ShaderIndex)
{
	bool bTookOwnership;
	{
		FScopeLock ScopeLock(&GetRHIShadersCreationGuard());
		bTookOwnership = TryTakePreloadOwnership(ShaderIndex);
	}

	if (!bTookOwnership)
	{
		LibraryInstance->ReleasePreloadedShader(GetLibraryShaderIndex(ShaderIndex));
	}
}

void FShaderMapResource_SharedCode::PreloadShaderMapFromLibrary(FGraphEventArray& OutCompletionEvents)
{
	RecordShaderMapPreload(LibraryInstance->Library->PreloadShaderMap(ShaderMapIndex, OutCompletionEvents));
}

void FShaderMapResource_SharedCode::PreloadShaderMapFromLibrary(FCoreDelegates::FAttachShaderReadRequestFunc AttachShaderReadRequestFunc)
{
	RecordShaderMapPreload(LibraryInstance->Library->PreloadShaderMap(ShaderMapIndex, AttachShaderReadRequestFunc));
}

// A successful whole-map preload owes one ReleasePreloadedShader call per slot, which is what a set bit records.
// It does not promise that every slot holds a backend reference: a slot the backend refuses to preload in this run
// (a raytracing shader with raytracing disallowed) takes no reference and ignores the matching release.
void FShaderMapResource_SharedCode::RecordShaderMapPreload(bool bPreloaded)
{
	if (!bPreloaded)
	{
		return;
	}

	// Claim every slot under one guard, and give the unclaimed references back after dropping it. Taking the guard
	// per slot would cost one acquisition per shader, and the package path runs this under the library's
	// ResourceLock. Sized before the guard so no allocation happens while holding it.
	const int32 NumShaders = GetNumShaders();
	TBitArray<> SlotsToRelease(false, NumShaders);
	{
		FScopeLock ScopeLock(&GetRHIShadersCreationGuard());
		for (int32 ShaderIndex = 0; ShaderIndex < NumShaders; ++ShaderIndex)
		{
			SlotsToRelease[ShaderIndex] = !TryTakePreloadOwnership(ShaderIndex);
		}
	}

	for (TConstSetBitIterator<> SlotIt(SlotsToRelease); SlotIt; ++SlotIt)
	{
		LibraryInstance->ReleasePreloadedShader(GetLibraryShaderIndex(SlotIt.GetIndex()));
	}

	bEntireShaderMapPreloaded.store(true, std::memory_order_release);
}

#if WITH_RUNTIME_FEATURE_LEVEL_SWITCH
int64 FShaderMapResource_SharedCode::ReleaseInactivePlatformShaderResources()
{
	if (LibraryInstance == nullptr || LibraryInstance->Library == nullptr)
	{
		return 0;
	}

	// Shader groups pin code at group granularity; those references are released in ReleaseRHIShadersFromLibrary().
	const bool bReleasePreloads = !UE::ShaderLibrary::Private::GShaderMapResourceRef;

	int64 ReleasedBytes = 0;
	const int32 NumShaders = GetNumShaders();
	for (int32 ShaderIndex = 0; ShaderIndex < NumShaders; ++ShaderIndex)
	{
		const int32 LibraryShaderIndex = GetLibraryShaderIndex(ShaderIndex);
		if (HasShader(ShaderIndex))
		{
			// Notify the library before dropping our shader reference.
			LibraryInstance->ReleaseShader(LibraryShaderIndex);
		}
		else if (bReleasePreloads && ClearPreloadRequested(ShaderIndex))
		{
			LibraryInstance->ReleasePreloadedShader(LibraryShaderIndex);
			ReleasedBytes += LibraryInstance->Library->GetShaderSizeBytes(LibraryShaderIndex);
		}
	}

	if (bReleasePreloads)
	{
		// Let later individual preload requests acquire references again.
		bEntireShaderMapPreloaded.store(false, std::memory_order_release);
	}

	FShaderMapResource::ReleaseInactivePlatformShaderResources();
	return ReleasedBytes;
}
#endif // WITH_RUNTIME_FEATURE_LEVEL_SWITCH

void FShaderMapResource_SharedCode::ReleasePreloadedShaderCode(int32 ShaderIndex)
{
	SCOPED_LOADTIMER(FShaderMapResource_SharedCode_InitRHI);	// part of shader initialization in a way

	if (ClearPreloadRequested(ShaderIndex))
	{
		const int32 LibraryShaderIndex = LibraryInstance->Library->GetShaderIndex(ShaderMapIndex, ShaderIndex);
		LibraryInstance->ReleasePreloadedShader(LibraryShaderIndex);
	}
}

int32 FShaderMapResource_SharedCode::GetLibraryShaderIndex(int32 ShaderIndex) const
{
	return LibraryInstance ? LibraryInstance->Library->GetShaderIndex(ShaderMapIndex, ShaderIndex) : INDEX_NONE;
}

void FShaderMapResource_SharedCode::PreloadShader(int32 ShaderIndex, FGraphEventArray& OutCompletionEvents)
{
	if (HasShader(ShaderIndex))
	{
		return;
	}

	// Skip the preload while GShaderWorkGate has RefuseOptional set (until EndShaderWorkMove), as ReleaseOrMoveShaderMapResources may move this resource's binding; the shader is loaded on use instead.
	// Test LibraryInstance only once admitted: DetachFromShaderLibrary may clear it between an earlier test and an admission after EndShaderWorkMove.
	const UE::ShaderLibrary::FShaderWorkAdmissionScope AdmissionScope(UE::ShaderLibrary::EShaderWorkAdmission::Optional);
	if (!AdmissionScope.IsAdmitted() || LibraryInstance == nullptr)
	{
		return;
	}

	const int32 LibraryShaderIndex = GetLibraryShaderIndex(ShaderIndex);
	if (bEntireShaderMapPreloaded.load(std::memory_order_acquire))
	{
		LibraryInstance->Library->IsPreloading(LibraryShaderIndex, OutCompletionEvents);
		return;
	}

	// An existing claim does not imply readiness; the backend supplies any pending completion events.
	const FShaderLibraryInstance::FPreloadShaderResult PreloadResult = LibraryInstance->PreloadShader(LibraryShaderIndex, OutCompletionEvents);

	if (PreloadResult.ExistingShader)
	{
		// Another shadermap already created this shader, so preloading its code would achieve nothing; instead,
		// GetShader stores the cached shader in this resource and performs required raytracing registration.
		//
		// bRequired is safe because ExistingShader holds the cached entry alive, ensuring GetOrCreateShader returns it
		// rather than loading code or attempting creation.
		const bool bRequired = true;
		GetShader(ShaderIndex, bRequired);
	}
	else if (PreloadResult.bAcquiredPreloadReference)
	{
		RecordPreloadedShader(ShaderIndex);
	}
}

void FShaderMapResource_SharedCode::PreloadShaderMap(FGraphEventArray& OutCompletionEvents)
{
	// One admission for the whole map; the per-shader scopes in PreloadShader then nest without an atomic.
	const UE::ShaderLibrary::FShaderWorkAdmissionScope AdmissionScope(UE::ShaderLibrary::EShaderWorkAdmission::Optional);
	if (!AdmissionScope.IsAdmitted())
	{
		return;
	}

	for (int32 SlotIndex = 0; SlotIndex < GetNumShaders(); ++SlotIndex)
	{
		PreloadShader(SlotIndex, OutCompletionEvents);
	}
}

void FShaderMapResource_SharedCode::ReleaseRHIShadersFromLibrary()
{
	if (LibraryInstance && ensureMsgf(LibraryInstance->Library, TEXT("LibraryInstance->Library pointer is expected to be valid as long as library's FShaderMapResource are alive.")))
	{
		const int32 NumShaders = GetNumShaders();
		TArray<int32> ShaderGroupIndexes;

		for (int32 i = 0; i < NumShaders; ++i)
		{
			const int32 LibraryShaderIndex = LibraryInstance->Library->GetShaderIndex(ShaderMapIndex, i);
			if (HasShader(i))
			{
				LibraryInstance->ReleaseShader(LibraryShaderIndex);
			}
			ReleasePreloadedShaderCode(i);

			if (UE::ShaderLibrary::Private::GShaderMapResourceRef)
			{
				const int32 ShaderGroupIndex = LibraryInstance->Library->GetGroupIndexForShader(LibraryShaderIndex);
				ShaderGroupIndexes.AddUnique(ShaderGroupIndex);
			}
		}

		if (UE::ShaderLibrary::Private::GShaderMapResourceRef)
		{
			for (int32 ShaderGroupIndex : ShaderGroupIndexes)
			{
				LibraryInstance->Library->ReleasePreloadedShaderGroup(ShaderGroupIndex);
			}
		}
	}

	// Reported unconditionally: a resource that loses its library without clearing its claims leaks the underlying
	// preload references, so this must fire on that path too rather than being skipped along with the release loop.
	// The claims are dropped afterwards so that ReleaseResource, and any repeated release, do not report them again.
	if (UNLIKELY(!ensureMsgf(!HasAnyPreloadRequested(), TEXT("Shader map released with outstanding preload ownership (ShaderMapHash='%s', Index=%d, Owner='%s')"), *LexToString(ShaderMapHash), ShaderMapIndex, *GetOwnerName().ToString())))
	{
		ClearAllPreloadRequested();
	}
	bEntireShaderMapPreloaded.store(false, std::memory_order_release);
}

void FShaderMapResource_SharedCode::ReleaseRHI()
{
	ReleaseRHIShadersFromLibrary();
	FShaderMapResource::ReleaseRHI();

	if (GetNumRefs() > 0)
	{
		ensureMsgf(false, TEXT("FShaderMapResource_SharedCode::ReleaseRHI is still referenced (Refcount=%d, Owner='%s')"), GetNumRefs(), *GetOwnerName().ToString());
		UE_LOGF(LogShaderLibrary, Warning, "FShaderMapResource_SharedCode::ReleaseRHI is still referenced (Refcount=%d, ShaderMapHash='%ls', ShaderMapIndex=%d, Library='%ls', Owner='%ls')"
			, GetNumRefs()
			, *LexToString(GetShaderMapHash())
			, ShaderMapIndex
			, LibraryInstance ? *LibraryInstance->Library->GetName() : TEXT("<Null>")
			, *GetOwnerName().ToString()
		);

		// Invoke delegate to notify shader map resource needs to be forced released
		OnSharedShaderMapResourceExplicitRelease.ExecuteIfBound(this);

		bOrphaned.store(true, std::memory_order_release);
	}

	// Skipped when DetachFromShaderLibrary already cleared them: woken Required shader work may be reading LibraryInstance.
	if (LibraryInstance)
	{
		// on assumption that we aren't going to get resurrected
		LibraryInstance = nullptr;
		ChunkPins.Reset();
	}
}

void FShaderMapResource_SharedCode::DetachFromShaderLibrary()
{
	check(IsInGameThread());
	ReleaseRHIShadersFromLibrary();
	bOrphaned.store(true, std::memory_order_release);
	LibraryInstance = nullptr;
	ChunkPins.Reset();
}

bool FShaderMapResource_SharedCode::TryRelease()
{
	if (FShaderLibraryInstance* LocalLibraryInstance = LibraryInstance)
	{
		// False when this release lost a race (resurrection, or an already-approved racing release) - see
		// FShaderLibraryInstance::TryRemoveResource for the contract.
		return LocalLibraryInstance->TryRemoveResource(this);
	}
	return GetNumRefs() == 0 && !bReleaseClaimed.exchange(true);
}

FString FShaderMapResource_SharedCode::GetFriendlyName() const
{
	return LibraryInstance->Library->GetName();
}

int32 FShaderMapResource_SharedCode::GetGroupIndexForShader(int32 ShaderIndex) const
{
	const int32 LibraryShaderIndex = LibraryInstance->Library->GetShaderIndex(ShaderMapIndex, ShaderIndex);
	const int32 ShaderGroupIndex = LibraryInstance->Library->GetGroupIndexForShader(LibraryShaderIndex);
	return ShaderGroupIndex;
}

int32 FShaderMapResource_SharedCode::GetLibraryId() const
{
	return LibraryInstance ? LibraryInstance->Library->GetLibraryId() : INDEX_NONE;
}

