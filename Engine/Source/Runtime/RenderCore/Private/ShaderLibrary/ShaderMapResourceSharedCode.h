// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	ShaderMapResourceSharedCode.h: 
=============================================================================*/

#pragma once

#include "Misc/CoreDelegates.h"
#include "Misc/CoreDelegatesInternal.h"
#include "Shader.h"

#include <atomic>

class FShaderMapResource_SharedCode final : public FShaderMapResource
{
	void ReleaseRHIShadersFromLibrary();

public:
	/** Uses backend whole-map preloading and owns the acquired references; requires a stable library binding. */
	void PreloadShaderMapFromLibrary(FGraphEventArray& OutCompletionEvents);
	/** Uses the package read callback synchronously and owns the acquired references; requires a stable library binding. */
	void PreloadShaderMapFromLibrary(FCoreDelegates::FAttachShaderReadRequestFunc AttachShaderReadRequestFunc);

	FShaderMapResource_SharedCode(class FShaderLibraryInstance* InLibraryInstance, int32 InShaderMapIndex, FIoChunkPinsHandle&& InChunkPins);
	virtual ~FShaderMapResource_SharedCode();

	// FRenderResource interface.
	virtual void ReleaseResource() override
	{
		FShaderMapResource::ReleaseResource();
		ensureMsgf(!bEntireShaderMapPreloaded.load(std::memory_order_acquire) && !HasAnyPreloadRequested() && !LibraryInstance, TEXT("FShaderMapResource_SharedCode::ReleaseRHI() was not called on a shadermap resource owned by %s"), *GetOwnerName().ToString());
	}
	virtual void ReleaseRHI() override;

	// FShaderMapResource interface
	virtual FShaderHash GetShaderHash(int32 ShaderIndex) override;
	virtual FRHIShader* CreateRHIShaderOrCrash(int32 ShaderIndex, bool bRequired) override;
	virtual void ReleasePreloadedShaderCode(int32 ShaderIndex) override;
#if WITH_RUNTIME_FEATURE_LEVEL_SWITCH
	virtual int64 ReleaseInactivePlatformShaderResources() override;
#endif
	virtual void PreloadShader(int32 ShaderIndex, FGraphEventArray& OutCompletionEvents) override;
	virtual void PreloadShaderMap(FGraphEventArray& OutCompletionEvents) override;
	virtual bool TryRelease() override;
	virtual uint32 GetSizeBytes() const override
	{
		return sizeof(*this) + GetAllocatedSize() + GetNumPreloadMaskWords() * sizeof(std::atomic<uint32>);
	}
	virtual FString GetFriendlyName() const override;
	virtual int32 GetGroupIndexForShader(int32 ShaderIndex) const override;
	virtual int32 GetLibraryId() const override;
	virtual int32 GetLibraryShaderIndex(int32 ShaderIndex) const override;
	virtual uint32 GetShaderSizeBytes(int32 ShaderIndex) const override;
	virtual FShaderHash GetShaderMapHash() const override;
	virtual bool IsResolved() const override;
	virtual bool IsOrphaned() const override
	{
		return bOrphaned.load(std::memory_order_acquire);
	}

	// Assigns this resource to the new shader library with its new shadermap index. See FShaderLibrariesCollection::MoveShaderMapResourceOwnership().
	// False, with the resource unchanged, if the new library's chunks can't be pinned.
	bool AssignToNewShaderLibrary(FShaderLibraryInstance* NewLibraryInstance, int32 NewShaderMapIndex);

	/** Drops library and preload references and clears the library binding while Moving is set, so a later render-thread ReleaseRHI doesn't race woken Required shader work.
	 *  Doesn't clear the RHI shader slots: that ReleaseRHI does. */
	void DetachFromShaderLibrary();

	class FShaderLibraryInstance* LibraryInstance;
	FIoChunkPinsHandle ChunkPins;
	int32 ShaderMapIndex;
	/** Claimed once with exchange by TryRemoveResource (under ResourceLock) or by TryRelease when unbound.
	    A resurrection lets refs hit zero more than once, so only one release attempt may win. */
	std::atomic<bool> bReleaseClaimed{ false };

private:
	static constexpr int32 NumPreloadMaskBitsPerWord = 32;
	int32 GetNumPreloadMaskWords() const
	{
		return FMath::DivideAndRoundUp(GetNumShaders(), NumPreloadMaskBitsPerWord);
	}

	bool TrySetPreloadRequested(int32 ShaderIndex);
	bool ClearPreloadRequested(int32 ShaderIndex);
	void ClearAllPreloadRequested();
	bool HasAnyPreloadRequested() const;
	/** Claims the slot for this resource. Returns false when the caller must give the backend reference back.
	    The caller must hold GetRHIShadersCreationGuard(), which is what serializes this against shader creation. */
	bool TryTakePreloadOwnership(int32 ShaderIndex);
	void RecordPreloadedShader(int32 ShaderIndex);
	void RecordShaderMapPreload(bool bPreloaded);

	/** True after a successful whole-map preload. This suppresses later per-slot acquisition requests. */
	std::atomic<bool> bEntireShaderMapPreloaded{ false };

	/** Set on the render thread when ReleaseRHI runs while the resource is still referenced. Read on the game thread when a new shader map looks for an existing one to share. */
	std::atomic<bool> bOrphaned{ false };

	/**
	 * One bit per shader slot, set while this resource holds a preload reference on that shader. Accessed from
	 * multiple threads, hence atomic words rather than a TBitArray: the bit flip must be a test-and-set so the
	 * caller learns whether it was the one to take (or give up) the reference.
	 */
	TUniquePtr<std::atomic<uint32>[]> PreloadRequestedMask;

	/** Copied at creation, because GetShaderMapHash is called without a use guard (FMaterialShaderMap::Serialize after LoadResource),
	    when DetachFromShaderLibrary may already have cleared LibraryInstance. A move keeps the same hash. */
	const FShaderHash ShaderMapHash;
};
