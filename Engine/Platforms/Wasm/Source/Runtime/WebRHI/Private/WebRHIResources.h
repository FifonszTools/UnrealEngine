// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "WebRHIExecutor.h"
#include "WebRHIFormats.h"
#include "RHI.h"
#include "RHIResources.h"

struct FWebGpuViewport;

// Executor-side GPU objects. RHI resources own one each and hand it to the executor to delete, so commands recorded
// before the RHI resource died still find it when they replay.

struct FWebPoolChunk;

enum class EWebPoolClass : uint8
{
	None,
	ShortLived,
	LongLived,
};

// A staging buffer's contents, read back once the copy into it completes, so a lock does not wait for a map
struct FWebFenceReads
{
	std::atomic<int32> Pending = 0;
	// Executor thread: run once Pending reaches zero
	TArray<TUniqueFunction<void()>> Waiters;
};

// One copy's read-back: holds a reference on Buffer until it lands
struct FWebStagingRead
{
	TArray<TSharedRef<FWebFenceReads>> Fences;
	WGPUBuffer Buffer = nullptr;
	uint64 Generation = 0;
	uint32 Lead = 0;
	uint32 NumBytes = 0;
};

struct FWebStagingShadow
{
	TArray<uint8> Data;

	/** Executor thread. Waiters run once no submitted copy is left unread; Queued is the newest completed copy, read once the map in flight lands. */
	TArray<TUniqueFunction<void()>> Waiters;
	FWebStagingRead Queued;

	// Copies recorded into the staging buffer, and the last one whose contents Data holds
	std::atomic<uint64> Recorded = 0;
	std::atomic<uint64> Valid = 0;
	uint32 NumPendingReads = 0;
	bool bIsMapping = false;
};

struct FWebGpuBuffer
{
	WGPUBuffer Handle = nullptr;
	uint64 Size = 0;
	WGPUBufferUsage Usage = WGPUBufferUsage_None;
	uint64 EncoderStamp = 0;
	// A pooled buffer is the range at BaseOffset of its chunk's Handle, which it does not own
	uint64 BaseOffset = 0;
	FWebPoolChunk* Chunk = nullptr;
	EWebPoolClass PoolClass = EWebPoolClass::None;
	TSharedPtr<FWebStagingShadow> Shadow;

	// The size of Handle, which a pooled buffer shares
	uint64 GetHandleSize() const;

	~FWebGpuBuffer();
};

struct FWebTextureViewDesc
{
	WGPUTextureViewDimension Dimension = WGPUTextureViewDimension_2D;
	WGPUTextureAspect Aspect = WGPUTextureAspect_All;
	WGPUTextureFormat Format = WGPUTextureFormat_Undefined;
	uint8 BaseMip = 0;
	uint8 NumMips = 1;
	uint16 BaseLayer = 0;
	uint16 NumLayers = 1;

	uint64 GetKey() const
	{
		return uint64(Dimension) | (uint64(Aspect) << 4) | (uint64(Format & 0xFF) << 8) | (uint64(BaseMip) << 16) | (uint64(NumMips) << 24) | (uint64(BaseLayer) << 32) | (uint64(NumLayers) << 48);
	}
};

struct FWebGpuTexture
{
	WGPUTexture Handle = nullptr;
	WGPUTextureFormat Format = WGPUTextureFormat_Undefined;
	WGPUTextureFormat SrgbFormat = WGPUTextureFormat_Undefined;
	WGPUTextureDimension Dimension = WGPUTextureDimension_2D;
	EPixelFormat PixelFormat = PF_Unknown;
	uint32 Width = 1;
	uint32 Height = 1;
	uint32 Depth = 1;
	// Array layers including cube faces
	uint32 NumLayers = 1;
	uint32 NumMips = 1;
	uint32 NumSamples = 1;
	bool bCube = false;
	bool bArray = false;
	bool bDepth = false;
	bool bStencil = false;
	bool bSRGB = false;
	uint64 EncoderStamp = 0;
	TMap<uint64, WGPUTextureView> Views;
	TRefCountPtr<FWebGpuViewport> Viewport;

	// CPU readback textures live in a mappable buffer, rows padded to 256 bytes
	WGPUBuffer Staging = nullptr;
	uint32 StagingBytesPerRow = 0;
	uint64 StagingSize = 0;
	TArray<uint8> Mapped;

	~FWebGpuTexture();

	WGPUTextureView GetView(const FWebTextureViewDesc& Desc);
	WGPUTextureView GetRenderTargetView(uint32 MipIndex, uint32 Layer, bool bUseSrgb);
	uint32 GetMipWidth(uint32 Mip) const { return FMath::Max(Width >> Mip, 1u); }
	uint32 GetMipHeight(uint32 Mip) const { return FMath::Max(Height >> Mip, 1u); }
	uint32 GetMipDepth(uint32 Mip) const { return Dimension == WGPUTextureDimension_3D ? FMath::Max(Depth >> Mip, 1u) : 1u; }
	bool CanCopyFromBuffer() const { return !bDepth || Format == WGPUTextureFormat_Depth16Unorm; }
};

// A bindable texture view; the texture owns the WebGPU view
struct FWebGpuTextureView
{
	FWebGpuTexture* Texture = nullptr;
	FWebTextureViewDesc Desc;
	EWebTexelFormat Texel = EWebTexelFormat::Unknown;
	EWebTextureSampleType SampleType = EWebTextureSampleType::Float;

	WGPUTextureView Resolve() { return Texture->GetView(Desc); }
};

struct FWebGpuSampler
{
	WGPUSampler Handle = nullptr;
	WGPUSampler NonFiltering = nullptr;
	bool bComparison = false;
	bool bFiltering = false;

	~FWebGpuSampler();
};

struct FWebUniformRegion
{
	FWebGpuBuffer* Page = nullptr;
	uint32 Offset = 0;
	uint32 Size = 0;
};

// What a shader binding slot refers to when a command records it
struct FWebBindingSource
{
	FWebGpuTextureView* TextureView = nullptr;
	FWebGpuBuffer* Buffer = nullptr;
	uint32 Offset = 0;
	uint32 Size = 0;
	uint32 FormatCode = 0;
	EPixelFormat Format = PF_Unknown;
	bool bStructured = false;
};

class FWebRHIBuffer final : public FRHIBuffer
{
public:
	explicit FWebRHIBuffer(const FRHIBufferCreateDesc& CreateDesc);
	virtual ~FWebRHIBuffer() override;

	// RHIReplaceResources
	void TakeOwnership(FWebRHIBuffer& Other);
	// Returns the storage, for the caller to delete in stream order
	FWebGpuBuffer* ReleaseOwnership();

	FWebGpuBuffer* Gpu = nullptr;

	void* LockData = nullptr;
	uint32 LockOffset = 0;
	uint32 LockSize = 0;
	EResourceLockMode LockMode = RLM_WriteOnly;
};

class FWebRHITexture final : public FRHITexture
{
public:
	FWebRHITexture(const FRHITextureCreateDesc& CreateDesc, FWebGpuViewport* Viewport = nullptr);
	virtual ~FWebRHITexture() override;

	static FWebRHITexture* Cast(FRHITexture* Texture)
	{
		return Texture ? static_cast<FWebRHITexture*>(Texture->GetTextureBaseRHI()) : nullptr;
	}

	virtual void* GetTextureBaseRHI() override { return this; }

	FWebGpuTexture* Gpu = nullptr;
	FWebGpuTextureView* DefaultView = nullptr;

	struct FLock
	{
		void* Data = nullptr;
		uint32 Stride = 0;
		uint64 Size = 0;
		EResourceLockMode Mode = RLM_WriteOnly;
	};
	FCriticalSection LockMutex;
	TMap<uint32, FLock> Locks;
};

class FWebRHIShaderResourceView final : public FRHIShaderResourceView
{
public:
	FWebRHIShaderResourceView(FRHIViewableResource* Resource, const FRHIViewDesc& ViewDesc);
	virtual ~FWebRHIShaderResourceView() override;

	FWebBindingSource GetSource() const;

	FWebGpuTextureView* TextureView = nullptr;
	FWebBindingSource BufferSource;
};

class FWebRHIUnorderedAccessView final : public FRHIUnorderedAccessView
{
public:
	FWebRHIUnorderedAccessView(FRHIViewableResource* Resource, const FRHIViewDesc& ViewDesc);
	virtual ~FWebRHIUnorderedAccessView() override;

	FWebBindingSource GetSource() const;

	FWebGpuTextureView* TextureView = nullptr;
	FWebBindingSource BufferSource;
	uint32 MipLevel = 0;
};

class FWebRHISamplerState final : public FRHISamplerState
{
public:
	explicit FWebRHISamplerState(const FSamplerStateInitializerRHI& Initializer);
	virtual ~FWebRHISamplerState() override;

	FWebGpuSampler* Gpu = nullptr;
};

class FWebRHIRasterizerState final : public FRHIRasterizerState
{
public:
	explicit FWebRHIRasterizerState(const FRasterizerStateInitializerRHI& InInitializer) : Initializer(InInitializer) {}
	virtual bool GetInitializer(FRasterizerStateInitializerRHI& Out) override { Out = Initializer; return true; }
	FRasterizerStateInitializerRHI Initializer;
};

class FWebRHIDepthStencilState final : public FRHIDepthStencilState
{
public:
	explicit FWebRHIDepthStencilState(const FDepthStencilStateInitializerRHI& InInitializer) : Initializer(InInitializer) {}
	virtual bool GetInitializer(FDepthStencilStateInitializerRHI& Out) override { Out = Initializer; return true; }
	FDepthStencilStateInitializerRHI Initializer;
};

class FWebRHIBlendState final : public FRHIBlendState
{
public:
	explicit FWebRHIBlendState(const FBlendStateInitializerRHI& InInitializer) : Initializer(InInitializer) {}
	virtual bool GetInitializer(FBlendStateInitializerRHI& Out) override { Out = Initializer; return true; }
	FBlendStateInitializerRHI Initializer;
};

class FWebRHIVertexDeclaration final : public FRHIVertexDeclaration
{
public:
	explicit FWebRHIVertexDeclaration(const FVertexDeclarationElementList& InElements) : Elements(InElements) {}
	virtual bool GetInitializer(FVertexDeclarationElementList& Out) override { Out = Elements; return true; }
	FVertexDeclarationElementList Elements;
};

class FWebRHIUniformBuffer final : public FRHIUniformBuffer
{
public:
	FWebRHIUniformBuffer(const FRHIUniformBufferLayout* Layout, const void* Contents);
	virtual ~FWebRHIUniformBuffer() override;

	void SetResources(const void* Contents);
	void SetResources(TConstArrayView<FRHIResource*> Resources);

	FWebUniformRegion Region;
};

class FWebRHIStagingBuffer final : public FRHIStagingBuffer
{
public:
	virtual ~FWebRHIStagingBuffer() override;
	virtual void* Lock(uint32 Offset, uint32 NumBytes) override;
	virtual void Unlock() override;
	virtual uint64 GetGPUSizeBytes() const override { return GpuSizeBytes; }
	// The contents of the last copy recorded into it once they are read back, without waiting, or nullptr
	void* LockShadow(uint32 Offset, uint32 NumBytes);

	FWebGpuBuffer* Gpu = nullptr;
	TArray<uint8> Mapped;
	// Gpu->Size, kept apart so memory stats read on other threads never dereference Gpu while a copy replaces it
	uint64 GpuSizeBytes = 0;
	// Where the last copy's bytes start in Gpu, which receives them from a 4-byte aligned source offset
	uint32 Lead = 0;
};

namespace UE::WebRHI
{
	// Deletes an executor-side object after every command already submitted
	template <typename T>
	void DeleteOnExecutor(T* Object)
	{
		if (Object)
		{
			GetExecutor().Enqueue([Object]() { delete Object; });
		}
	}

	uint64 CalcTextureSize(const FRHITextureDesc& Desc, uint32 FirstMipIndex);

	FWebGpuBuffer* CreateGpuBuffer(uint64 Size, WGPUBufferUsage Usage, const TCHAR* Name, const void* InitialData = nullptr, uint64 InitialDataSize = 0);
	// A buffer the shaders only read: it goes in the read-only pool when it fits there. bZeroed: it must read zero until written
	FWebGpuBuffer* CreateReadOnlyGpuBuffer(uint64 Size, WGPUBufferUsage Usage, const TCHAR* Name, EWebPoolClass PoolClass, bool bZeroed);
	// Executor thread: gives the buffer new storage of the same size; commands already encoded keep the old one
	void RenameGpuBuffer(FWebGpuBuffer* Buffer);

	struct FWebBufferPoolStats
	{
		uint32 Chunks = 0;
		uint32 Buffers = 0;
		uint64 ChunkBytes = 0;
		uint64 UsedBytes = 0;
		uint64 FreeBytes = 0;
		// Free bytes outside each chunk's largest free range
		uint64 FragmentedBytes = 0;
		uint32 Dedicated = 0;
		uint32 OverBudget = 0;
	};
	// Executor thread
	FWebBufferPoolStats GetBufferPoolStats();
	void ShutdownBufferPool();
	void ShutdownUniformAllocator();
	// Where the bytes WebRHI uploads come from, for WebRHI.CopyStatsInterval's upload line
	enum class EWebUploadSource : uint8
	{
		LockedVertexBuffer,
		LockedIndexBuffer,
		LockedStorageBuffer,
		LockedOtherBuffer,
		UniformBufferCreate,
		UniformBufferUpdate,
		TransientUniforms,
		BufferInitialData,
		TextureInitialData,
		TextureUpdate,
		PoolZeroFill,
		Num
	};
	// Any thread
	void CountUpload(EWebUploadSource Source, uint64 Bytes);
	// Bytes and calls per source since the last call
	void ConsumeUploadStats(uint64 (&OutBytes)[uint32(EWebUploadSource::Num)], uint64 (&OutCalls)[uint32(EWebUploadSource::Num)]);
	const TCHAR* GetUploadSourceName(EWebUploadSource Source);

	void WriteGpuBuffer(FWebGpuBuffer* Buffer, uint64 Offset, const void* Data, uint64 Size, EWebUploadSource Source);

	FWebUniformRegion AllocateUniform(uint32 Size);
	void WriteUniform(const FWebUniformRegion& Region, const void* Data, EWebUploadSource Source);
	// Executor thread: the region is reused once the GPU passes the current submission
	void RetireUniform(const FWebUniformRegion& Region);
	uint32 GetUniformAlignment();
}
