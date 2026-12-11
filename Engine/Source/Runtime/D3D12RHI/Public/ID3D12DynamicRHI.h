// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "D3D12ThirdParty.h"
#include "RHI.h"
#include "Templates/Function.h"

struct FD3D12MinimalAdapterDesc
{
	DXGI_ADAPTER_DESC Desc{};
	uint32 NumDeviceNodes{};
};

enum class ED3D12RHIRunOnQueueType
{
	Graphics = 0,
	Copy,
};

/** Availability of D3D12 pipeline creation cache statistics. */
enum class ED3D12PSOCacheStatsStatus : uint8
{
	/** This D3D12 platform does not expose cache statistics. */
	Unsupported,
	/** Collection was disabled at device initialization. */
	Disabled,
	/** The statistics interface is unavailable or the query failed. */
	Unavailable,
	Valid
};

/**
 * D3D12 pipeline creation counters for PSDB and other observed caches, accumulated since device creation, including background precaching.
 * PSDB hits, other cache hits, total cache misses, and unknown outcomes are mutually exclusive.
 * Counters are updated individually, so concurrent creation can make a snapshot temporarily inconsistent.
 */
struct FD3D12ObjectCacheStats
{
	/** Successfully created objects. */
	uint32 NumCreated = 0;
	/** Creations satisfied by the PSDB, inferred from the other counters. */
	uint32 NumPSDBCacheHits = 0;
	/** Creations not satisfied by the PSDB but satisfied by another observed cache. */
	uint32 NumOtherCacheHits = 0;
	/** Creations with a required lookup that missed all observed caches. */
	uint32 NumTotalCacheMissed = 0;
	/** Creations for which the runtime could not observe cache lookup status. */
	uint32 NumCacheUnknown = 0;
};

/** Counters and default PSDB registration are meaningful only when Status is Valid. */
struct FD3D12PSOCacheStats
{
	ED3D12PSOCacheStatsStatus Status = ED3D12PSOCacheStatsStatus::Unsupported;
	bool bDefaultPSDBRegistered = false;
	/** An explicit PSDB session is open; independent of statistics availability. */
	bool bExplicitPSDBActive = false;
	FD3D12ObjectCacheStats PipelineStateObjects;
	/** CreateStateObject/AddToStateObject statistics, including collections and executables. */
	FD3D12ObjectCacheStats StateObjects;
};

struct ID3D12DynamicRHI : public FDynamicRHI
{
	virtual ERHIInterfaceType     GetInterfaceType() const override final { return ERHIInterfaceType::D3D12; }

	virtual TArray<FD3D12MinimalAdapterDesc> RHIGetAdapterDescs() const = 0;
	virtual bool                             RHIIsPixEnabled() const = 0;

	// Provided for backwards compatibility. Returns the 0th device, equivalent to RHIGetDevice(0), but also triggers an ensure if MGPU is enabled.
	virtual ID3D12Device*              RHIGetDevice_NoMGPU() const = 0;

	virtual ID3D12CommandQueue*        RHIGetCommandQueue() const = 0;
	virtual ID3D12Device*              RHIGetDevice(uint32 InIndex) const = 0;
	virtual uint32                     RHIGetDeviceNodeMask(uint32 InIndex) const = 0;
	virtual ID3D12GraphicsCommandList* RHIGetGraphicsCommandList(FRHICommandListBase& ExecutingCmdList, uint32 InDeviceIndex) const = 0;
	virtual DXGI_FORMAT                RHIGetSwapChainFormat(EPixelFormat InFormat) const = 0;

	virtual FTextureRHIRef        RHICreateTexture2DFromResource(EPixelFormat Format, ETextureCreateFlags TexCreateFlags, const FClearValueBinding& ClearValueBinding, ID3D12Resource* Resource) = 0;
	virtual FTextureRHIRef        RHICreateTexture2DArrayFromResource(EPixelFormat Format, ETextureCreateFlags TexCreateFlags, const FClearValueBinding& ClearValueBinding, ID3D12Resource* Resource) = 0;
	virtual FTextureRHIRef        RHICreateTextureCubeFromResource(EPixelFormat Format, ETextureCreateFlags TexCreateFlags, const FClearValueBinding& ClearValueBinding, ID3D12Resource* Resource) = 0;

	virtual ID3D12Resource*       RHIGetResource(FRHIBuffer* InBuffer) const = 0;
	virtual uint32                RHIGetResourceDeviceIndex(FRHIBuffer* InBuffer) const = 0;
	virtual int64                 RHIGetResourceMemorySize(FRHIBuffer* InBuffer) const = 0;
	virtual bool                  RHIIsResourcePlaced(FRHIBuffer* InBuffer) const = 0;
	virtual ID3D12Resource*       RHIGetResource(FRHITexture* InTexture) const = 0;
	virtual uint32                RHIGetResourceDeviceIndex(FRHITexture* InTexture) const = 0;
	virtual int64                 RHIGetResourceMemorySize(FRHITexture* InTexture) const = 0;
	virtual bool                  RHIIsResourcePlaced(FRHITexture* InTexture) const = 0;

	virtual D3D12_CPU_DESCRIPTOR_HANDLE RHIGetRenderTargetView(FRHITexture* InTexture, int32 InMipIndex = 0, int32 InArraySliceIndex = 0) const = 0;

	virtual void                  RHIFinishExternalComputeWork(FRHICommandListBase& ExecutingCmdList, uint32 InDeviceIndex, ID3D12GraphicsCommandList* InCommandList) = 0;

	virtual void                  RHISignalManualFence(FRHICommandList& RHICmdList, ID3D12Fence* Fence, uint64 Value) = 0;
	virtual void                  RHIWaitManualFence(FRHICommandList& RHICmdList, ID3D12Fence* Fence, uint64 Value, const TSharedPtr<std::atomic<bool>>& bHasSignalled) = 0;

	virtual void                  RHIVerifyResult(ID3D12Device* Device, HRESULT Result, const ANSICHAR* Code, const ANSICHAR* Filename, uint32 Line, FString Message = FString()) const = 0;

	virtual void				  RHIRunOnQueue(ED3D12RHIRunOnQueueType QueueType, TFunction<void(ID3D12CommandQueue*)>&& CodeToRun, bool bWaitForSubmission) = 0;

	virtual void				  RHIFlushResourceBarriers(FRHICommandListBase& RHICmdList, uint32 InGPUIndex) = 0;
	virtual void				  RHIUpdateResourceResidency(FRHICommandListBase& RHICmdList, uint32 InGPUIndex, FRHIResource* InResource) = 0;

	// Returns the RHI viewport, assuming only a single FRHIViewport instance exists. Otherwise, returns nullptr.
	virtual FRHIViewport* RHIGetSingletonViewport() const = 0;

	// Uses the PSDB at PSDBPath as the default PSDB for PSOs and state objects created from now on, in place
	// of the registered PSDBs; compute PSOs and partial programs whose shader library has its own PSDB open
	// use that one instead. Objects created earlier are not affected. Game thread only, and at most once per
	// session. Returns false when explicit PSDBs are unsupported, one is already set, or the PSDB cannot be
	// opened.
	virtual bool                  RHISetExplicitPSDB(const FString& PSDBPath) = 0;

	/**
	 * Read cumulative D3D12 cache statistics for PSOs and state objects on the game thread while the RHI is initialized.
	 * Does not enable collection or reset counters, and is independent of STATS and CSV profiling.
	 */
	virtual FD3D12PSOCacheStats RHIGetPSOCacheStats() const
	{
		return {};
	}
};

inline bool IsRHID3D12()
{
	return GDynamicRHI != nullptr && GDynamicRHI->GetInterfaceType() == ERHIInterfaceType::D3D12;
}

inline ID3D12DynamicRHI* GetID3D12DynamicRHI()
{
	check(GDynamicRHI->GetInterfaceType() == ERHIInterfaceType::D3D12);
	return GetDynamicRHI<ID3D12DynamicRHI>();
}

#if D3D12RHI_PLATFORM_HAS_CUSTOM_INTERFACE
	#include "ID3D12PlatformDynamicRHI.h"
#else
	using ID3D12PlatformDynamicRHI = ID3D12DynamicRHI;

	inline ID3D12PlatformDynamicRHI* GetID3D12PlatformDynamicRHI()
	{
		check(GDynamicRHI->GetInterfaceType() == ERHIInterfaceType::D3D12);
		return GetDynamicRHI<ID3D12PlatformDynamicRHI>();
	}
#endif
